// Raster weather pass. The volume and sky belong to the scene. Temporal
// resources belong to this node instance and never cross viewports.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "GPUContext/program_vars.hpp"
#include "hd_RUZINO/render_node_base.h"
#include "nodes/core/def/node_def.hpp"
#include "renderTLAS.h"
#include "utils/cam_to_view_contants.h"
#include "utils/math.h"

NODE_DEF_OPEN_SCOPE

struct WeatherHistory {
    static constexpr bool has_storage = false;
    nvrhi::TextureHandle scattering[2], depths[2];
    pxr::GfMatrix4f world_to_clip{ 1.0f };
    pxr::GfVec3f eye{ 0.0f };
    pxr::GfVec2i size{ 0 };
    VolumeDesc previous{};
    std::string path;
    uint32_t lights = 0;
    uint32_t frame = 0;
    int steps = 0;
    int write = 0;
};

// Match WeatherConstants in weather_composite.cs.slang.
struct WeatherConstants {
    pxr::GfMatrix4f previousWorldToClip;
    pxr::GfVec3f previousEye;
    float deltaTime;
    uint32_t lightCount, layerSlot, frame, steps;
    float history, airDensity;
    uint32_t hasScene, skipEmpty;
    pxr::GfVec4f precipitation;
};
static_assert(sizeof(WeatherConstants) == 128);

NODE_DECLARATION_FUNCTION(weather_composite)
{
    b.add_input<nvrhi::TextureHandle>("Color").optional(true);
    b.add_input<nvrhi::TextureHandle>("Position").optional(true);
    b.add_input<std::string>("Layer").default_val("");
    b.add_input<int>("Steps").min(8).max(192).default_val(64);
    b.add_input<float>("History").min(0.f).max(0.97f).default_val(0.88f);
    b.add_input<float>("Air Density").min(0.f).max(0.01f).default_val(0.00006f);
    b.add_input<bool>("Empty Space Skipping").default_val(true);
    b.add_output<nvrhi::TextureHandle>("Color");
    b.add_output<nvrhi::TextureHandle>("Diagnostics");
}

