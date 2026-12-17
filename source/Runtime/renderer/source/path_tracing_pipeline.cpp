#include "path_tracing_pipeline.h"
#include "RHI/interaction_trace.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <stdexcept>
#include <unordered_map>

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

namespace {
constexpr uint32_t first_custom_eval = 3;  // standard, preview, fallback
// Stable SBT order, independent of which sky was active at startup. Only
// bundle shipped paths. An arbitrary user file must not affect other skies.
constexpr std::array builtin_skies{
    "callables/eval_dome_light_default.slang",
    "callables/eval_dome_light_hosek_wilkie.slang",
    "callables/eval_dome_light_procedural_sky.slang",
    "callables/eval_dome_light_procedural_sky_full_spec.slang",
};
}

std::string path_tracing_dome_shader(const RenderGlobalPayload& scene)
{
    std::string path;
    int count = 0;
    bool has_dome = false;
    for (auto* light : scene.get_lights()) {
        if (!light || light->GetLightType() != pxr::HdPrimTypeTokens->domeLight) {
            continue;
        }
        auto* dome = dynamic_cast<Hd_RUZINO_Dome_Light*>(light);
        has_dome |= dome != nullptr;
        if (dome && dome->HasValidShader() && ++count == 1) {
            path = dome->GetShaderPath();
        }
    }
    if (count > 1) {
        spdlog::warn(
            "Multiple dome lights with custom shaders found ({}), using the first",
            count);
    }
    // The default callable implements the inline texture/solid-color path.
    // Selecting "(none)" on a dome can therefore reuse the same pipeline.
    if (has_dome && path.empty())
        return builtin_skies.front();
    return path;
}

