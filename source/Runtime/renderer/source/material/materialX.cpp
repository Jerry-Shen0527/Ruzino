#include "materialX.h"
#include "RHI/interaction_trace.hpp"

#include <pxr/base/tf/hash.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <memory>

#include "MaterialX/SlangShaderGenerator.h"
#include "MaterialXCore/Document.h"
#include "MaterialXFormat/Util.h"
#include "MaterialXGenShader/Shader.h"
#include "MaterialXGenShader/Util.h"
#include "RHI/Hgi/format_conversion.hpp"
#include "RHI/shaderCompiler.h"
#include "bindlessContext.h"
#include "hdMtlxFast.h"
#include "materialFilter.h"
#include "spdlog/spdlog.h"
RUZINO_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(
    _tokens,
    (file)(sourceColorSpace)(raw)((sRGB, "sRGB"))(srgb_texture)(srgb_rec709_scene));

namespace mx = MaterialX;

MaterialX::GenContextPtr Hd_RUZINO_MaterialX::shader_gen_context_ =
    std::make_shared<mx::GenContext>(mx::RuzinoSlangShaderGenerator::create());
MaterialX::DocumentPtr Hd_RUZINO_MaterialX::libraries = mx::createDocument();
MaterialX::DocumentPtr Hd_RUZINO_MaterialX::shared_document = nullptr;

std::mutex Hd_RUZINO_MaterialX::shadergen_mutex;
std::mutex Hd_RUZINO_MaterialX::document_mutex;
std::once_flag Hd_RUZINO_MaterialX::shader_gen_initialized_;
std::unordered_map<std::string, MaterialX::NodeDefPtr>
    Hd_RUZINO_MaterialX::nodedef_cache_;
std::mutex Hd_RUZINO_MaterialX::nodedef_cache_mutex_;

void Hd_RUZINO_MaterialX::reset_shared_state()
{
    // Rebuild shared_document from the (scene-independent) libraries so the
    // next render delegate starts with a clean document instead of one still
    // holding the previous scene's accumulated material/shader nodes. See the
    // header doc for why this matters. libraries is left untouched.
    std::lock_guard<std::mutex> generation_lock(shadergen_mutex);
    std::lock_guard<std::mutex> doc_lock(document_mutex);
    std::lock_guard<std::mutex> cache_lock(nodedef_cache_mutex_);

    shared_document = mx::createDocument();
    shared_document->importLibrary(libraries);
    nodedef_cache_.clear();
    spdlog::info("MaterialX: shared document reset for next render delegate");
}

Hd_RUZINO_MaterialX::Hd_RUZINO_MaterialX(SdfPath const& id)
    : Hd_RUZINO_Material(id)
{
    std::call_once(shader_gen_initialized_, []() {
        mx::FileSearchPath searchPath = mx::getDefaultDataSearchPath();

        // Add current working directory to search path for libraries
        searchPath.append(
            mx::FilePath(std::filesystem::current_path().string()));

        searchPath.append(mx::FileSearchPath("usd/hd_RUZINO/resources"));

        // Load the renderer's node overrides before the SDK's implementations.
        mx::loadLibraries(
            { "usd/hd_RUZINO/resources/libraries" }, searchPath, libraries);
        loadLibraries({ "libraries" }, searchPath, libraries);
        shader_gen_context_->registerSourceCodeSearchPath(searchPath);

        shader_gen_context_->pushUserData(
            mx::HW::USER_DATA_BINDING_CONTEXT, BindlessContext::create());

        // Create shared document with libraries pre-imported (all materials use
        // this)
        shared_document = mx::createDocument();
        shared_document->importLibrary(libraries);
        spdlog::info(
            "MaterialX: Shared document created - all materials will be added "
            "to this document");
    });
}

