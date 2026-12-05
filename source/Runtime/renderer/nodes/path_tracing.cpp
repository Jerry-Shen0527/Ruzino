
#include <pxr/base/gf/vec2i.h>
#include <spdlog/spdlog.h>

#include <exception>
#include <memory>

#include "../source/renderTLAS.h"
#include "GPUContext/program_vars.hpp"
#include "RHI/internal/resources.hpp"
#include "Scene/MaterialParamsBuffer.slang"
#include "camera.h"
#include "hd_RUZINO/render_node_base.h"
#include "light.h"
#include "nodes/core/def/node_def.hpp"
#include "nvrhi/nvrhi.h"
#include "path_tracing_pipeline.h"
#include "shaders/utils/HitObject.h"

// A traditional path tracing node

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(path_tracing)
{
    b.add_input<nvrhi::BufferHandle>("Pixel Target");
    b.add_input<nvrhi::BufferHandle>("Rays");
    b.add_input<nvrhi::BufferHandle>("Random Seeds");
    b.add_input<bool>("Use Sampled Spectrum").default_val(false);

    b.add_output<nvrhi::TextureHandle>("Output");

    // Function content omitted
}

struct PathTracingStorage {
    constexpr static bool has_storage = false;
    GfVec2i old_size = GfVec2i(-1, -1);

    std::unique_ptr<PathTracingPipeline> pipeline;
    uint32_t material_shader_version = 0;
    uint32_t light_count = 0;
    ResourceAllocator* rc = nullptr;

    nvrhi::TextureHandle output;

    nvrhi::BufferHandle material_params_buffer;
    nvrhi::BufferHandle pathTracingConstantsBuffer;

    nvrhi::SamplerHandle sampler;

    // Dome light custom shader state
    std::string dome_light_shader_path;

    // Spectrum type state
    bool use_sampled_spectrum = false;

    ~PathTracingStorage()
    {
        if (material_params_buffer && rc) {
            rc->destroy(material_params_buffer);
            material_params_buffer = nullptr;
        }
        if (pathTracingConstantsBuffer && rc) {
            rc->destroy(pathTracingConstantsBuffer);
            pathTracingConstantsBuffer = nullptr;
        }
        if (sampler && rc) {
            rc->destroy(sampler);
            sampler = nullptr;
        }
    }
};

