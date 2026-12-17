#include "hd_RUZINO/image_filter.hpp"

#include <array>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <vector>

#include "GPUContext/compute_context.hpp"
#include "hd_RUZINO/render_node_base.h"

RUZINO_NAMESPACE_OPEN_SCOPE
namespace {

BufferHandle constant_buffer(nvrhi::IDevice* device, size_t bytes)
{
    BufferDesc desc;
    desc.isConstantBuffer = true;
    desc.byteSize = bytes;
    desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    desc.keepInitialState = true;
    auto result = device->createBuffer(desc);
    if (!result)
        throw std::runtime_error("Failed to allocate image filter constants");
    return result;
}

struct FilterState {
    ImageFilter filter;
    RenderResources& pool;
    nvrhi::IDevice* device;
    TextureHandle source, destination;
    std::array<uint32_t, 2> dimensions{};
    std::vector<std::byte> constants;
    BufferHandle size_cb, parameter_cb;
    // The context references vars. Keep both at stable addresses.
    ProgramVars vars;
    std::optional<ComputeContext> context;

    FilterState(
        const ImageFilter& spec,
        RenderResources& resources,
        size_t bytes,
        const ProgramHandle& program)
        : filter(spec),
          pool(resources),
          device(resources.device),
          constants(bytes),
          size_cb(constant_buffer(device, sizeof(dimensions))),
          parameter_cb(constant_buffer(device, bytes)),
          vars(resources, program)
    {
        // Validate once, before handing untyped IResource pointers to NVRHI.
        using Type = nvrhi::ResourceType;
        const auto& layouts = vars.get_binding_layout();
        auto require = [&](const std::string& name, Type type) {
            const auto id = vars.resolve_binding_id(name);
            if (!id.is_valid() || id.space_id >= layouts.size())
                throw std::runtime_error(
                    "Missing image filter binding " + name);
            const auto& items = layouts[id.space_id]->getDesc()->bindings;
            if (id.location_id >= items.size() ||
                items[id.location_id].type != type)
                throw std::runtime_error(
                    "Incompatible image filter binding " + name);
        };
        require(filter.input, Type::Texture_SRV);
        require(filter.output, Type::Texture_UAV);
        require(filter.size, Type::ConstantBuffer);
        require(filter.parameter, Type::ConstantBuffer);
        if (filter.size == filter.parameter)
            throw std::runtime_error("Image filter constants share a binding");
        vars[filter.size] = size_cb;
        vars[filter.parameter] = parameter_cb;
    }

    void run(
        const TextureHandle& input,
        const TextureHandle& output,
        std::span<const std::byte> value)
    {
        const bool first = !context;
        if (input != source || output != destination) {
            source = input;
            destination = output;
            vars[filter.input] = source;
            vars[filter.output] = destination;
            vars.finish_setting_vars();
            if (first)
                context.emplace(pool, vars).finish_setting_pso();
        }

        // GPU-ordered writes keep the same bindings even with frames in flight.
        context->begin();
        const auto& desc = input->getDesc();
        const std::array size{ desc.width, desc.height };
        if (dimensions != size) {
            dimensions = size;
            context->write_buffer(
                size_cb, dimensions.data(), sizeof(dimensions));
        }
        if (first ||
            std::memcmp(constants.data(), value.data(), value.size())) {
            std::memcpy(constants.data(), value.data(), value.size());
            context->write_buffer(parameter_cb, value.data(), value.size());
        }
        context->dispatch(
            {}, vars, desc.width, filter.group_x, desc.height, filter.group_y);
        context->finish();
    }
};

struct FilterStorage {
    static constexpr bool has_storage = false;
    std::unique_ptr<FilterState> state;
};
}  // namespace

bool ImageFilter::dispatch(
    ExeParams& params,
    const char* input_socket,
    const char* output_socket,
    std::span<const std::byte> value) const
{
    auto texture = params.get_input<TextureHandle>(input_socket);
    if (!group_x || !group_y || uint64_t(group_x) * group_y > 1024) {
        params.set_error("Invalid image filter thread group size");
        return false;
    }
    if (!texture) {
        params.set_error("Missing image filter texture");
        return false;
    }
    auto desc = texture->getDesc();
    if (desc.dimension != nvrhi::TextureDimension::Texture2D ||
        desc.sampleCount != 1 || !desc.isShaderResource || desc.isVirtual ||
        desc.isTiled) {
        params.set_error("Image filter requires a single-sample 2D SRV");
        return false;
    }
    desc.isUAV = true;
    auto& pool = get_resource_allocator(params);
    auto result = pool.create(desc);
    if (!result) {
        params.set_error("Failed to allocate image filter output");
        return false;
    }
    auto& state = params.get_storage<FilterStorage&>().state;
    if (!state || std::addressof(state->pool) != std::addressof(pool) ||
        state->device != pool.device || state->filter != *this ||
        state->constants.size() != value.size()) {
        ProgramDesc program_desc;
        program_desc.set_shader_type(nvrhi::ShaderType::Compute)
            .set_path(shader)
            .set_entry_name("main");
        auto program = pool.create(program_desc);
        if (!program || !program->get_error_string().empty()) {
            params.set_error(
                program ? program->get_error_string().c_str()
                        : "Failed to create image filter shader");
            return false;
        }
        state =
            std::make_unique<FilterState>(*this, pool, value.size(), program);
    }
    try {
        state->run(texture, result, value);
    }
    catch (...) {
        // A partially rebound set or an open command list cannot be retried.
        state.reset();
        throw;
    }
    params.set_output(output_socket, std::move(result));
    return true;
}
RUZINO_NAMESPACE_CLOSE_SCOPE