void Hd_RUZINO_MaterialX::Sync(
    HdSceneDelegate* sceneDelegate,
    HdRenderParam* renderParam,
    HdDirtyBits* dirtyBits)
{
    spdlog::info("MaterialX::Sync called for material '{}'", GetId().GetText());

    auto param = static_cast<Hd_RUZINO_RenderParam*>(renderParam);

    ensure_material_data_handle(param);

    const SdfPath& id = GetId();
    RZ_UI_EVENT("material.sync_begin", "{} bits={}", id.GetText(), *dirtyBits);
    ui_trace::Scope sync("material.sync", 0, id.GetText());

    HdMaterialNetwork2 hdNetwork;
    SdfPath materialPath;

    SdfPath surfTerminalPath;
    HdMaterialNode2 const* surfTerminal;
    HdMaterialNetwork2Interface netInterface = FetchMaterialNetwork(
        sceneDelegate, hdNetwork, materialPath, surfTerminalPath, surfTerminal);

    // Read shader_path from config dict (populated by config:shader_path
    // attribute on the material prim). This uses USD's built-in forwarding
    // mechanism and works in both USD 25.05 and 26.x.
    VtValue customParamValue;
    auto configIt = hdNetwork.config.find("shader_path");
    if (configIt != hdNetwork.config.end()) {
        customParamValue = configIt->second;
    }

    spdlog::debug(
        "Material {}: shader_path lookup result: {}",
        id.GetText(),
        customParamValue.IsEmpty() ? "EMPTY" : "found");

    // If previously using a custom shader, force a full MaterialX shader
    // regeneration because the cached state is stale.
    bool was_custom_shader = has_valid_shader;
    has_valid_shader = false;
    shader_path.clear();
    if (was_custom_shader) {
        can_use_incremental_update = false;
        last_network_hash = 0;
    }

    if (!customParamValue.IsEmpty()) {
        if (customParamValue.IsHolding<std::string>()) {
            shader_path = customParamValue.UncheckedGet<std::string>();
        }
        else if (customParamValue.IsHolding<SdfAssetPath>()) {
            shader_path =
                customParamValue.UncheckedGet<SdfAssetPath>().GetAssetPath();
        }

        // Validate shader path
        if (!shader_path.empty()) {
            std::filesystem::path shader_file_path(shader_path);
            if (!shader_file_path.is_absolute()) {
                shader_file_path = std::filesystem::path(
                                       SlangShaderCompiler::get_shader_dir(
                                           ShaderDirType::Renderer)) /
                                   shader_path;
            }

            if (std::filesystem::exists(shader_file_path) &&
                std::filesystem::is_regular_file(shader_file_path)) {
                this->has_valid_shader = true;
                this->shader_path = shader_file_path.string();
                spdlog::info(
                    "Material {}: Using custom eval shader '{}' instead of "
                    "MaterialX",
                    id.GetText(),
                    shader_file_path.string());

                // Extract material name from file path for the callable
                // function name
                material_name = shader_file_path.stem().string();
                std::replace(
                    material_name.begin(), material_name.end(), '-', '_');
                std::replace(
                    material_name.begin(), material_name.end(), '.', '_');

                shader_ready = true;
                RZ_UI_EVENT("material.custom_shader", "{}", id.GetText());
                shader_generation++;
                set_material_flags(0);
                param->InstanceCollection->mark_materials_dirty();
                *dirtyBits = HdChangeTracker::Clean;
                return;
            }
        }
    }

    spdlog::info(
        "MaterialX: MaterialPath = '{}', SurfTerminalPath = '{}'",
        materialPath.GetText(),
        surfTerminalPath.GetText());

    if (!surfTerminal) {
        RZ_UI_EVENT("material.no_surface", "{}", id.GetText());
        set_material_flags(0);
        param->InstanceCollection->mark_materials_dirty();
        spdlog::warn(
            "MaterialX: No surface terminal found for material '{}'. "
            "This material has no connected shader network.",
            GetId().GetText());
        *dirtyBits = HdChangeTracker::Clean;
        return;
    }

    HdMtlxTexturePrimvarData hdMtlxData;
    const TfToken surfaceNode(surfTerminalPath.GetString());

    // Compute network structure hash to detect if only parameters changed
    size_t current_network_hash = compute_network_hash(netInterface, surfaceNode);
    bool network_structure_changed =
        (current_network_hash != last_network_hash);

    if (!network_structure_changed && can_use_incremental_update) {
        // Only parameters changed, no need to regenerate shader
        spdlog::info(
            "MaterialX: Only parameters changed for material '{}', doing "
            "incremental update",
            GetId().GetText());

        RZ_UI_EVENT("material.incremental", "{}", id.GetText());
        update_parameters_incremental(netInterface, surfaceNode);
        set_material_flags(is_fully_opaque() ? kMaterialFlagFullyOpaque : 0u);
        BuildGPUTextures(param);
        param->InstanceCollection->mark_material_parameters_dirty();

        *dirtyBits = HdChangeTracker::Clean;
        return;
    }

    param->InstanceCollection->mark_materials_dirty();

    {
        // Keep the graph alive through generation even if another delegate
        // synchronizes the same path or resets the shared document.
        RZ_UI_EVENT("material.regenerate", "{} structure_changed={}",
                    id.GetText(), network_structure_changed);
        ui_trace::Scope generation("material.generate", 0, id.GetText());
        std::lock_guard generation_lock(shadergen_mutex);
        auto mtlx_element = HdMtlxCreateMtlxDocumentFromHdNetworkFast(
            hdNetwork,
            *surfTerminal,
            surfTerminalPath,
            materialPath,
            shared_document,
            document_mutex,
            &hdMtlxData);

        if (!mtlx_element) {
            set_material_flags(0);
            spdlog::error(
                "MaterialX: Failed to add material to shared document for '{}'",
                GetId().GetText());
            *dirtyBits = HdChangeTracker::Clean;
            return;
        }

        can_use_incremental_update =
            MtlxGenerateShader(mtlx_element, netInterface, hdMtlxData);
    }

    set_material_flags(
        can_use_incremental_update && is_fully_opaque() ? kMaterialFlagFullyOpaque : 0u);
    CollectTextures(netInterface, hdMtlxData);

    // Reset shader_ready so ensure_shader_ready() will reprocess the
    // newly generated eval_shader_source on the next GetShader() call.
    // This handles the case where GetShader() was called before Sync()
    // (which can happen when a material is created mid-frame).
    shader_ready = false;

    // Update hash after successful shader generation
    if (can_use_incremental_update) {
        last_network_hash = compute_network_hash(netInterface, surfaceNode);
    }

    BuildGPUTextures(param);

    *dirtyBits = HdChangeTracker::Clean;
}