const PathTracingCompileFailure* PathTracingPipeline::compile_failure(
    Hd_RUZINO_RenderInstanceCollection& instances,
    bool sampled_spectrum,
    const std::string& dome_shader)
{
    auto& failed = instances.path_tracing_failure;
    if (!failed)
        return nullptr;

    // A failed compile must not block the next edit. Poll files only while
    // failed and allow a later retry for includes or transient compiler errors.
    const auto now = std::chrono::steady_clock::now();
    if (failed->shader_version != instances.get_material_shader_version() ||
        failed->sampled_spectrum != sampled_spectrum ||
        failed->dome_shader != dome_shader || now >= failed->retry) {
        failed.reset();
    }
    else if (now >= failed->next_check) {
        failed->next_check = now + std::chrono::milliseconds(500);
        if (failed->program->get_desc().check_shader_updated())
            failed.reset();
    }
    return failed.get();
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
    ui_trace::Scope setup("pt.pipeline_setup", 0,
                          background ? "prewarm" : "on_demand");
    {
        ui_trace::Scope build("pt.build_program", 0);
        build_program(scene, instances);
    }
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
                ui_trace::Scope prewarm("dxr.prewarm", 0);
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

PathTracingPipeline::~PathTracingPipeline()
{
    // The driver may still read shader code and binding layouts.
    if (pending_.valid()) {
        ui_trace::Scope wait("dxr.discard_wait");
        pending_.wait();
    }
    context_.reset();
    vars_.reset();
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
    ui_trace::Scope finish("dxr.finish");
    if (pending_.valid()) {
        spdlog::info("Path tracing waiting for DXR prewarm");
        try {
            ui_trace::Scope wait("dxr.prewarm_wait", 0);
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

bool PathTracingPipeline::select_dome_shader(const std::string& path)
{
    const auto it = std::find(dome_shaders_.begin(), dome_shaders_.end(), path);
    if (it == dome_shaders_.end())
        return false;
    selected_dome_ = static_cast<uint32_t>(it - dome_shaders_.begin());
    dome_shader_path_ = path;
    return true;
}

uint32_t PathTracingPipeline::dome_slot() const
{
    return first_custom_eval + static_cast<uint32_t>(custom_evaluators_.size()) +
           selected_dome_;
}

uint32_t PathTracingPipeline::fetch_base() const
{
    return first_custom_eval + static_cast<uint32_t>(
                                   custom_evaluators_.size() + dome_shaders_.size());
}

uint32_t PathTracingPipeline::material_count() const
{
    return static_cast<uint32_t>(fetch_names_.size());
}

bool PathTracingPipeline::has_dome_shader() const
{
    return !dome_shader_path_.empty();
}

bool PathTracingPipeline::shader_updated() const
{
    return program_->get_desc().check_shader_updated();
}

void PathTracingPipeline::build_program(
    RenderGlobalPayload& scene,
    Hd_RUZINO_RenderInstanceCollection& instances)
{
    const auto shader_version = instances.get_material_shader_version();
    spdlog::info("Creating path tracing shader program");
    ProgramDesc program_desc;
    program_desc.set_path("path_tracing.slang");
    // cloud_intersection.slang holds the importable cloud helpers (density,
    // light-march, slab test); the Cloud* hit-group entry points live
    // inside path_tracing.slang (same TU, so they see file-level
    // RayPayload). pt_medium.slang tracks overlapping media in RayGen.
    // volume_intersection.slang holds the importable voxel-grid
    // sampler + slab test for the Volume* hit groups (slots 4/5); its
    // entry points also live in path_tracing.slang.
    program_desc.add_path("cloud_intersection.slang");
    program_desc.add_path("cloud_unbiased.slang");
    program_desc.add_path("pt_medium.slang");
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

    // A built-in sky edit changes only the callable index in ptConstants.
    // Keep material fetch and opacity slots fixed across the entire set.
    if (has_dome_shader()) {
        if (std::find(builtin_skies.begin(), builtin_skies.end(),
                      dome_shader_path_) != builtin_skies.end()) {
            dome_shaders_.assign(builtin_skies.begin(), builtin_skies.end());
        }
        else {
            dome_shaders_.push_back(dome_shader_path_);
        }
        select_dome_shader(dome_shader_path_);
        const auto root = SlangShaderCompiler::get_shader_dir(ShaderDirType::Renderer);
        for (const auto& path : dome_shaders_)
            program_desc.add_path((root / path).string());
    }

    auto& materials = scene.get_materials();

    std::unordered_map<std::string, std::filesystem::path> custom_sources;

    for (const auto& material : materials) {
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
        if (location >= fetch_names_.size())
            fetch_names_.resize(location + 1);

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
            // The shader exports eval_<name>. Sharing a file must not inject
            // its source or the two generated fetch functions more than once.
            const auto name = material.second->GetMaterialName();
            fetch_names_[location] = "fetch_" + name;
            const auto [source, inserted] =
                custom_sources.try_emplace(name, shader_path);
            if (!inserted) {
                if (source->second != shader_path &&
                    !std::filesystem::equivalent(source->second, shader_path))
                    throw std::runtime_error(
                        "Conflicting custom shader entry eval_" + name + ": " +
                        source->second.string() + " and " + shader_path.string());
                RZ_UI_EVENT("pt.share_shader", "{} slot={} eval={}",
                            material.first.GetText(), location, name);
                continue;
            }
            program_desc.add_path(shader_path.string());
            const auto eval_index = first_custom_eval + custom_evaluators_.size();
            custom_evaluators_.push_back("eval_" + name);

            spdlog::info(
                "Material '{}': Custom eval shader '{}' at index {}",
                material.first.GetText(),
                shader_path.string(),
                eval_index);

            // Generate fetch callable wrapper and opacity wrapper
            std::string fetch_wrapper =
                R"(
import callable_data;
import Scene.BindlessMaterial;

[shader("callable")]
void fetch_)" + name +
                R"((inout FetchCallableData data)
{
// Custom shader material - no data to fetch, just set shader_type_id
data.shader_type_id = )" +
                std::to_string(eval_index) + R"(;
}

[shader("callable")]
void fetch_)" + name +
                R"(_opacity(inout FetchCallableData data)
{
// Custom shader material - assume fully opaque
data.shader_type_id = )" +
                std::to_string(eval_index) + R"(;
data.material_params_index = asuint(1.0f);
data.shadowOpacity = 1.0f;
data.opacityColor = float3(1.0, 1.0, 1.0);
}
)";
            program_desc.add_source_code(fetch_wrapper);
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
            fetch_names_[location] = mat_name;
        }
    }

    RZ_UI_EVENT("pt.request_program", "slots={} custom_evals={} dome={}",
                fetch_names_.size(), custom_evaluators_.size(), has_dome_shader());
    ui_trace::Scope program("pt.acquire_program", 0);
    program_ = allocator_.create(program_desc);
    if (!program_ || !program_->get_error_string().empty()) {
        auto error = program_ ? program_->get_error_string() :
                                std::string("Path tracing program allocation failed");
        if (program_) {
            const auto now = std::chrono::steady_clock::now();
            instances.path_tracing_failure =
                std::make_unique<PathTracingCompileFailure>(
                    program_, shader_version, use_sampled_spectrum_,
                    dome_shader_path_, now, now + std::chrono::seconds(60));
            ui_trace::emit("pt.compile_failed", error);
        }
        shader_error("path_tracing", error.c_str());
        throw std::runtime_error(error);
    }
    instances.path_tracing_failure.reset();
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
    // Preserve the TLAS slot numbering. Stochastic transport bypasses
    // cloud hit groups so that overlapping layers compete on one segment.
    context.announce_hitgroup(
        "CloudClosestHit", "", "CloudIntersection", 8);
    context.announce_hitgroup(
        "CloudShadowHit", "", "CloudIntersection", 9);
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

    for (uint32_t i = 0; i < custom_evaluators_.size(); ++i)
        context.announce_callable(
            custom_evaluators_[i], first_custom_eval + i, nullptr);

    const auto dome_base = first_custom_eval + static_cast<uint32_t>(custom_evaluators_.size());
    for (uint32_t i = 0; i < dome_shaders_.size(); ++i) {
        const auto name = std::filesystem::path(dome_shaders_[i]).stem().string();
        context.announce_callable(name, dome_base + i, nullptr);
    }

    // SBT export names are indexed by slot. Multiple slots can reference
    // the same compiled entry point, including its opacity counterpart.
    const auto base_fetch_index = fetch_base();
    const auto base_opacity_index = base_fetch_index + material_count();
    for (uint32_t slot = 0; slot < material_count(); ++slot) {
        const auto& fetch = fetch_names_[slot];
        if (fetch.empty())
            continue;
        context.announce_callable(fetch, base_fetch_index + slot, nullptr);
        context.announce_callable(
            fetch + "_opacity", base_opacity_index + slot, nullptr);
    }
}

RUZINO_NAMESPACE_CLOSE_SCOPE
