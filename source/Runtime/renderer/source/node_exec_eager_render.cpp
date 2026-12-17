#include "node_exec_eager_render.hpp"
#include "RHI/interaction_trace.hpp"

#include <chrono>
#include <optional>
#include <set>

#include "hd_RUZINO/render_global_payload.hpp"
#include "nodes/core/node_exec.hpp"
#include "nodes/core/node_exec_eager.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace {

using profiler_clock = std::chrono::steady_clock;

inline double elapsed_ms(
    profiler_clock::time_point start,
    profiler_clock::time_point end)
{
    return std::chrono::duration<double, std::milli>(end - start).count();
}

// Only mutable graph allocations need retirement. Other sockets, including
// binding sets and pipelines, use normal handle lifetimes.
const void* resource_key(const entt::meta_any& value)
{
    if (!value)
        return nullptr;
    if (value.type().alias() == entt::type_hash<TextureHandle>())
        return value.cast<const TextureHandle&>().Get();
    if (value.type().alias() == entt::type_hash<BufferHandle>())
        return value.cast<const BufferHandle&>().Get();
    return nullptr;
}

void retire(RenderResources& pool, const entt::meta_any& value)
{
    if (value.type().alias() == entt::type_hash<TextureHandle>())
        pool.release(value.cast<const TextureHandle&>());
    else if (value.type().alias() == entt::type_hash<BufferHandle>())
        pool.release(value.cast<const BufferHandle&>());
}
}  // namespace

void EagerNodeTreeExecutorRender::plan_built()
{
    // A topology/target change can put a different node at any plan index.
    pass_hints.clear();
    pass_hints.resize(nodes_to_execute.size());
    frame.compile(nodes_to_execute.size(), output_states.size());
    for (size_t i = 0; i < nodes_to_execute.size(); ++i) {
        auto* node = nodes_to_execute[i];
        const bool exported =
            node->typeinfo->ALWAYS_REQUIRED || history_writer(node);
        for (auto* input : node->get_inputs()) {
            const auto slot = input_states[index_cache.at(input)].source;
            if (slot != SIZE_MAX)
                frame.read(slot, i, exported);
        }
    }
}

void EagerNodeTreeExecutorRender::execute_observed(
    NodeTree* tree,
    const StepObserver& observer)
{
    check_prepared(tree);
    finalize(tree);
    if (stats.cycle)
        return;
    try {
        execute_frame(tree, observer);
    }
    catch (...) {
        // Includes failures in observers, output publication and profiling.
        finalize(tree);
        throw;
    }
}