void Hd_RUZINO_MaterialX::ensure_shader_ready(const ShaderFactory& factory)
{
    if (shader_ready) {
        return;
    }

    ui_trace::Scope ready("material.prepare", 0, GetId().GetText());
    // If we have a custom shader path, mark as ready (path-based, not
    // source-based)
    if (has_valid_shader) {
        spdlog::info(
            "MaterialX: Custom eval shader path ready for material '{}': {}",
            material_name,
            shader_path);
        shader_ready = true;
        return;
    }

    // Otherwise, process MaterialX shader generation
    // Call base class but temporarily disable shader_ready flag
    // because MaterialX needs additional processing
    Hd_RUZINO_Material::ensure_shader_ready(factory);
    shader_ready = false;  // Reset since MaterialX needs more work

    if (!eval_shader_source.empty()) {
        spdlog::info(
            "MaterialX: Processing shader source ({} bytes)",
            eval_shader_source.size());

        try {
            std::filesystem::create_directories("generated_shaders");
            std::ofstream out("generated_shaders/" + material_name + ".slang");
            if (out.is_open()) {
                out << eval_shader_source;
                out.close();
                spdlog::info(
                    "MaterialX: Saved shader to generated_shaders/{}.slang",
                    material_name);
            }
        }
        catch (const std::exception& e) {
            TF_WARN("Failed to save generated shader: %s", e.what());
        }
        final_shader_source = eval_shader_source + slang_source_code_main;
    }
    else {
        if (!GetId().GetString().empty())
            spdlog::warn(
                "MaterialX: eval_shader_source is empty for material '{}'",
                GetId().GetString());
    }

    // Combine shader parts into final source

    // ProgramDesc program_desc;
    // program_desc.add_source_code(final_shader_source);
    // program_desc.set_shader_type(nvrhi::ShaderType::Callable);
    // program_desc.set_entry_name(material_name);

    // spdlog::info("MaterialX: Creating shader program for '{}'",
    // material_name); final_program = factory.createProgram(program_desc);

    // if (!final_program) {
    //     spdlog::error(
    //         "MaterialX: Failed to create shader program for '{}'",
    //         material_name);
    // }
    // else {
    //     spdlog::info(
    //         "MaterialX: Shader program created successfully for '{}'",
    //         material_name);
    // }

    // assert(final_program);

    shader_ready = true;
    // Note: shader_generation was already incremented by base class
}

