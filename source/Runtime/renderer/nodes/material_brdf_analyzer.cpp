#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>

#include "../source/renderTLAS.h"
#include "GPUContext/compute_context.hpp"
#include "GPUContext/raytracing_context.hpp"
#include "RHI/shaderCompiler.h"
#include "Scene/MaterialParamsBuffer.slang"
#include "hd_RUZINO/render_node_base.h"
#include "material/material.h"
#include "nodes/core/def/node_def.hpp"

NODE_DEF_OPEN_SCOPE

NODE_DECLARATION_FUNCTION(material_brdf_analyzer)
{
    b.add_input<float>("Incident Direction X").default_val(0.0f);
    b.add_input<float>("Incident Direction Y").default_val(0.0f);
    b.add_input<float>("Incident Direction Z").default_val(1.0f);
    b.add_input<float>("UV X").default_val(0.5f);
    b.add_input<float>("UV Y").default_val(0.5f);
    b.add_input<int>("Material ID").default_val(0).min(-1).max(100);
    b.add_input<int>("Resolution").min(32).max(2048).default_val(512);
    b.add_input<int>("Num Samples").min(100).max(1000000).default_val(10000);

    b.add_input<bool>("Transmission").default_val(false);

    b.add_output<nvrhi::TextureHandle>("BRDF Eval");
    b.add_output<nvrhi::TextureHandle>("PDF");
    b.add_output<nvrhi::TextureHandle>("Sample Distribution");
    b.add_output<nvrhi::TextureHandle>("Importance Test");
    b.add_output<nvrhi::TextureHandle>("Delta Events");
}

namespace {
struct alignas(16) AnalysisConstants {
    pxr::GfVec3f view_direction;
    uint32_t material_id;
    pxr::GfVec2f uv;
    uint32_t resolution;
    uint32_t num_samples;
    uint32_t pass;
    uint32_t eval_override;
    uint32_t transmission;
};
static_assert(sizeof(AnalysisConstants) == 48);

constexpr uint32_t kFallbackEval = 2;
constexpr uint32_t kSelectedCallable = 3;
constexpr uint32_t kFetchEvaluation = std::numeric_limits<uint32_t>::max();
}  // namespace

