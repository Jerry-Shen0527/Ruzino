#include "renderer.h"
#include "RHI/interaction_trace.hpp"

#include <spdlog/spdlog.h>

#include <cstdlib>
#include <unordered_set>

#include "RHI/grid_field_desc.hpp"         // kGridFieldKeyPrefix
#include "RHI/shared_buffer_registry.hpp"  // zero-copy sim buffer version poll
#include "camera.h"
#include "geometries/points.h"  // debug points per-frame refresh
#include "material/material.h"
#include "node_exec_eager_render.hpp"
#include "nodes/core/api.hpp"
#include "nodes/system/node_system.hpp"
#include "path_tracing_pipeline.h"
#include "pxr/imaging/hd/renderBuffer.h"
#include "pxr/imaging/hd/tokens.h"
#include "renderBuffer.h"
#include "renderParam.h"

RUZINO_NAMESPACE_OPEN_SCOPE
using namespace pxr;

Hd_RUZINO_Renderer::Hd_RUZINO_Renderer(Hd_RUZINO_RenderParam* render_param)
    : _enableSceneColors(false),
      render_param(render_param)
{
}

Hd_RUZINO_Renderer::~Hd_RUZINO_Renderer()
{
    auto executor = dynamic_cast<EagerNodeTreeExecutorRender*>(
        render_param->node_system->get_node_tree_executor());
}

static Node* find_render_output(const NodeTree& tree)
{
    for (const auto& node : tree.nodes) {
        const auto& id = node->typeinfo->id_name;
        if (id == "present_color" || id == "present_depth") {
            return node.get();
        }
    }
    return nullptr;
}

// The raster and weather passes put row zero at the top. Ray generation
// produces bottom-up rows. Follow only the presented branch through
// postprocessing, so disconnected nodes can't change the viewport.
static bool top_left_origin(Node* output)
{
    std::vector<Node*> pending{ output };
    std::unordered_set<Node*> seen;
    for (size_t i = 0; i < pending.size(); ++i) {
        auto* node = pending[i];
        if (!seen.insert(node).second)
            continue;
        const auto& id = node->typeinfo->id_name;
        if (id == "weather_composite" || id == "rasterize")
            return true;
        if (id == "path_tracing" || id == "node_render_ray_generation")
            return false;
        for (auto* input : node->get_inputs()) {
            for (auto* source : input->directly_linked_sockets)
                pending.push_back(source->node);
        }
    }
    return false;
}

void Hd_RUZINO_Renderer::PrewarmPathTracing()
{
    if (path_tracing_prewarm_checked_ ||
        RHI::get_backend() != nvrhi::GraphicsAPI::D3D12) {
        return;
    }
    const char* enabled = std::getenv("RZ_DXR_PREWARM");
    if (enabled && std::string_view(enabled) == "0") {
        return;
    }
    auto* system = render_param->node_system;
    auto* tree = system->get_node_tree();
    if (!tree) {
        return;
    }
    auto* output = find_render_output(*tree);
    if (!output) {
        return;
    }
    path_tracing_prewarm_checked_ = true;

    // Hydra has synced materials and lights. Meshes and texture uploads may
    // still be pending. Inspect the graph with its renderer callback stopped.
    render_param->_renderThread->StopRender();
    tree->ensure_topology_cache();
    std::unordered_set<Node*> visited;
    std::vector<Node*> remaining{ output };
    while (!remaining.empty()) {
        auto* node = remaining.back();
        remaining.pop_back();
        if (!visited.insert(node).second) {
            continue;
        }
        if (node->typeinfo->id_name == "path_tracing") {
            auto* socket = node->get_input_socket("Use Sampled Spectrum");
            if (socket && socket->directly_linked_links.empty()) {
                if (const auto* sampled = socket->dataField.value.try_cast<bool>()) {
                    auto& scene = system->get_node_tree_executor()
                                      ->get_global_payload<RenderGlobalPayload&>();
                    auto& collection = *render_param->InstanceCollection;
                    try {
                        collection.prewarmed_path_tracing =
                            std::make_unique<PathTracingPipeline>(
                                scene, collection, *sampled,
                                path_tracing_dome_shader(scene), true);
                    }
                    catch (const std::exception& error) {
                        spdlog::warn("DXR prewarm skipped: {}", error.what());
                    }
                    return;
                }
            }
        }
        auto parents = node->getInputConnections();
        remaining.insert(remaining.end(), parents.begin(), parents.end());
    }
}