void Hd_RUZINO_MaterialX::BuildGPUTextures(Hd_RUZINO_RenderParam* render_param)
{
    auto descriptor_table =
        render_param->InstanceCollection->get_texture_descriptor_table();

    for (auto& texture_resource : textureResources) {
        render_param->texture_loads.Run([&texture_resource, this, descriptor_table]() {
            auto image = texture_resource.second.image;
            const auto imageFormat = image->GetFormat();
            const bool expandRgb = imageFormat == HioFormatUNorm8Vec3 ||
                                   imageFormat == HioFormatUNorm8Vec3srgb;

            nvrhi::TextureDesc desc;
            desc.width = image->GetWidth();
            desc.height = image->GetHeight();
            desc.format = RHI::ConvertFromHioFormat(imageFormat);
            if (expandRgb) {
                desc.format = image->IsColorSpaceSRGB()
                                  ? nvrhi::Format::SRGBA8_UNORM
                                  : nvrhi::Format::RGBA8_UNORM;
            }
            if (desc.format == nvrhi::Format::UNKNOWN) {
                spdlog::warn(
                    "Unsupported GPU format for texture '{}'",
                    texture_resource.second.filePath);
                return;
            }

            desc.initialState = nvrhi::ResourceStates::ShaderResource;
            desc.isRenderTarget = false;
            desc.keepInitialState = true;

            const size_t pixel_count = size_t(desc.width) * desc.height;
            auto data = std::make_unique_for_overwrite<uint8_t[]>(
                pixel_count * image->GetBytesPerPixel());

            HioImage::StorageSpec storageSpec;
            storageSpec.width = image->GetWidth();
            storageSpec.height = image->GetHeight();
            storageSpec.format = imageFormat;
            storageSpec.flipped = true;
            storageSpec.data = data.get();

            if (!image->Read(storageSpec)) {
                spdlog::warn(
                    "Failed to decode texture '{}'",
                    texture_resource.second.filePath);
                return;
            }

            if (expandRgb) {
                auto rgba_data = std::make_unique_for_overwrite<uint8_t[]>(
                    pixel_count * 4);
                for (size_t i = 0; i < pixel_count; ++i) {
                    rgba_data[i * 4] = data[i * 3];
                    rgba_data[i * 4 + 1] = data[i * 3 + 1];
                    rgba_data[i * 4 + 2] = data[i * 3 + 2];
                    rgba_data[i * 4 + 3] = 255;
                }
                data = std::move(rgba_data);
            }

            auto [gpu_texture, staging] =
                RHI::prepare_texture_upload(desc, data.get());
            if (!gpu_texture) {
                spdlog::warn(
                    "Failed to upload texture '{}'",
                    texture_resource.second.filePath);
                return;
            }
            data.reset();

            // Mesh uploads and texture copies submit to the same graphics queue.
            std::lock_guard lock(execution_launch_mutex);
            RHI::submit_texture_upload(gpu_texture, staging);
            texture_resource.second.texture = gpu_texture;

            texture_resource.second.descriptor =
                descriptor_table->CreateDescriptorHandle(
                    nvrhi::BindingSetItem::Texture_SRV(
                        0, texture_resource.second.texture, desc.format));

            if (texture_resource.second.texture) {
                auto texture_id = texture_resource.second.descriptor.Get();

                spdlog::info(
                    "BuildGPUTextures: Looking for texture key '{}' with ID {}",
                    texture_resource.first,
                    texture_id);

                // Find the data location for this texture's ID
                auto it = texture_id_locations.find(texture_resource.first);
                if (it != texture_id_locations.end()) {
                    unsigned int location = it->second;
                    // Write texture ID directly to the data buffer
                    memcpy(
                        &material_data.data[location],
                        &texture_id,
                        sizeof(unsigned int));

                    // Mark data as dirty so it will be uploaded
                    material_data_dirty = true;

                    spdlog::info(
                        "Texture '{}' ID {} written to data location {}",
                        texture_resource.first,
                        texture_id,
                        location);
                }
                else {
                    spdlog::warn(
                        "Texture '{}' not found in texture_id_locations map",
                        texture_resource.first);
                }
            }
        });
    }
}