NODE_EXECUTION_FUNCTION(path_tracing)
{
    using namespace nvrhi;

    auto& g = global_payload;
    auto geom_dirty =
        g.is_dirty(RenderGlobalPayload::SceneDirtyBits::DirtyGeometry);
    auto mat_dirty =
        g.is_dirty(RenderGlobalPayload::SceneDirtyBits::DirtyMaterials);
    auto light_dirty =
        g.is_dirty(RenderGlobalPayload::SceneDirtyBits::DirtyLights);

    auto size = get_free_camera(params)->dataWindow.GetSize();
    auto& storage = params.get_storage<PathTracingStorage&>();
    const uint32_t material_shader_version =
        instance_collection->get_material_shader_version();
    bool material_shaders_dirty =
        material_shader_version != storage.material_shader_version;
    bool size_changed = (storage.old_size != size);
    storage.old_size = size;

    // Geometry content changed (e.g. a grid-volume rprim picked up a new sim
    // frame via the zero-copy registry, or any mesh/points edit). The path
    // tracer must restart accumulation from scratch, otherwise the accumulate
    // node keeps averaging new samples on top of the previous frame's buffer
    // and animated content drifts in brightness over time. Material/light/
    // size changes already reset elsewhere; geometry changes did not.
    if (geom_dirty) {
        g.reset_accumulation = true;
    }

#ifdef _DEBUG
    if (storage.pipeline && storage.pipeline->shader_updated()) {
        material_shaders_dirty = true;
    }
#endif

    if (geom_dirty || mat_dirty || light_dirty || size_changed)
        spdlog::info(
            "Path Tracing Node: geom_dirty={}, mat_dirty={}, light_dirty={}, "
            "size_changed={}",
            geom_dirty,
            mat_dirty,
            light_dirty,
            size_changed);

    storage.rc = &(resource_allocator);

    // Build emissive mesh GPU buffers when geometry or material changes.
    // The registry collects emissive triangle entries from Hd_RUZINO_Mesh::Sync
    // (main thread); this call flattens them into the 4 StructuredBuffers the
    // path tracer binds for NEE sampling + BSDF-hit-emissive MIS.
    static uint32_t last_emissive_version = 0;
    uint32_t emissive_version =
        instance_collection->emissive_registry.get_version();
    if ((geom_dirty || mat_dirty) &&
        emissive_version != last_emissive_version) {
        instance_collection->emissive_registry.build_gpu_buffers(
            instance_collection, &global_payload.get_materials());
        last_emissive_version = emissive_version;
    }

    const auto dome_shader = path_tracing_dome_shader(g);
    const bool sampled_spectrum = params.get_input<bool>("Use Sampled Spectrum");
    const bool rebuild_program = !storage.pipeline || material_shaders_dirty ||
                                 dome_shader != storage.dome_light_shader_path ||
                                 sampled_spectrum != storage.use_sampled_spectrum;
    if (rebuild_program) {
        try {
            auto& prepared = instance_collection->prewarmed_path_tracing;
            if (prepared && prepared->matches(g, sampled_spectrum, dome_shader)) {
                storage.pipeline = std::move(prepared);
                spdlog::info("Using prewarmed DXR pipeline");
            }
            else {
                prepared.reset();
                storage.pipeline = std::make_unique<PathTracingPipeline>(
                    g, *instance_collection, sampled_spectrum, dome_shader, false);
            }
        }
        catch (const std::exception& error) {
            params.set_error(error.what());
            return false;
        }
        storage.material_shader_version = material_shader_version;
        storage.dome_light_shader_path = dome_shader;
        storage.use_sampled_spectrum = sampled_spectrum;
    }

    auto& pipeline = *storage.pipeline;
    if (size_changed || !storage.output)
        storage.output =
            create_default_render_target(params, nvrhi::Format::RGBA32_FLOAT);

    struct PathTracingConstants {
        uint32_t lightCount;
        uint32_t domeLightCallableIndex;
        uint32_t materialFetchCallableBaseIndex;
        uint32_t materialOpacityCallableOffset;
        uint32_t emissiveTriangleCount;
        uint32_t emissiveMeshCount;
    };

    auto bind_path_tracing_constants = [&](ProgramVars& program_vars) {
        const PathTracingConstants constants{
            storage.light_count,
            pipeline.has_dome_shader() ? pipeline.dome_slot() : 0u,
            pipeline.fetch_base(),
            pipeline.material_count(),
            instance_collection->emissive_registry.get_triangle_count(),
            instance_collection->emissive_registry.get_mesh_count(),
        };
        if (storage.pathTracingConstantsBuffer)
            resource_allocator.destroy(storage.pathTracingConstantsBuffer);
        storage.pathTracingConstantsBuffer =
            create_constant_buffer(params, constants);
        program_vars["ptConstants"] = storage.pathTracingConstantsBuffer;
    };

    const bool is_any_dirty = rebuild_program || light_dirty || size_changed;

    if (is_any_dirty) {
        g.reset_accumulation = true;
        auto& program_vars = pipeline.variables();

        SamplerDesc sampler_desc;
        sampler_desc.addressU = nvrhi::SamplerAddressMode::Wrap;
        sampler_desc.addressV = nvrhi::SamplerAddressMode::Wrap;

        if (storage.sampler)
            resource_allocator.destroy(storage.sampler);
        storage.sampler = resource_allocator.create(sampler_desc);

        auto random_seeds =
            params.get_input<nvrhi::BufferHandle>("Random Seeds");

        program_vars["SceneBVH"] =
            params.get_global_payload<RenderGlobalPayload&>()
                .InstanceCollection->get_tlas();
        program_vars["inPixelTarget"] =
            params.get_input<nvrhi::BufferHandle>("Pixel Target");
        program_vars["output"] = storage.output;
        program_vars["random_seeds"] = random_seeds;
        for (int i = 0; i < 9; ++i) {
            program_vars["samplers"][i] = storage.sampler;
        }

        auto rays = params.get_input<nvrhi::BufferHandle>("Rays");
        program_vars["rays"] = rays;

        nvrhi::BufferDesc material_params_desc;
        // Each pixel should be able to store 288 bytes

        material_params_desc.byteSize =
            rays->getDesc().byteSize / sizeof(RayInfo) * sizeof(MaterialParams);
        material_params_desc.structStride = sizeof(MaterialParams);
        material_params_desc.canHaveUAVs = true;
        material_params_desc.initialState =
            nvrhi::ResourceStates::ShaderResource;
        material_params_desc.debugName = "materialParamsBuffer";
        material_params_desc.keepInitialState = true;
        if (storage.material_params_buffer)
            resource_allocator.destroy(storage.material_params_buffer);
        storage.material_params_buffer =
            resource_allocator.create(material_params_desc);

        //    program_vars["cb"] = create_constant_buffer(params, 1);

        program_vars["instanceDescBuffer"] =
            instance_collection->instance_pool.get_device_buffer();
        program_vars["meshDescBuffer"] =
            instance_collection->mesh_pool.get_device_buffer();
        // volumeDescBuffer is declared unconditionally in
        // shaders/Scene/BindlessVertexBuffer.slang alongside instanceDescBuffer
        // and meshDescBuffer, so reflection always expects it — even in scenes
        // with no volumes (the pool just stays empty). Leaving it unbound makes
        // nvrhi report "Bindings declared in the layout are not present in the
        // binding set: t6" and crashes the GPU (Device Removed) on the first
        // ray traversal that touches the volume fetch path.
        program_vars["volumeDescBuffer"] =
            instance_collection->volume_pool.get_device_buffer();

        program_vars["materialBlobBuffer"] =
            instance_collection->material_pool.get_device_buffer();
        program_vars["materialHeaderBuffer"] =
            instance_collection->material_header_pool.get_device_buffer();
        program_vars["materialParamsBuffer"] = storage.material_params_buffer;

        // Bind light buffer - only include lights with valid paths
        auto& all_lights = global_payload.get_lights();
        std::vector<Hd_RUZINO_Light*> valid_lights;

        for (auto* light : all_lights) {
            // Only include lights with non-empty paths (not fallback lights)
            if (light && !light->GetId().IsEmpty()) {
                valid_lights.push_back(light);
            }
        }

        // SceneArray light table: flush pending CPU edits to the GPU
        // mirrors, then bind. The shader iterates lightIndices[i]
        // (hole-free dense list) and indexes lightBuffer by stable slot.
        // flush() returns the count consistent with the uploaded mirrors,
        // so a concurrent sync-worker add/remove can't desync them.
        storage.light_count = instance_collection->scene_lights.flush();

        program_vars["lightBuffer"] =
            instance_collection->scene_lights.get_slots_buffer();
        program_vars["lightIndices"] =
            instance_collection->scene_lights.get_indices_buffer();
        // hosekStateBuffer: per-Hosek-dome cooked sky state. Declared
        // unconditionally in pt_sample_lights.slang (like lightBuffer), so it
        // must always be bound; the pool always has a dummy zero row at index
        // 0.
        program_vars["hosekStateBuffer"] =
            instance_collection->hosek_state_pool.get_device_buffer();

        // Bind emissive mesh light buffers (valid even when empty — the pool's
        // device buffer always exists; the shader checks emissiveTriangleCount
        // == 0 before accessing them).
        program_vars["emissiveTriangleData"] =
            instance_collection->emissive_registry.emissiveTrianglePool
                .get_device_buffer();
        program_vars["emissiveFluxData"] =
            instance_collection->emissive_registry.emissiveFluxPool
                .get_device_buffer();
        program_vars["emissiveMeshData"] =
            instance_collection->emissive_registry.emissiveMeshPool
                .get_device_buffer();
        program_vars["emissivePerMeshInstanceOffset"] =
            instance_collection->emissive_registry.emissivePerInstanceOffsetPool
                .get_device_buffer();

        // Bind LightBVH buffers (for NEE importance sampling of emissive
        // triangles). Built CPU-side by LightBVHBuilder after the compute pass.
        program_vars["bvhNodes"] = instance_collection->emissive_registry
                                       .bvhNodePool.get_device_buffer();
        program_vars["bvhTriangleIndices"] =
            instance_collection->emissive_registry.bvhTriangleIndexPool
                .get_device_buffer();
        program_vars["bvhTriangleBitmasks"] =
            instance_collection->emissive_registry.bvhTriangleBitmaskPool
                .get_device_buffer();

        bind_path_tracing_constants(program_vars);

        program_vars.finish_setting_vars();
        try {
            pipeline.finish_preparing();
        }
        catch (const std::exception& error) {
            storage.pipeline.reset();
            params.set_error(error.what());
            return false;
        }
    }
    else if (geom_dirty || mat_dirty) {
        // Refresh resources while retaining the existing pipeline and SBT.
        ProgramVars& program_vars = pipeline.variables();

        program_vars["SceneBVH"] =
            params.get_global_payload<RenderGlobalPayload&>()
                .InstanceCollection->get_tlas();
        program_vars["instanceDescBuffer"] =
            instance_collection->instance_pool.get_device_buffer();
        program_vars["meshDescBuffer"] =
            instance_collection->mesh_pool.get_device_buffer();
        program_vars["volumeDescBuffer"] =
            instance_collection->volume_pool.get_device_buffer();
        program_vars["materialBlobBuffer"] =
            instance_collection->material_pool.get_device_buffer();
        program_vars["materialHeaderBuffer"] =
            instance_collection->material_header_pool.get_device_buffer();

        // Re-bind emissive mesh buffers (their contents change with geometry).
        program_vars["emissiveTriangleData"] =
            instance_collection->emissive_registry.emissiveTrianglePool
                .get_device_buffer();
        program_vars["emissiveFluxData"] =
            instance_collection->emissive_registry.emissiveFluxPool
                .get_device_buffer();
        program_vars["emissiveMeshData"] =
            instance_collection->emissive_registry.emissiveMeshPool
                .get_device_buffer();
        program_vars["emissivePerMeshInstanceOffset"] =
            instance_collection->emissive_registry.emissivePerInstanceOffsetPool
                .get_device_buffer();

        // Re-bind LightBVH buffers (rebuilt on geom/mat dirty, same as the
        // emissive buffers above — missing these caused the shader to read
        // stale BVH nodes after a geometry-only change).
        program_vars["bvhNodes"] = instance_collection->emissive_registry
                                       .bvhNodePool.get_device_buffer();
        program_vars["bvhTriangleIndices"] =
            instance_collection->emissive_registry.bvhTriangleIndexPool
                .get_device_buffer();
        program_vars["bvhTriangleBitmasks"] =
            instance_collection->emissive_registry.bvhTriangleBitmaskPool
                .get_device_buffer();

        bind_path_tracing_constants(program_vars);
        program_vars.finish_setting_vars();

        // Reset accumulation
        g.reset_accumulation = true;
    }

    auto rays = params.get_input<nvrhi::BufferHandle>("Rays");
    auto buffer_size = rays->getDesc().byteSize / sizeof(RayInfo);

    if (buffer_size > 0) {
        pipeline.context().begin();
        pipeline.context().trace_rays(
            {}, pipeline.variables(), buffer_size, 1, 1);
        pipeline.context().finish();
    }

    params.set_output("Output", storage.output);

    return true;
}

NODE_DECLARATION_UI(path_tracing);
NODE_DEF_CLOSE_SCOPE
