#include "path_tracing_pipeline.h"

#include <filesystem>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "RHI/shaderCompiler.h"
#include "hd_RUZINO/render_global_payload.hpp"
#include "hd_RUZINO/render_node_base.h"
#include "light.h"
#include "material/material.h"
#include "renderTLAS.h"

#undef resource_allocator
#undef shader_factory

RUZINO_NAMESPACE_OPEN_SCOPE

std::string path_tracing_dome_shader(const RenderGlobalPayload& scene)
{
    std::string path;
    int count = 0;
    for (auto* light : scene.get_lights()) {
        if (!light || light->GetLightType() != pxr::HdPrimTypeTokens->domeLight) {
            continue;
        }
        auto* dome = dynamic_cast<Hd_RUZINO_Dome_Light*>(light);
        if (dome && dome->HasValidShader() && ++count == 1) {
            path = dome->GetShaderPath();
        }
    }
    if (count > 1) {
        spdlog::warn(
            "Multiple dome lights with custom shaders found ({}), using the first",
            count);
    }
    return path;
}

PathTracingPipeline::PathTracingPipeline(
    RenderGlobalPayload& scene,
    Hd_RUZINO_RenderInstanceCollection& instances,
    bool sampled_spectrum,
    std::string dome_shader,
    bool background)
    : allocator_(scene.resource_allocator),
      use_sampled_spectrum_(sampled_spectrum),
      dome_shader_path_(std::move(dome_shader))
{
    try {
        build_program(scene);
        if (background) {
            material_key_ = material_key(scene);
        }
        vars_ = std::make_unique<ProgramVars>(allocator_, program_);
        const auto& bindless = instances.bindlessData;
        vars_->set_descriptor_table(
            "t_BindlessBuffers",
            bindless.bufferDescriptorTableManager->GetDescriptorTable(),
            bindless.bufferBindlessLayout);
        vars_->set_descriptor_table(
            "t_BindlessTextures",
            bindless.textureDescriptorTableManager->GetDescriptorTable(),
            bindless.textureBindlessLayout);
        context_ = std::make_unique<RaytracingContext>(allocator_, *vars_);
        announce_shaders();

        if (background) {
            auto desc = context_->describe_pipeline();
            auto device = nvrhi::DeviceHandle(allocator_.device);
            pending_ = std::async(
                std::launch::async,
                [device = std::move(device), desc = std::move(desc)] {
                    spdlog::info("DXR prewarm started");
                    auto pipeline = device->createRayTracingPipeline(desc);
                    spdlog::info("DXR prewarm finished");
                    return pipeline;
                });
        }
        else {
            context_->finish_announcing_shader_names();
        }
    }
    catch (...) {
        if (!context_ && program_) {
            allocator_.destroy(program_);
        }
        throw;
    }
}

PathTracingPipeline::~PathTracingPipeline()
{
    // The driver may still read shader code and binding layouts.
    if (pending_.valid()) {
        pending_.wait();
    }
}

std::vector<PathTracingPipeline::MaterialKey> PathTracingPipeline::material_key(
    const RenderGlobalPayload& scene)
{
    std::vector<MaterialKey> key;
    key.reserve(scene.get_materials().size());
    for (const auto& [path, material] : scene.get_materials()) {
        if (material && material->GetMaterialLocation() != unsigned(-1)) {
            key.emplace_back(
                path, material->GetMaterialLocation(),
                material->get_shader_generation());
        }
    }
    return key;
}

bool PathTracingPipeline::matches(
    const RenderGlobalPayload& scene,
    bool sampled_spectrum,
    const std::string& dome_shader) const
{
    return sampled_spectrum == use_sampled_spectrum_ &&
           dome_shader == dome_shader_path_ &&
           material_key(scene) == material_key_;
}

void PathTracingPipeline::finish_preparing()
{
    if (pending_.valid()) {
        spdlog::info("Path tracing waiting for DXR prewarm");
        try {
            auto pipeline = pending_.get();
            if (pipeline) {
                context_->set_pipeline(std::move(pipeline));
                return;
            }
        }
        catch (const std::exception& error) {
            spdlog::warn("DXR prewarm failed: {}", error.what());
        }
        context_->finish_announcing_shader_names();
    }
}