void Hd_RUZINO_MaterialX::CollectTextures(
    HdMaterialNetwork2Interface netInterface,
    HdMtlxTexturePrimvarData hdMtlxData)
{
    // Collect texture names and paths into a vector.
    for (const SdfPath& texturePath : hdMtlxData.hdTextureNodes) {
        TfToken textureNodeName = texturePath.GetToken();
        // Get the file parameter from the node.
        const auto fileParam =
            netInterface.GetNodeParameterData(textureNodeName, _tokens->file);
        const VtValue& vFile = fileParam.value;
        std::string path;
        if (vFile.IsHolding<SdfAssetPath>()) {
            path = vFile.Get<SdfAssetPath>().GetResolvedPath();
            if (path.empty()) {
                path = vFile.Get<SdfAssetPath>().GetAssetPath();
            }
        }
        else if (vFile.IsHolding<std::string>()) {
            path = vFile.Get<std::string>();
        }

        // Hydra's scene index forwards UsdUVTexture's color space on the
        // file parameter. Older scene delegates can still expose the input.
        TfToken colorSpace = fileParam.colorSpace;
        if (colorSpace.IsEmpty()) {
            const VtValue sourceColorSpace = netInterface.GetNodeParameterValue(
                textureNodeName, _tokens->sourceColorSpace);
            if (sourceColorSpace.IsHolding<TfToken>()) {
                colorSpace = sourceColorSpace.UncheckedGet<TfToken>();
            }
            else if (sourceColorSpace.IsHolding<std::string>()) {
                colorSpace = TfToken(sourceColorSpace.UncheckedGet<std::string>());
            }
        }
        auto hioColorSpace = HioImage::Auto;
        if (colorSpace == _tokens->raw) {
            hioColorSpace = HioImage::Raw;
        }
        else if (
            colorSpace == _tokens->sRGB ||
            colorSpace == _tokens->srgb_texture ||
            colorSpace == _tokens->srgb_rec709_scene) {
            hioColorSpace = HioImage::SRGB;
        }

        texturePaths[textureNodeName.GetString()] = path;

        const std::string mxNodeName = HdMtlxCreateNameFromPath(texturePath);

        spdlog::info(
            "CollectTextures: Full path='{}', MaterialX name='{}', file "
            "path='{}'",
            textureNodeName.GetString(),
            mxNodeName,
            path);

        // Load the texture immediately
        if (!pxr::HioImage::IsSupportedImageFile(path)) {
            TF_WARN(
                "Texture '%s': unsupported file format '%s'.",
                textureNodeName.GetString().c_str(),
                path.c_str());
            continue;
        }

        HioImageSharedPtr image =
            pxr::HioImage::OpenForReading(path, 0, 0, hioColorSpace);
        if (!image) {
            TF_WARN(
                "Texture '%s': failed to load image from file '%s'.",
                textureNodeName.GetString().c_str(),
                path.c_str());
            continue;
        }

        textureResources[mxNodeName].filePath = path;
        textureResources[mxNodeName].image = image;
        textureResources[mxNodeName].isSRGB = image->IsColorSpaceSRGB();
    }
}

HdMaterialNetwork2Interface Hd_RUZINO_MaterialX::FetchMaterialNetwork(
    HdSceneDelegate* sceneDelegate,
    HdMaterialNetwork2& hdNetwork,
    SdfPath& materialPath,
    SdfPath& surfTerminalPath,
    HdMaterialNode2 const*& surfTerminal)
{
    HdMaterialNetwork2Interface netInterface =
        FetchNetInterface(sceneDelegate, hdNetwork, materialPath);
    _FixNodeTypes(&netInterface);
    _FixNodeValues(&netInterface);

    const TfToken& terminalNodeName = HdMaterialTerminalTokens->surface;

    surfTerminal =
        _GetTerminalNode(hdNetwork, terminalNodeName, &surfTerminalPath);
    return netInterface;
}