void EagerNodeTreeExecutorRender::execute_frame(
    NodeTree* tree,
    const StepObserver& observer)
{
    const auto start = profiler_clock::now();
    stats.executed = 0;
    // Node profiling (RZ_NODE_PROFILE=1): per-node CPU submit time plus a
    // serialized GPU-drain wait. Nodes submit GPU work asynchronously during
    // execute(), so without the drain wait all GPU time would be misattributed
    // to whichever node blocks first (or to render()'s final waitForIdle).
    // After each node, EventQuery markers on the Graphics and Copy queues
    // resolve once everything submitted so far has completed; waiting on them
    // bounds the node's GPU cost. This removes CPU/GPU pipelining overlap, so
    // profiled frame totals are an upper bound — compare against an unprofiled
    // run for the true frame time.
    NodeProfiler& profiler =
        global_payload.cast<RenderGlobalPayload&>().node_profiler;
    nvrhi::IDevice* device =
        profiler.enabled
            ? global_payload.cast<RenderGlobalPayload&>().nvrhi_device
            : nullptr;
    nvrhi::EventQueryHandle graphics_marker;
    nvrhi::EventQueryHandle copy_marker;
    if (profiler.enabled) {
        profiler.begin_frame();
        graphics_marker = device->createEventQuery();
        copy_marker = device->createEventQuery();
    }

    // Render passes stay serial. Only the plan is reusable across frames.
    refresh_storage();  // Read names after this frame's input overrides.
    for (auto& state : output_states) {
        state.value.reset();
        state.valid = false;
    }
    for (const auto& [name, value] : storage)
        frame.pin(resource_key(value), value);

    bool can_commit = true;
    for (size_t i = 0; i < nodes_to_execute.size(); ++i) {
        auto* node = nodes_to_execute[i];
        const auto cpu_start = profiler_clock::now();
        bool result = false;
        {
            ui_trace::Scope node_cpu(
                "node.cpu", 500, node->typeinfo->id_name.c_str());
            RenderResources::Pass pass(resource_allocator(), pass_hints[i]);
            try {
                result = execute_node(tree, node);
            }
            catch (const std::exception& error) {
                can_commit = false;
                node->execution_failed = error.what();
                spdlog::error(
                    "Render node '{}': {}", node->ui_name, error.what());
            }
            // Track even partially written outputs on failure. A forwarded
            // handle may still be needed on a different branch or by a present
            // node.
            for (auto* output : node->get_outputs()) {
                const auto slot = index_cache.at(output);
                const auto& value = output_states[slot].value;
                const auto key = resource_key(value);
                frame.schedule(slot, key, value);
                pass.publish(key);
            }
            if (result)
                pass.submitted();
        }
        ++stats.executed;
        if (!result) {
            RZ_UI_EVENT("node.failed", "{} reason={}", node->typeinfo->id_name,
                        node->execution_failed);
            // Optional consumers (e.g. TAA) bootstrap from a missing first
            // frame. A failed writer or required consumer still vetoes commit.
            const bool cold_read =
                history_reader(node) &&
                node->get_inputs().front()->directly_linked_sockets.empty() &&
                !storage.contains(node->get_inputs()
                                      .front()
                                      ->default_value_typed<std::string>());
            can_commit &= cold_read;
        }
        publish_outputs(node, result);
        frame.retire(
            i, [&](auto& value) { retire(resource_allocator(), value); });

        if (observer)
            observer(
                node,
                result,
                false,
                elapsed_ms(cpu_start, profiler_clock::now()));
        if (profiler.enabled) {
            double cpu_ms = elapsed_ms(cpu_start, profiler_clock::now());

            device->setEventQuery(
                graphics_marker, nvrhi::CommandQueue::Graphics);
            device->setEventQuery(copy_marker, nvrhi::CommandQueue::Copy);
            const auto wait_start = profiler_clock::now();
            device->waitEventQuery(graphics_marker);
            device->waitEventQuery(copy_marker);
            double drain_ms = elapsed_ms(wait_start, profiler_clock::now());

            std::string node_name = node->ui_name.empty()
                                        ? std::string(node->typeinfo->id_name)
                                        : std::string(node->ui_name);
            profiler.record(std::move(node_name), cpu_ms, drain_ms);
        }
    }

    const auto storage_start = profiler_clock::now();
    if (can_commit)
        try_storage();
    if (profiler.enabled) {
        profiler.record(
            "__post_storage__",
            elapsed_ms(storage_start, profiler_clock::now()),
            0.0);
        profiler.end_frame();
    }
    stats.execute_ms = elapsed_ms(start, profiler_clock::now());
    dirty_nodes.clear();
}