static TextureHandle create_empty_texture(
    const pxr::GfVec2i& size,
    nvrhi::Format format = nvrhi::Format::RGBA32_FLOAT)
{
    nvrhi::TextureDesc desc =
        nvrhi::TextureDesc{}
            .setWidth(size[0])
            .setHeight(size[1])
            .setFormat(format)
            .setInitialState(nvrhi::ResourceStates::ShaderResource)
            .setKeepInitialState(true)
            .setIsUAV(true);
    auto d = RHI::get_device();
    auto texture = d->createTexture(desc);

    auto commandList = d->createCommandList();
    commandList->open();
    commandList->clearTextureFloat(
        texture, nvrhi::AllSubresources, nvrhi::Color(0.0f, 0.0f, 0.0f, 0.0f));
    commandList->close();
    d->executeCommandList(commandList);
    d->waitForIdle();

    return texture;
}

void Hd_RUZINO_Renderer::Render(HdRenderThread* renderThread)
{
    ui_trace::Scope render_time("renderer.render");
    _completedSamples.store(0);

    render_param->default_texture_name.clear();
    render_param->presented_textures.clear();

    // Upload material data to GPU after all textures are loaded
    for (auto& material : *render_param->material_map) {
        if (!material.second) {
            continue;
        }

        material.second->upload_material_data();
    }

    auto node_system = render_param->node_system;

    {
        auto& global_payload = node_system->get_node_tree_executor()
                                   ->get_global_payload<RenderGlobalPayload&>();

        // Clear all dirty flags from previous frame at the beginning of each
        // frame
        global_payload.clear_dirty(
            RenderGlobalPayload::SceneDirtyBits::DirtyMaterials);
        global_payload.clear_dirty(
            RenderGlobalPayload::SceneDirtyBits::DirtyGeometry);
        global_payload.clear_dirty(
            RenderGlobalPayload::SceneDirtyBits::DirtyLights);

        global_payload.InstanceCollection =
            render_param->InstanceCollection.get();
        global_payload.active_camera = camera_;

        // Most frames have no new callables and only need the readiness check.
        for (const auto& entry : *render_param->material_map) {
            if (const auto material = entry.second) {
                material->ensure_shader_ready(global_payload.shader_factory);
            }
        }

        // Check for material changes
        uint32_t current_material_version =
            global_payload.InstanceCollection->get_material_version();
        if (render_param->last_material_version != current_material_version) {
            global_payload.mark_dirty(
                RenderGlobalPayload::SceneDirtyBits::DirtyMaterials);
            RZ_UI_EVENT("scene.materials", "{} -> {}",
                        render_param->last_material_version, current_material_version);
            render_param->last_material_version = current_material_version;
        }

        // Check for geometry/buffer changes
        uint32_t current_geometry_version =
            global_payload.InstanceCollection->get_geometry_version();
        if (render_param->last_geometry_version != current_geometry_version) {
            global_payload.mark_dirty(
                RenderGlobalPayload::SceneDirtyBits::DirtyGeometry);
            RZ_UI_EVENT("scene.geometry", "{} -> {}",
                        render_param->last_geometry_version, current_geometry_version);
            render_param->last_geometry_version = current_geometry_version;
        }

        // #1 (auto-trigger): poll every zero-copy grid-field registry buffer
        // ("grid_field/" keys, see RHI/grid_field_desc.hpp). A sim node bumps
        // its key's version every frame it packs a new field via a path that
        // bypasses USD primvars, so Hydra never dirties the volume prim and
        // the geometry_version check above stays stale. Detecting a bump here
        // marks DirtyGeometry, which the path_tracing node turns into a
        // reset_accumulation. This is the correct auto path for interleaved
        // sim+render, generic over any grid-field producer (paint, future
        // fluid sims, ...).
        {
            for (auto& [key, ver] :
                 SharedGPUBufferRegistry::get().list_versions(
                     Ruzino::kGridFieldKeyPrefix)) {
                auto& last = render_param->last_grid_field_versions[key];
                if (ver != last) {
                    global_payload.mark_dirty(
                        RenderGlobalPayload::SceneDirtyBits::DirtyGeometry);
                    last = ver;
                }
            }
        }

        // #2 (debug points): refresh the wetbrush debug point clouds
        // (particles / voxels / bristles, keys wetbrush_debug_*). Their
        // positions change every sim frame, so their AABB BLAS must be
        // rebuilt — unlike the paint volume, whose slab AABB is static and
        // whose contents flow through the bindless buffer untouched. Runs
        // here (render-thread callback, outside Hydra SyncAll) because
        // driving it via change-tracker dirty from inside Sync corrupted the
        // sync pass (uniform black-pixel speckle).
        Hd_RUZINO_Points::refresh_debug_prims(render_param);

        uint32_t current_light_version =
            global_payload.InstanceCollection->get_light_version();
        if (render_param->last_light_version != current_light_version) {
            global_payload.mark_dirty(
                RenderGlobalPayload::SceneDirtyBits::DirtyLights);
            RZ_UI_EVENT("scene.lights", "{} -> {}",
                        render_param->last_light_version, current_light_version);
            render_param->last_light_version = current_light_version;
        }

        global_payload.resource_allocator.gc();

        global_payload.lens_system = render_param->lens_system;

        // Fold any host-requested force-reset
        // (HydraRenderer::reset_accumulation) into this frame's reset signal
        // BEFORE clearing the auto-reset path. The accumulate node reads
        // reset_accumulation during execute() below; setting it here ensures
        // the request survives from the prior frame.
        if (render_param->pending_force_reset_accumulation) {
            global_payload.reset_accumulation = true;
        }
        else {
            global_payload.reset_accumulation = false;
        }

        // Find a present node to use as required_node so the tree actually
        // executes. Without this, execute() calls compile(tree, nullptr) which
        // only marks ALWAYS_REQUIRED nodes.
        auto* required_node = find_render_output(*node_system->get_node_tree());

        {
            ui_trace::Scope execute("renderer.graph");
            node_system->execute(false, required_node);
        }

        // Consume the force-reset request now that the accumulate node has run.
        render_param->pending_force_reset_accumulation = false;

        // Clear dirty flags after execution
        // Note: nodes should clear specific flags as they handle them
    }

    for (size_t i = 0; i < _aovBindings.size(); ++i) {
        std::string present_name;

        if (_aovBindings[i].aovName == HdAovTokens->depth) {
            present_name = "present_depth";
        }

        if (_aovBindings[i].aovName == HdAovTokens->color) {
            present_name = "present_color";
        }

        // Find ALL present nodes of this type and store each one with data
        for (auto&& node : node_system->get_node_tree()->nodes) {
            std::string node_id(node->typeinfo->id_name);
            if (node_id != present_name) {
                continue;  // Skip non-matching nodes
            }

            // Try to fetch texture from this node
            assert(node->get_inputs().size() == 1);
            auto output_socket = node->get_inputs()[0];
            entt::meta_any data;
            node_system->get_node_tree_executor()
                ->sync_node_to_external_storage(output_socket, data);

            if (!data) {
                spdlog::warn(
                    "Present node '{}' input socket has no data",
                    node->ui_name);
                continue;  // Skip nodes with no data
            }

            // The present node's input holds an nvrhi::TextureHandle
            // (nvrhi::RefCountPtr<nvrhi::ITexture>) produced by upstream render
            // nodes. entt's meta_any::cast<T>() / try_cast route through the
            // meta node table, which is resolved per-DLL; when the value was
            // produced by a different render-node DLL (e.g. path_tracing.dll),
            // that lookup fails even though data holds a valid texture of the
            // exact concrete type. The present node's single input is declared
            // as TextureHandle, so extract it directly via base().data() after
            // confirming the held type's RTTI name matches
            // RefCountPtr<ITexture>.
            nvrhi::TextureHandle texture;
            bool extracted = false;
            if (auto dt = data.type()) {
                std::string tname(dt.info().name());
                if (tname.find("RefCountPtr") != std::string::npos &&
                    tname.find("ITexture") != std::string::npos) {
                    texture =
                        *static_cast<const nvrhi::TextureHandle*>(
                            data.base().data());
                    extracted = true;
                }
            }
            if (!extracted) {
                spdlog::warn(
                    "Present node '{}' data is not a TextureHandle",
                    node->ui_name);
                continue;  // Skip invalid textures
            }
            if (!texture) {
                spdlog::warn(
                    "Present node '{}' extracted texture is null (upstream "
                    "render produced empty output)",
                    node->ui_name);
                continue;  // Skip invalid textures
            }

            // Store texture with node's UI name
            std::string texture_name =
                node->ui_name.empty() ? present_name : node->ui_name;
            render_param->presented_textures[texture_name] = texture;

            // Keep backward compatibility: first texture becomes default
            if (render_param->default_texture_name.empty()) {
                render_param->default_texture_name = texture_name;
                const auto revision =
                    node_system->get_node_tree()->topology_revision();
                if (!revision || origin_revision_ != revision ||
                    origin_socket_ != output_socket->instance) {
                    color_aov_top_left_ = top_left_origin(node.get());
                    origin_revision_ = revision;
                    origin_socket_ = output_socket->instance;
                }
            }

            // Update render buffer
            auto rb = static_cast<Hd_RUZINO_RenderBuffer*>(
                _aovBindings[i].renderBuffer);
#ifdef RUZINO_DIRECT_VK_DISPLAY
            // Already stored above
#else
            rb->Present(texture);
#endif
            rb->SetConverged(true);
        }

        // Create empty texture if nothing was presented
        if (render_param->default_texture_name.empty()) {
            auto empty_tex = create_empty_texture(
                GfVec2i{ 16, 16 }, nvrhi::Format::RGBA32_FLOAT);
            render_param->presented_textures["_empty"] = empty_tex;
            render_param->default_texture_name = "_empty";
        }
    }

    node_system->finalize();

    // executor->finalize(node_tree);
}