bool Hd_RUZINO_MaterialX::MtlxGenerateShader(
    MaterialX::ElementPtr mtlx_element,
    HdMaterialNetwork2Interface netInterface,
    HdMtlxTexturePrimvarData& hdMtlxData)
{
    if (!mtlx_element) {
        TF_RUNTIME_ERROR(
            "MaterialX: Null element passed to MtlxGenerateShader");
        return false;
    }

    mx::DocumentPtr mtlx_document = mtlx_element->getDocument();

    // Lock when modifying shared document (for all document modifications)
    {
        std::lock_guard<std::mutex> lock(document_mutex);

        _UpdateTextureNodes(
            &netInterface,
            hdMtlxData.hdTextureNodes,
            mtlx_document->getNodeGraph(
                MaterialXNodeGraphName(mtlx_element->getName())));

        // The element passed in is already the material element, get its shader
        // node
        mx::NodePtr mxMaterialNode = mtlx_element->asA<mx::Node>();
        if (!mxMaterialNode) {
            TF_RUNTIME_ERROR("MaterialX: Element is not a material node");
            return false;
        }

        // Get the shader node connected to this material
        mx::NodePtr mxShaderNode = nullptr;
        for (auto input : mxMaterialNode->getInputs()) {
            if (input->hasNodeName()) {
                mxShaderNode = input->getConnectedNode();
                break;
            }
        }

        if (!mxShaderNode) {
            TF_RUNTIME_ERROR("MaterialX: No shader node found for material");
            return false;
        }

        // Use a vector with single element for compatibility with
        // _FixOmittedConnections
        std::vector<mx::TypedElementPtr> renderable = { mxShaderNode };

        _FixOmittedConnections(mtlx_document, renderable);

        // Fix geompropvalue nodes that don't have 'geomprop' input
        for (auto nodeGraph : mtlx_document->getNodeGraphs()) {
            for (auto node : nodeGraph->getNodes("geompropvalue")) {
                auto geompropInput = node->getInput("geomprop");

                if (geompropInput) {
                    std::string interfaceName =
                        geompropInput->getInterfaceName();

                    if (!interfaceName.empty()) {
                        auto ngInput = nodeGraph->getInput(interfaceName);
                        if (ngInput && ngInput->hasValueString()) {
                            geompropInput->setInterfaceName("");
                            geompropInput->setValue(
                                ngInput->getValueString(), "string");
                        }
                        else {
                            geompropInput->setInterfaceName("");
                            geompropInput->setValue("st", "string");
                        }
                    }
                    else if (!geompropInput->hasValueString()) {
                        geompropInput->setValue("st", "string");
                    }
                }
                else {
                    node->setInputValue("geomprop", "st", "string");
                }
            }
        }
    }  // Release lock after all document modifications

    using namespace mx;

    // Get shader node again (outside lock for shader generation)
    mx::NodePtr mxMaterialNode = mtlx_element->asA<mx::Node>();
    mx::NodePtr mxShaderNode = nullptr;
    for (auto input : mxMaterialNode->getInputs()) {
        if (input->hasNodeName()) {
            mxShaderNode = input->getConnectedNode();
            break;
        }
    }

    // Use the shader node directly (not from renderable array)
    TypedElementPtr element = mxShaderNode;

    std::string elementName(element->getNamePath());

    material_name = mtlx_element->getName();

    spdlog::info(
        "MaterialX: Generating shader for material '{}' from element '{}'",
        material_name,
        elementName);

    ShaderGenerator& shader_generator_ =
        shader_gen_context_->getShaderGenerator();

    {
        const auto context = shader_gen_context_->getUserData<BindlessContext>(
            mx::HW::USER_DATA_BINDING_CONTEXT);
        if (!context) {
            TF_RUNTIME_ERROR("MaterialX: Failed to get BindlessContext");
            return false;
        }
        context->clear_parameter_mappings();
        try {
            auto shader = shader_generator_.generate(
                material_name, element, *shader_gen_context_);

            if (!shader) {
                TF_RUNTIME_ERROR(
                    "MaterialX: Shader generation failed for material '%s'",
                    material_name.c_str());
                return false;
            }

            auto generated_source = shader->getSourceCode(mx::Stage::PIXEL);
            if (generated_source.empty()) {
                TF_RUNTIME_ERROR(
                    "MaterialX: Empty shader source generated for material "
                    "'%s'",
                    material_name.c_str());
                return false;
            }

            eval_shader_source = std::move(generated_source);
            spdlog::info(
                "MaterialX: Generated {} bytes of shader code",
                eval_shader_source.size());

            const auto definition = mxShaderNode->getNodeDef();
            material_kind = definition
                                ? material_kind_from_category(
                                      definition->getNodeString())
                                : MaterialKind::Fallback;
            material_data = context->get_material_data();
            opacity_bindings_ = context->opacity_bindings;
            texture_id_locations = context->get_texture_id_locations();

            // Cache parameter mappings for incremental updates
            cached_parameter_mappings = context->get_parameter_mappings();

            spdlog::info(
                "MaterialX: Cached {} parameter mappings for incremental "
                "updates",
                cached_parameter_mappings.size());

            material_data_handle->write_data(&material_data);

            spdlog::info(
                "MaterialX: Shader generation complete for '{}'",
                material_name);
        }
        catch (const std::exception& e) {
            TF_RUNTIME_ERROR(
                "MaterialX: Exception during shader generation for '%s': %s",
                material_name.c_str(),
                e.what());
            return false;
        }
    }
    return true;
}

void Hd_RUZINO_MaterialX::upload_material_data()
{
    if (material_data_dirty && material_data_handle) {
        ui_trace::Scope upload("material.upload", 0, GetId().GetText());
        material_data_handle->write_data(&material_data);
        material_data_dirty = false;
    }
}