void EagerNodeTreeExecutorRender::try_storage()
{
    if (history_inputs.empty())
        return;

    // A frame-owned output can switch owners without copying. A device-owned
    // texture/buffer is reused by its producer, so a retained handle alone
    // would show the next frame's writes. Snapshot only those mutable inputs.
    auto& pool = resource_allocator();
    // Stage the entire next map. New snapshots stay scratch until submission
    // succeeds. Forwarded graph outputs remain owned by the frame meanwhile.
    decltype(storage) pending;
    RenderResources::Pass snapshots(pool);
    std::optional<RenderResources::CommandListLease> commands;
    auto begin_copy = [&] {
        if (!commands) {
            commands.emplace(pool);
            commands->open();
        }
    };
    Node* writer = nullptr;
    try {
        for (auto* input : history_inputs) {
            writer = input->node;
            auto* value = FindPtr(input);
            if (!value || !*value)
                throw std::runtime_error("Missing history input");
            const auto name = writer->get_inputs()
                                  .front()
                                  ->default_value_typed<std::string>();
            auto& next = pending.emplace(name, *value).first->second;
            if (next.type().alias() == entt::type_hash<TextureHandle>()) {
                auto& texture = next.cast<TextureHandle&>();
                if (!texture)
                    throw std::runtime_error("Null history texture");
                if (!pool.owns(texture)) {
                    const auto& desc = texture->getDesc();
                    if (desc.isVirtual || desc.isTiled || desc.sampleCount != 1)
                        throw std::runtime_error("Unsupported history texture");
                    begin_copy();
                    auto copy = pool.create(desc);
                    if (!copy)
                        throw std::runtime_error(
                            "Failed to allocate history texture");
                    for (uint32_t layer = 0; layer < desc.arraySize; ++layer) {
                        for (uint32_t mip = 0; mip < desc.mipLevels; ++mip) {
                            nvrhi::TextureSlice slice;
                            slice.setArraySlice(layer).setMipLevel(mip);
                            (*commands)->copyTexture(
                                copy, slice, texture, slice);
                        }
                    }
                    texture = std::move(copy);
                }
            }
            else if (next.type().alias() == entt::type_hash<BufferHandle>()) {
                auto& buffer = next.cast<BufferHandle&>();
                if (!buffer)
                    throw std::runtime_error("Null history buffer");
                if (!pool.owns(buffer)) {
                    const auto& desc = buffer->getDesc();
                    if (desc.isVirtual || desc.isVolatile ||
                        desc.cpuAccess != nvrhi::CpuAccessMode::None)
                        throw std::runtime_error("Unsupported history buffer");
                    begin_copy();
                    auto copy = pool.create(desc);
                    if (!copy)
                        throw std::runtime_error(
                            "Failed to allocate history buffer");
                    (*commands)->copyBuffer(copy, 0, buffer, 0, desc.byteSize);
                    buffer = std::move(copy);
                }
            }
        }
        writer = nullptr;
        if (commands)
            commands->submit(pool.device);
        for (const auto& [name, value] : pending)
            snapshots.publish(resource_key(value));
        snapshots.submitted();
        storage.swap(pending);
    }
    catch (const std::exception& error) {
        for (auto* input : history_inputs)
            if (!writer || input->node == writer)
                input->node->execution_failed = error.what();
        spdlog::error("Frame history update failed: {}", error.what());
    }
}

EagerNodeTreeExecutorRender::~EagerNodeTreeExecutorRender()
{
    finalize(nullptr);
    while (!storage.empty())
        remove_storage(storage.begin()->first);
}

void EagerNodeTreeExecutorRender::remove_storage(const std::string& key)
{
    auto value = storage.at(key);
    EagerNodeTreeExecutor::remove_storage(key);
    const auto handle = resource_key(value);
    if (handle &&
        std::none_of(storage.begin(), storage.end(), [&](const auto& item) {
            return resource_key(item.second) == handle;
        })) {
        retire(resource_allocator(), value);
    }
}

void EagerNodeTreeExecutorRender::finalize(NodeTree*)
{
    // On rollback storage is still the previous map. On commit the displaced
    // resources retire here, excluding any aliases retained by the new map.
    for (const auto& [name, value] : storage)
        frame.transfer_to_history(resource_key(value));
    frame.finish([&](auto& value) { retire(resource_allocator(), value); });
}

void EagerNodeTreeExecutorRender::reset_allocator()
{
    finalize(nullptr);
    while (!storage.empty())
        remove_storage(storage.begin()->first);
    resource_allocator().terminate();
}

RUZINO_NAMESPACE_CLOSE_SCOPE