void Hd_RUZINO_Renderer::Clear()
{
    for (size_t i = 0; i < _aovBindings.size(); ++i) {
        if (_aovBindings[i].clearValue.IsEmpty()) {
            continue;
        }

        auto rb =
            static_cast<Hd_RUZINO_RenderBuffer*>(_aovBindings[i].renderBuffer);
        rb->Clear();
    }
}

void Hd_RUZINO_Renderer::SetAovBindings(
    const HdRenderPassAovBindingVector& aovBindings)
{
    _aovBindings = aovBindings;
    _aovNames.resize(_aovBindings.size());
    for (size_t i = 0; i < _aovBindings.size(); ++i) {
        _aovNames[i] = HdParsedAovToken(_aovBindings[i].aovName);
    }

    // Re-validate the attachments.
    _aovBindingsNeedValidation = true;
}

void Hd_RUZINO_Renderer::MarkAovBuffersUnconverged()
{
    for (size_t i = 0; i < _aovBindings.size(); ++i) {
        auto rb =
            static_cast<Hd_RUZINO_RenderBuffer*>(_aovBindings[i].renderBuffer);
        rb->SetConverged(false);
    }
}

void Hd_RUZINO_Renderer::renderTimeUpdateCamera(
    const HdRenderPassStateSharedPtr& renderPassState)
{
    camera_ =
        static_cast<const Hd_RUZINO_Camera*>(renderPassState->GetCamera());
    if (camera_)
        camera_->update(renderPassState);
}

bool Hd_RUZINO_Renderer::nodetree_modified()
{
    //    return render_param->node_tree->GetDirty();
    return false;
}

bool Hd_RUZINO_Renderer::nodetree_modified(bool new_status)
{
    // auto old_status = render_param->node_tree->GetDirty();
    // render_param->node_tree->SetDirty(new_status);
    // return old_status;

    return false;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