bool Hd_RUZINO_MaterialX::is_fully_opaque() const
{
    if (!opacity_bindings_.opacity) {
        return false;
    }

    const auto value = [&](unsigned int location) {
        return std::bit_cast<float>(material_data.data[location]);
    };
    const auto opacity = *opacity_bindings_.opacity;
    if (material_kind == MaterialKind::UsdPreviewSurface &&
        opacity_bindings_.threshold) {
        // At unit opacity both preview modes have unit coverage and shadow
        // opacity, including the threshold test when it is enabled.
        const float threshold = value(*opacity_bindings_.threshold);
        return value(opacity) == 1.0f && std::isfinite(threshold) &&
               threshold <= 1.0f;
    }
    // Standard Surface uses the luminance of its RGB opacity for both tests.
    return material_kind == MaterialKind::StandardSurface &&
           value(opacity) == 1.0f && value(opacity + 1) == 1.0f &&
           value(opacity + 2) == 1.0f;
}

bool Hd_RUZINO_MaterialX::isEmissive() const
{
    // MaterialX standard_surface: scalar "emission" > 0 (regardless of color).
    // UsdPreviewSurface: "emissiveColor" with any non-zero channel.
    // We check both parameter name conventions. The mappings are populated
    // after shader generation (MtlxGenerateShader); if empty, the material
    // hasn't been finalized yet and we conservatively return false.
    if (cached_parameter_mappings.empty())
        return false;

    // standard_surface: emission (scalar float)
    auto itEmission = cached_parameter_mappings.find("emission");
    if (itEmission != cached_parameter_mappings.end()) {
        float emissionStrength = reinterpret_cast<const float&>(
            material_data.data[itEmission->second.dataLocation]);
        if (emissionStrength > 0.0f)
            return true;
    }
    // UsdPreviewSurface: emissiveColor (color3f) — any channel > 0
    auto itEmissiveColor = cached_parameter_mappings.find("emissiveColor");
    if (itEmissiveColor != cached_parameter_mappings.end()) {
        unsigned int loc = itEmissiveColor->second.dataLocation;
        for (int c = 0; c < 3; c++) {
            float ch =
                reinterpret_cast<const float&>(material_data.data[loc + c]);
            if (ch > 0.0f)
                return true;
        }
    }
    return false;
}

GfVec3f Hd_RUZINO_MaterialX::getEmissionRadiance() const
{
    if (cached_parameter_mappings.empty())
        return GfVec3f(0.0f);

    GfVec3f radiance(0.0f);

    // standard_surface: emission_color (color3f) * emission (scalar float)
    auto itEmission = cached_parameter_mappings.find("emission");
    auto itEmissionColor = cached_parameter_mappings.find("emission_color");
    if (itEmission != cached_parameter_mappings.end() &&
        itEmissionColor != cached_parameter_mappings.end()) {
        float strength = reinterpret_cast<const float&>(
            material_data.data[itEmission->second.dataLocation]);
        unsigned int colorLoc = itEmissionColor->second.dataLocation;
        radiance[0] =
            reinterpret_cast<const float&>(material_data.data[colorLoc + 0]) *
            strength;
        radiance[1] =
            reinterpret_cast<const float&>(material_data.data[colorLoc + 1]) *
            strength;
        radiance[2] =
            reinterpret_cast<const float&>(material_data.data[colorLoc + 2]) *
            strength;
        return radiance;
    }

    // UsdPreviewSurface: emissiveColor (color3f)
    auto itEmissiveColor = cached_parameter_mappings.find("emissiveColor");
    if (itEmissiveColor != cached_parameter_mappings.end()) {
        unsigned int loc = itEmissiveColor->second.dataLocation;
        radiance[0] =
            reinterpret_cast<const float&>(material_data.data[loc + 0]);
        radiance[1] =
            reinterpret_cast<const float&>(material_data.data[loc + 1]);
        radiance[2] =
            reinterpret_cast<const float&>(material_data.data[loc + 2]);
        return radiance;
    }

    return GfVec3f(0.0f);
}