uint32_t PathTracingPipeline::dome_slot() const
{
    return 3u + static_cast<uint32_t>(custom_shader_eval_indices_.size());
}

uint32_t PathTracingPipeline::fetch_base() const
{
    return dome_slot() + (has_dome_shader() ? 1u : 0u);
}

uint32_t PathTracingPipeline::material_count() const
{
    return static_cast<uint32_t>(callable_shaders_.size());
}

bool PathTracingPipeline::has_dome_shader() const
{
    return !dome_shader_path_.empty();
}

bool PathTracingPipeline::shader_updated() const
{
    return program_->get_desc().check_shader_updated();
}

void PathTracingPipeline::build_program(RenderGlobalPayload& scene)
{
    spdlog::info("Creating path tracing shader program");
    ProgramDesc program_desc;
    program_desc.set_path("path_tracing.slang");
    // cloud_intersection.slang holds the importable cloud helpers (density,
    // light-march, slab test); the Cloud* hit-group entry points live
    // inside path_tracing.slang (same TU, so they see file-level
    // RayPayload). cloud_unbiased.slang is the delta/ratio-tracking module
    // for the unbiased cloud pipeline (UnbiasedCloud* hit groups, slots
    // 8/9). volume_intersection.slang holds the importable voxel-grid
    // sampler + slab test for the Volume* hit groups (slots 4/5); its
    // entry points also live in path_tracing.slang.
    program_desc.add_path("cloud_intersection.slang");
    program_desc.add_path("cloud_unbiased.slang");
    program_desc.add_path("volume_intersection.slang");
    program_desc.shaderType = nvrhi::ShaderType::AllRayTracing;
#if 0

    program_desc.nvapi_support = true;

    // Enable Shader Execution Reordering (SER) via NVAPI
    program_desc.hlslExtensionsUAV = 127;
    spdlog::info(
        "Enabling Shader Execution Reordering (SER) with NVAPI extension "
        "slot u127");
#endif

    // Define macro for spectrum type
    if (use_sampled_spectrum_) {
        program_desc.define("USE_SAMPLED_SPECTRUM", "1");
        spdlog::info("Using Sampled Spectrum");
    }
    else {
        program_desc.define("USE_RGB_SPECTRUM", "1");
        spdlog::info("Using RGB Spectrum");
    }

    // Define macro for dome light custom shader
    if (has_dome_shader()) {
        program_desc.define("USE_DOME_LIGHT_CALLABLE", "1");
        spdlog::info("Enabling dome light callable shader");
    }
    else {
        program_desc.define("USE_DOME_LIGHT_CALLABLE", "0");
    }

    // Add callable shader files
    program_desc.add_path("callables/eval_fallback.slang");
    program_desc.add_path("callables/eval_standard_surface.slang");
    program_desc.add_path("callables/eval_preview_surface.slang");

    // Add dome light custom shader if it exists
    if (has_dome_shader()) {
        // Path already validated above
        std::filesystem::path shader_path(dome_shader_path_);
        if (!shader_path.is_absolute()) {
            shader_path = std::filesystem::path(
                              SlangShaderCompiler::get_shader_dir(
                                  ShaderDirType::Renderer)) /
                          dome_shader_path_;
        }

        program_desc.add_path(shader_path.string());
        spdlog::info("Added dome light shader: {}", shader_path.string());
    }

    auto& materials = scene.get_materials();

    // Track next available eval callable index (after standard ones: 0,1,2)
    int next_eval_index = 3;

    for (auto material : materials) {
        if (material.second == nullptr) {
            spdlog::warn(
                "Null material found in path tracing node, {}",
                material.first.GetText());
            throw std::runtime_error("Invalid path tracing material");
        }
        auto location = material.second->GetMaterialLocation();
        if (location == -1) {
            continue;
        }

        // Check if this is a custom shader material
        if (material.second->HasValidShader()) {
            // This is a custom eval callable - add shader file by path
            std::filesystem::path shader_path(
                material.second->GetShaderPath());
            if (!shader_path.is_absolute()) {
                shader_path = std::filesystem::path(
                                  SlangShaderCompiler::get_shader_dir(
                                      ShaderDirType::Renderer)) /
                              material.second->GetShaderPath();
            }
            program_desc.add_path(shader_path.string());

            // Store the eval index for this material
            custom_shader_eval_indices_[location] = next_eval_index;
            callable_shaders_[location] =
                material.second->GetMaterialName();

            spdlog::info(
                "Material '{}': Custom eval shader '{}' at index {}",
                material.first.GetText(),
                shader_path.string(),
                next_eval_index);

            // Generate fetch callable wrapper and opacity wrapper
            std::string fetch_wrapper =
                R"(
import callable_data;
import Scene.BindlessMaterial;

[shader("callable")]
void fetch_)" + material.second->GetMaterialName() +
                R"((inout FetchCallableData data)
{
// Custom shader material - no data to fetch, just set shader_type_id
data.shader_type_id = )" +
                std::to_string(next_eval_index) + R"(;
}

[shader("callable")]
void fetch_)" + material.second->GetMaterialName() +
                R"(_opacity(inout FetchCallableData data)
{
// Custom shader material - assume fully opaque
data.shader_type_id = )" +
                std::to_string(next_eval_index) + R"(;