NODE_EXECUTION_FUNCTION(material_brdf_analyzer)
{
    using namespace nvrhi;

    const int material_id = params.get_input<int>("Material ID");
    const auto resolution = static_cast<uint32_t>(
        std::clamp(params.get_input<int>("Resolution"), 32, 2048));
    const auto num_samples = static_cast<uint32_t>(
        std::clamp(params.get_input<int>("Num Samples"), 100, 1000000));
    pxr::GfVec3f view_direction(
        params.get_input<float>("Incident Direction X"),
        params.get_input<float>("Incident Direction Y"),
        params.get_input<float>("Incident Direction Z"));
    const float length = view_direction.GetLength();
    if (!std::isfinite(length) || length == 0.0f) {
        spdlog::warn("material_brdf_analyzer: invalid incident direction");
        return false;
    }
    view_direction /= length;

    const auto& materials = global_payload.get_materials();
    const auto selected = std::find_if(
        materials.begin(), materials.end(), [&](const auto& entry) {
            return material_id >= 0 && entry.second &&
                   entry.second->GetMaterialLocation() ==
                       static_cast<unsigned>(material_id);
        });
    if (material_id != -1 && selected == materials.end()) {
        spdlog::warn(
            "material_brdf_analyzer: unknown material ID {}", material_id);
        return false;
    }

    ProgramDesc ray_desc;
    ray_desc.set_path("material_brdf_eval.slang");
    ray_desc.shaderType = ShaderType::AllRayTracing;
    ray_desc.add_path("callables/eval_standard_surface.slang");
    ray_desc.add_path("callables/eval_preview_surface.slang");
    ray_desc.add_path("callables/eval_fallback.slang");

    uint32_t eval_override = kFallbackEval;
    std::string selected_callable = "eval_fallback";
    if (selected != materials.end()) {
        auto& material = *selected->second;
        if (material.HasValidShader()) {
            std::filesystem::path path(material.GetShaderPath());
            if (!path.is_absolute()) {
                path = SlangShaderCompiler::get_shader_dir(
                           ShaderDirType::Renderer) /
                       path;
            }
            ray_desc.add_path(path.string());
            selected_callable = "eval_" + material.GetMaterialName();
            eval_override = kSelectedCallable;
        }
        else {
            auto source = material.GetShader(shader_factory);
            selected_callable = material.GetMaterialName();
            if (source.empty() || selected_callable.empty()) {
                spdlog::warn(
                    "material_brdf_analyzer: material shader is not ready");
                return false;
            }
            ray_desc.add_source_code(source);
            eval_override = kFetchEvaluation;
        }
    }

    auto program = resource_allocator.create(ray_desc);
    CHECK_PROGRAM_ERROR(program);
    MARK_DESTROY_NVRHI_RESOURCE(program);

    auto create_texture = [&](uint32_t width, uint32_t height) {
        TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = Format::RGBA32_FLOAT;
        desc.isUAV = true;
        desc.initialState = ResourceStates::UnorderedAccess;
        desc.keepInitialState = true;
        return resource_allocator.create(desc);
    };
    auto eval_output = create_texture(resolution, resolution);
    auto pdf_output = create_texture(resolution, resolution);
    auto sample_output = create_texture(resolution, resolution);
    auto importance_output = create_texture(resolution, resolution);
    auto delta_output = create_texture(2, 1);
    MARK_DESTROY_NVRHI_RESOURCE(eval_output);
    MARK_DESTROY_NVRHI_RESOURCE(pdf_output);
    MARK_DESTROY_NVRHI_RESOURCE(sample_output);
    MARK_DESTROY_NVRHI_RESOURCE(importance_output);
    MARK_DESTROY_NVRHI_RESOURCE(delta_output);

    auto create_buffer = [&](uint32_t stride, size_t count) {
        BufferDesc desc;
        desc.byteSize = count * stride;
        desc.structStride = stride;
        desc.canHaveUAVs = true;
        desc.initialState = ResourceStates::UnorderedAccess;
        desc.keepInitialState = true;
        return resource_allocator.create(desc);
    };
    // A synthetic surface has a single UV and frame for the entire dispatch.
    auto material_params = create_buffer(sizeof(MaterialParams), 1);
    auto eval_index = create_buffer(sizeof(uint32_t), 1);
    // Each bin stores its count and reciprocal PDF sum. The final pair is
    // the discrete sample count for each hemisphere.
    auto histogram = create_buffer(
        sizeof(uint32_t),
        2 * (static_cast<size_t>(resolution) * resolution + 1));
    MARK_DESTROY_NVRHI_RESOURCE(material_params);
    MARK_DESTROY_NVRHI_RESOURCE(eval_index);
    MARK_DESTROY_NVRHI_RESOURCE(histogram);

    SamplerDesc sampler_desc;
    sampler_desc.addressU = SamplerAddressMode::Wrap;
    sampler_desc.addressV = SamplerAddressMode::Wrap;
    auto sampler = resource_allocator.create(sampler_desc);
    MARK_DESTROY_NVRHI_RESOURCE(sampler);

    AnalysisConstants constants{};
    constants.view_direction = view_direction;
    constants.material_id = static_cast<uint32_t>(material_id);
    constants.uv = pxr::GfVec2f(
        params.get_input<float>("UV X"), params.get_input<float>("UV Y"));
    constants.resolution = resolution;
    constants.num_samples = num_samples;
    constants.eval_override = eval_override;
    constants.transmission = params.get_input<bool>("Transmission");

    auto bind_analysis = [&](ProgramVars& vars) {
        auto buffer = create_constant_buffer(params, constants);
        vars["analysis_params"] = buffer;
        vars["eval_output"] = eval_output;
        vars["pdf_output"] = pdf_output;
        vars["histogram"] = histogram;
        vars["analysis_eval_index"] = eval_index;
        vars["materialParamsBuffer"] = material_params;
        // Match the renderer's bindless buffer and texture spaces.
        vars["instanceDescBuffer"] =
            instance_collection->instance_pool.get_device_buffer();
        vars["meshDescBuffer"] =
            instance_collection->mesh_pool.get_device_buffer();
        vars["volumeDescBuffer"] =
            instance_collection->volume_pool.get_device_buffer();
        vars["materialBlobBuffer"] =
            instance_collection->material_pool.get_device_buffer();
        vars["materialHeaderBuffer"] =
            instance_collection->material_header_pool.get_device_buffer();
        for (int i = 0; i < 9; ++i) {
            vars["samplers"][i] = sampler;
        }
        const auto& bindless = instance_collection->bindlessData;
        vars.set_descriptor_table(
            "t_BindlessBuffers",
            bindless.bufferDescriptorTableManager->GetDescriptorTable(),
            bindless.bufferBindlessLayout);
        vars.set_descriptor_table(
            "t_BindlessTextures",
            bindless.textureDescriptorTableManager->GetDescriptorTable(),
            bindless.textureBindlessLayout);
        vars.finish_setting_vars();
        return buffer;
    };

    ProgramVars resolve_vars(resource_allocator, program);
    ProgramVars eval_vars(resource_allocator, program);
    ProgramVars sample_vars(resource_allocator, program);
    auto resolve_cb = bind_analysis(resolve_vars);
    constants.pass = 1;
    auto eval_cb = bind_analysis(eval_vars);
    constants.pass = 2;
    auto sample_cb = bind_analysis(sample_vars);
    MARK_DESTROY_NVRHI_RESOURCE(resolve_cb);
    MARK_DESTROY_NVRHI_RESOURCE(eval_cb);
    MARK_DESTROY_NVRHI_RESOURCE(sample_cb);

    RaytracingContext trace(resource_allocator, resolve_vars);
    trace.announce_raygeneration("AnalyzeBRDF");
    trace.announce_callable("eval_standard_surface", 0);
    trace.announce_callable("eval_preview_surface", 1);
    trace.announce_callable("eval_fallback", kFallbackEval);
    trace.announce_callable(selected_callable, kSelectedCallable);
    trace.finish_announcing_shader_names();

    const auto samples_per_dim = static_cast<uint32_t>(
        std::ceil(std::sqrt(static_cast<double>(num_samples))));
    trace.begin();
    trace.clear_buffer(histogram);
    trace.trace_rays({}, resolve_vars, 1);
    trace.uav_barrier(material_params);
    trace.uav_barrier(eval_index);
    trace.trace_rays({}, eval_vars, resolution, resolution);
    trace.trace_rays({}, sample_vars, samples_per_dim, samples_per_dim);
    trace.finish();

    ProgramDesc normalize_desc;
    normalize_desc.set_path("material_brdf_normalize.slang");
    normalize_desc.shaderType = ShaderType::Compute;
    auto normalize_program = resource_allocator.create(normalize_desc);
    CHECK_PROGRAM_ERROR(normalize_program);
    MARK_DESTROY_NVRHI_RESOURCE(normalize_program);

    auto normalize_cb = create_constant_buffer(
        params, std::array<uint32_t, 4>{ resolution, num_samples, 0, 0 });
    MARK_DESTROY_NVRHI_RESOURCE(normalize_cb);
    ProgramVars normalize_vars(resource_allocator, normalize_program);
    normalize_vars["normalize_params"] = normalize_cb;
    normalize_vars["histogram"] = histogram;
    normalize_vars["sample_output"] = sample_output;
    normalize_vars["importance_output"] = importance_output;
    normalize_vars["delta_output"] = delta_output;
    normalize_vars.finish_setting_vars();

    ComputeContext normalize(resource_allocator, normalize_vars);
    normalize.finish_setting_pso();
    normalize.begin();
    normalize.dispatch(
        {}, normalize_vars, resolution, 16, resolution, 16, 1, 1);
    normalize.finish();

    params.set_output("BRDF Eval", eval_output);
    params.set_output("PDF", pdf_output);
    params.set_output("Sample Distribution", sample_output);
    params.set_output("Importance Test", importance_output);
    params.set_output("Delta Events", delta_output);
    return true;
}

NODE_DECLARATION_REQUIRED(material_brdf_analyzer)
NODE_DECLARATION_UI(material_brdf_analyzer);
NODE_DEF_CLOSE_SCOPE