uint32_t Hd_RUZINO_MaterialX::getEmissionTextureIndex() const
{
    // The emission texture, if any, is registered in texture_id_locations under
    // the texture variable name derived from the emission_color/emissiveColor
    // input. For standard_surface the MaterialX texture node feeding
    // emission_color is named like "emission_color" (the uniform variable);
    // for UsdPreviewSurface it is "emissiveColor". We search
    // texture_id_locations for any key containing these tokens.
    if (texture_id_locations.empty())
        return 0xffffffffu;

    // Look for a texture variable matching the emission inputs. The exact key
    // depends on the shader generator's variable naming, so we do a substring
    // search to be robust.
    for (const auto& [name, loc] : texture_id_locations) {
        if (name.find("emission") != std::string::npos ||
            name.find("emissive") != std::string::npos) {
            uint32_t texIdx = material_data.data[loc];
            return texIdx;
        }
    }
    return 0xffffffffu;
}

namespace {

bool write_bound_parameter(
    const ParameterMapping& mapping,
    const VtValue& value,
    void* destination)
{
    auto copy = [&](const void* bytes) {
        if (destination) {
            std::memcpy(destination, bytes, mapping.parameterSize);
        }
        return true;
    };

    const auto type = mapping.parameterType;
    if (type == mx::Type::FLOAT && value.IsHolding<float>()) {
        return copy(&value.UncheckedGet<float>());
    }
    if ((type == mx::Type::INTEGER || type == mx::Type::BOOLEAN) &&
        value.IsHolding<int>()) {
        return copy(&value.UncheckedGet<int>());
    }
    if (type == mx::Type::BOOLEAN && value.IsHolding<bool>()) {
        const int flag = value.UncheckedGet<bool>();
        return copy(&flag);
    }
    if (type == mx::Type::VECTOR2 && value.IsHolding<GfVec2f>()) {
        return copy(value.UncheckedGet<GfVec2f>().data());
    }
    if ((type == mx::Type::VECTOR3 || type == mx::Type::COLOR3) &&
        value.IsHolding<GfVec3f>()) {
        return copy(value.UncheckedGet<GfVec3f>().data());
    }
    if ((type == mx::Type::VECTOR4 || type == mx::Type::COLOR4) &&
        value.IsHolding<GfVec4f>()) {
        return copy(value.UncheckedGet<GfVec4f>().data());
    }
    if (type == mx::Type::MATRIX44 && value.IsHolding<GfMatrix4f>()) {
        return copy(value.UncheckedGet<GfMatrix4f>().data());
    }
    return false;
}

}  // namespace

size_t Hd_RUZINO_MaterialX::compute_network_hash(
    const HdMaterialNetwork2Interface& netInterface,
    const TfToken& surfaceNode) const
{
    // The bindless mapping uses terminal input names. Upstream nodes may
    // share those names, so treat their changes as graph edits.
    size_t hash = TfHash()(surfaceNode);
    for (const auto& node : netInterface.GetNodeNames()) {
        hash = TfHash::Combine(hash, node, netInterface.GetNodeType(node));

        for (const auto& input : netInterface.GetNodeInputConnectionNames(node)) {
            hash = TfHash::Combine(hash, input);
            for (const auto& connection :
                 netInterface.GetNodeInputConnection(node, input)) {
                hash = TfHash::Combine(
                    hash, connection.upstreamNodeName,
                    connection.upstreamOutputName);
            }
        }

        for (const auto& param : netInterface.GetAuthoredNodeParameterNames(node)) {
            const VtValue value = netInterface.GetNodeParameterValue(node, param);
            hash = TfHash::Combine(hash, param, value.GetTypeName());

            const auto mapping = cached_parameter_mappings.find(param.GetString());
            if (node == surfaceNode && mapping != cached_parameter_mappings.end() &&
                write_bound_parameter(mapping->second, value, nullptr)) {
                continue;
            }
            hash = value.CanHash()
                       ? TfHash::Combine(hash, value.GetHash())
                       : TfHash::Combine(hash, TfStringify(value));
        }
    }
    return hash;
}

void Hd_RUZINO_MaterialX::update_parameters_incremental(
    const HdMaterialNetwork2Interface& netInterface,
    const TfToken& surfaceNode)
{
    bool updated = false;
    for (const auto& param :
         netInterface.GetAuthoredNodeParameterNames(surfaceNode)) {
        const auto mapping = cached_parameter_mappings.find(param.GetString());
        if (mapping == cached_parameter_mappings.end()) {
            continue;
        }
        const auto& entry = mapping->second;
        const VtValue value = netInterface.GetNodeParameterValue(surfaceNode, param);
        updated |= write_bound_parameter(
            entry, value, &material_data.data[entry.dataLocation]);
    }

    if (updated) {
        material_data_handle->write_data(&material_data);
    }
}

RUZINO_NAMESPACE_CLOSE_SCOPE