NODE_EXECUTION_FUNCTION(weather_composite)
{
    auto& state = params.get_storage<WeatherHistory&>();
    auto& scene = *instance_collection;
    const auto size = get_size(params);
    const auto view = camera_to_view_constants(get_free_camera(params));
    auto optional_texture = [&](const char* name) -> nvrhi::TextureHandle {
        if (!params.has_input(name))
            return nullptr;
        return params.get_input<nvrhi::TextureHandle>(name);
    };
    auto color = optional_texture("Color");
    auto position = optional_texture("Position");
    auto matches = [&](const nvrhi::TextureHandle& tex) {
        return tex && tex->getDesc().width == unsigned(size[0]) &&
               tex->getDesc().height == unsigned(size[1]);
    };
    if ((color || position) && !(matches(color) && matches(position))) {
        params.set_error("Connect both Color and Position at view resolution");
        return false;
    }

    auto path = params.get_input<std::string>("Layer");
    uint32_t slot = ~0u;
    VolumeDesc layer{};
    pxr::GfVec4f precipitation{ 0.0f };
    {
        std::lock_guard lock(scene.cloud_mutex);
        const auto& layers = scene.cloud_layers;
        auto it = path.empty() ? layers.begin() : layers.find(path);
        if (it != layers.end()) {
            path = it->first;
            slot = it->second.slot;
            layer = it->second.desc;
            precipitation = it->second.precipitation;
        }
    }

    const int steps = std::clamp(params.get_input<int>("Steps"), 8, 192);
    const float dt = layer.weatherTime - state.previous.weatherTime;
    auto previous = state.previous;
    previous.weatherTime = layer.weatherTime;
    // Only movement of the clock is reprojectable. A scrub, change of
    // medium, lighting edit, explicit reset or resize starts a new sequence.
    bool reset = state.size != size || global_payload.reset_accumulation ||
                 slot == ~0u || path != state.path || steps != state.steps ||
                 scene.get_light_version() != state.lights || dt < 0.f ||
                 dt > 2.f || std::memcmp(&previous, &layer, sizeof(layer)) != 0;

    nvrhi::TextureDesc desc;
    desc.setWidth(size[0])
        .setHeight(size[1])
        .setIsUAV(true)
        .setFormat(nvrhi::Format::RGBA32_FLOAT)
        .setInitialState(nvrhi::ResourceStates::UnorderedAccess)
        .setKeepInitialState(true);
    auto result = resource_allocator.create(desc);
    auto diagnostics = resource_allocator.create(desc);
    if (state.size != size) {
        for (auto& tex : state.scattering)
            tex = resource_allocator.device->createTexture(
                desc.setFormat(nvrhi::Format::RGBA16_FLOAT));
        for (auto& tex : state.depths)
            tex = resource_allocator.device->createTexture(
                desc.setFormat(nvrhi::Format::R32_FLOAT));
        state.size = size;
    }

    std::string errors;
    ShaderReflectionInfo reflection;
    auto cs = shader_factory.compile_shader(
        "main",
        nvrhi::ShaderType::Compute,
        "weather_composite.cs.slang",
        reflection,
        errors);
    if (!cs || !errors.empty()) {
        spdlog::error("Weather shader failed: {}", errors);
        params.set_error(errors.c_str());
        return false;
    }
    auto layouts = reflection.get_binding_layout_descs();
    if (layouts.size() != 1) {
        params.set_error("Expected a single weather descriptor set");
        return false;
    }
    auto layout = resource_allocator.create(layouts[0]);
    nvrhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.CS = cs;
    pipeline_desc.bindingLayouts = { layout };
    auto pipeline = resource_allocator.create(pipeline_desc);

    if (reset)
        state.frame = 0;
    WeatherConstants data{
        state.world_to_clip,
        state.eye,
        dt,
        scene.scene_lights.flush(),
        slot,
        state.frame,
        uint32_t(steps),
        std::clamp(params.get_input<float>("History"), 0.f, 0.97f),
        std::max(params.get_input<float>("Air Density"), 0.f),
        color ? 1u : 0u,
        params.get_input<bool>("Empty Space Skipping") ? 1u : 0u,
        precipitation
    };
    auto constants = create_constant_buffer(params, data);
    auto camera = create_constant_buffer(params, view);

    if (!scene.hosek_state_pool.get_device_buffer()) {
        ruzino::HosekSkyState zero{};
        scene.hosek_dummy_row = scene.hosek_state_pool.allocate(1);
        scene.hosek_dummy_row->write_data(&zero);
    }
    auto volumes = scene.volume_pool.get_device_buffer();
    auto fallback =
        volumes ? nvrhi::BufferHandle{} : create_buffer<VolumeDesc>(params, 1);
    if (!volumes)
        volumes = fallback.Get();

    using Item = nvrhi::BindingSetItem;
    const int dst = state.write;
    const int src = 1 - dst;
    auto& last = state.scattering[src];
    nvrhi::BindingSetDesc bindings;
    bindings.bindings = {
        Item::ConstantBuffer(0, camera),
        Item::ConstantBuffer(1, constants),
        Item::StructuredBuffer_SRV(0, volumes),
        Item::StructuredBuffer_SRV(1, scene.scene_lights.get_slots_buffer()),
        Item::StructuredBuffer_SRV(2, scene.scene_lights.get_indices_buffer()),
        Item::StructuredBuffer_SRV(
            3, scene.hosek_state_pool.get_device_buffer()),
        Item::Texture_SRV(4, last),
        Item::Texture_SRV(5, state.depths[src]),
        Item::Texture_SRV(6, color ? color : last),
        Item::Texture_SRV(7, position ? position : last),
        Item::Texture_UAV(0, state.scattering[dst]),
        Item::Texture_UAV(1, state.depths[dst]),
        Item::Texture_UAV(2, result),
        Item::Texture_UAV(3, diagnostics)
    };
    auto set = resource_allocator.create(bindings, layout);
    auto cmd = resource_allocator.create(CommandListDesc{});
    cmd->open();
    nvrhi::ComputeState compute;
    compute.pipeline = pipeline;
    compute.bindings = { set };
    cmd->setComputeState(compute);
    cmd->dispatch(div_ceil(size[0], 8), div_ceil(size[1], 8));
    cmd->close();
    resource_allocator.device->executeCommandList(cmd);

    state.world_to_clip = view.matWorldToClip;
    state.eye = view.matViewToWorld.ExtractTranslation();
    state.previous = layer;
    state.path = path;
    state.lights = scene.get_light_version();
    state.steps = steps;
    state.frame++;
    state.write = src;
    params.set_output("Color", result);
    params.set_output("Diagnostics", diagnostics);
    return true;
}

NODE_DECLARATION_UI(weather_composite);
NODE_DEF_CLOSE_SCOPE