data.material_params_index = asuint(1.0f);
data.shadowOpacity = 1.0f;
data.opacityColor = float3(1.0, 1.0, 1.0);
}
)";
            program_desc.add_source_code(fetch_wrapper);

            next_eval_index++;
        }
        else {
            // Regular MaterialX material - use fetch+eval pattern
            auto shader_source = material.second->GetShader(scene.shader_factory);
            auto mat_name = material.second->GetMaterialName();

            if (mat_name.empty() || shader_source.empty()) {
                spdlog::warn(
                    "Material '{}': shader not ready (name='{}'), "
                    "skipping",
                    material.first.GetText(),
                    mat_name);
                continue;
            }

            program_desc.add_source_code(shader_source);
            callable_shaders_[location] = mat_name;
        }
    }

    program_ = allocator_.create(program_desc);
    if (!program_ || !program_->get_error_string().empty()) {
        auto error = program_ ? program_->get_error_string() :
                                std::string("Path tracing program allocation failed");
        shader_error("path_tracing", error.c_str());
        throw std::runtime_error(error);
    }
}

void PathTracingPipeline::announce_shaders()
{
    auto& context = *context_;
    context.announce_raygeneration("RayGen");
    context.announce_hitgroup(
        "ClosestHit",
        "LightBackfaceAnyHit",
        "",
        0);  // Primary ray hit group at index 0 (triangles); the anyhit
             // culls back-face hits of light proxy quads (see-through)
    context.announce_hitgroup(
        "ShadowHit",
        "LightShadowAnyHit",
        "",
        1);  // Shadow ray hit group at index 1 (triangles); the anyhit
             // lets shadow rays pass through light proxy quads entirely
    context.announce_hitgroup(
        "SphereClosestHit",
        "",
        "SphereIntersection",
        2);  // Sphere primary ray with custom intersection
    context.announce_hitgroup(
        "SphereShadowHit",
        "",
        "SphereIntersection",
        3);  // Sphere shadow ray with custom intersection
    // Volumetric cloud hit groups (slots 6/7). A Cloud volume rprim sets
    // instanceContributionToHitGroupIndex=6, so radiance rays route to slot
    // 6 (CloudClosestHit + CloudIntersection) and shadow rays to slot 7
    // (CloudShadowHit + CloudIntersection).
    context.announce_hitgroup(
        "CloudClosestHit", "", "CloudIntersection", 6);
    context.announce_hitgroup("CloudShadowHit", "", "CloudIntersection", 7);
    // Unbiased cloud pipeline (volumeType="cloud_unbiased"): same slab
    // intersection, but delta-tracking integration (cloud_unbiased.slang).
    // Slots 8 (radiance) / 9 (shadow) keep the biased slots 6/7 untouched.
    context.announce_hitgroup(
        "UnbiasedCloudClosestHit", "", "CloudIntersection", 8);
    context.announce_hitgroup(
        "UnbiasedCloudShadowHit", "", "CloudIntersection", 9);
    // Generic voxel grid volume hit groups (slots 4/5). A GridVolume
    // (VolumeKind::GridVolume, the paint density+color slab) sets
    // instanceContributionToHitGroupIndex=4: radiance rays route to slot 4
    // (VolumeClosestHit + VolumeIntersection), shadow rays to slot 5
    // (VolumeShadowHit + VolumeIntersection). Entry points live in
    // path_tracing.slang; helpers in volume_intersection.slang.
    context.announce_hitgroup(
        "VolumeClosestHit", "", "VolumeIntersection", 4);
    context.announce_hitgroup(
        "VolumeShadowHit", "", "VolumeIntersection", 5);
    // Capsule hit groups (slots 10/11) — debug bristles. Routed to points
    // instances in registry segments mode (instanceContribution 10, see
    // Hd_RUZINO_Points::updateTLAS). Slots 10/11 keep clear of the volume
    // (4/5) and cloud (6/7, 8/9) families.
    context.announce_hitgroup(
        "CapsuleClosestHit", "", "CapsuleIntersection", 10);
    context.announce_hitgroup(
        "CapsuleShadowHit", "", "CapsuleIntersection", 11);
    context.announce_miss("Miss", 0);  // Primary ray miss shader at index 0
    context.announce_miss(
        "ShadowMiss", 1);  // Shadow ray miss shader at index 1

    // Register shared material evaluation callables at fixed indices
    // Pass nullptr for local root signature since these callables use
    // global resources
    context.announce_callable(
        "eval_standard_surface",
        0,
        nullptr);  // shader_type_id = 0
    context.announce_callable(
        "eval_preview_surface", 1, nullptr);  // shader_type_id = 1
    context.announce_callable("eval_fallback", 2, nullptr);

    // Register custom shader eval callables starting from index 3
    for (auto& entry : custom_shader_eval_indices_) {
        unsigned material_location = entry.first;
        unsigned eval_index = entry.second;
        std::string callable_name =
            "eval_" + callable_shaders_[material_location];
        context.announce_callable(callable_name, eval_index, nullptr);
        spdlog::info(
            "Registered custom eval callable '{}' at index {}",
            callable_name,
            eval_index);
    }

    // Register dome light custom callable after custom material evals
    if (has_dome_shader()) {
        // Extract callable name from shader path
        std::filesystem::path shader_path(dome_shader_path_);
        std::string callable_name = shader_path.stem().string();
        const auto dome_index = dome_slot();
        context.announce_callable(callable_name, dome_index, nullptr);
        spdlog::info(
            "Registered dome light callable '{}' at index {}",
            callable_name,
            dome_index);
    }

    // Register per-material data fetch callables
    const auto base_fetch_index = fetch_base();
    for (auto& callable : callable_shaders_) {
        std::string fetch_name =
            custom_shader_eval_indices_.count(callable.first) > 0
                ? "fetch_" + callable.second  // Custom shader fetch wrapper
                : callable.second;            // MaterialX fetch callable
        context.announce_callable(
            fetch_name, base_fetch_index + callable.first, nullptr);
    }

    // Register per-material opacity fetch callables
    // These are placed after all fetch callables
    const auto base_opacity_index = base_fetch_index + material_count();
    for (auto& callable : callable_shaders_) {
        std::string opacity_name =
            custom_shader_eval_indices_.count(callable.first) > 0
                ? "fetch_" + callable.second +
                      "_opacity"  // Custom shader opacity wrapper
                : callable.second +
                      "_opacity";  // MaterialX opacity callable
        context.announce_callable(
            opacity_name, base_opacity_index + callable.first, nullptr);
        spdlog::info(
            "Registered opacity callable '{}' at index {}",
            opacity_name,
            base_opacity_index + callable.first);
    }
}

RUZINO_NAMESPACE_CLOSE_SCOPE
