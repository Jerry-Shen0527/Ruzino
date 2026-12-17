#include "RHI/ResourceManager/render_resources.hpp"

#include <algorithm>
#include <cstring>
#include <list>
#include <mutex>
#include <thread>

#include "RHI/internal/nvrhi_equality.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE
namespace {

// Descriptors own their referenced shader and layout handles. Each cache is
// small and recent-first, so repeated requests avoid copying or hashing a key.
template<class Key, class Handle>
struct ImmutableCache {
    std::list<std::pair<Key, Handle>> entries;

    template<class Create, class Match>
    Handle get(size_t capacity, const Key& key, Create create, Match matches)
    {
        if (!capacity)
            return create();
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == key && matches(it->second)) {
                entries.splice(entries.begin(), entries, it);
                return it->second;
            }
        }
        auto result = create();
        if (result && matches(result)) {
            entries.emplace_front(key, result);
            if (entries.size() > capacity)
                entries.pop_back();
        }
        return result;
    }

    template<class Create>
    Handle get(size_t capacity, const Key& key, Create create)
    {
        return get(capacity, key, create, [](const auto&) { return true; });
    }
};

struct GraphicsKey {
    GraphicsPipelineDesc pipeline;
    nvrhi::FramebufferInfo framebuffer;
    bool operator==(const GraphicsKey&) const = default;
};

// A pooled allocation is either checked out or idle. Splice keeps the hot
// acquire/retire path allocation-free. Limits only apply to idle resources.
template<class Desc, class Handle>
struct TransientPool {
    struct Entry {
        Desc desc;
        Handle handle;
        uint64_t bytes;
        uint64_t id;
        uint64_t last_used;
        bool scratch;
    };
    using List = std::list<Entry>;
    List active, idle;
    PoolStats counters;
    size_t capacity;
    uint64_t budget;
    BindingSetCache* bindings;
    uint64_t next_id = 1;
    std::vector<uint64_t>* hints = nullptr;
    size_t request = 0;

    TransientPool(size_t capacity, uint64_t budget, BindingSetCache* bindings)
        : capacity(capacity),
          budget(budget),
          bindings(bindings)
    {
    }

    template<class Create, class Size>
    Handle acquire(const Desc& desc, bool scratch, Create create, Size size)
    {
        // Only the pass thread can advance its allocation sequence. IDs survive
        // moves between lists and are never recycled on eviction or reset.
        uint64_t* hint = nullptr;
        if (scratch && hints) {
            if (request == hints->size())
                hints->push_back(0);
            hint = std::addressof((*hints)[request++]);
        }
        const auto preferred = hint ? *hint : 0;
        auto match = idle.end();
        for (auto it = idle.begin(); it != idle.end(); ++it) {
            // Keep the normal MRU fallback. Never wait for a busy preferred
            // handle or allocate an extra resource just to preserve identity.
            if (match != idle.end() && it->id != preferred)
                continue;
            if (it->desc == desc) {
                match = it;
                if (!preferred || it->id == preferred)
                    break;
            }
        }
        if (match != idle.end()) {
            ++counters.hits;
            counters.idle_bytes -= match->bytes;
            match->scratch = scratch;
            if (hint)
                *hint = match->id;
            active.splice(active.begin(), idle, match);
            return match->handle;
        }
        ++counters.misses;
        auto handle = create();
        if (handle) {
            active.push_front(
                { desc, handle, size(handle), next_id++, 0, scratch });
            if (hint)
                *hint = active.front().id;
        }
        return handle;
    }

    auto find(const void* ptr)
    {
        return std::find_if(
            active.begin(), active.end(), [ptr](const Entry& e) {
                return e.handle.Get() == ptr;
            });
    }

    void evict()
    {
        auto& e = idle.back();
        if (bindings)
            bindings->invalidate(e.handle.Get());
        counters.idle_bytes -= e.bytes;
        ++counters.evictions;
        idle.pop_back();
    }

    void retire(typename List::iterator it, uint64_t frame, bool reusable)
    {
        if (!reusable || !capacity || !budget || it->bytes > budget) {
            if (bindings)
                bindings->invalidate(it->handle.Get());
            active.erase(it);
            ++counters.evictions;
            return;
        }
        while (idle.size() >= capacity ||
               counters.idle_bytes > budget - it->bytes)
            evict();
        counters.idle_bytes += it->bytes;
        it->last_used = frame;
        idle.splice(idle.begin(), active, it);
    }

    void release(const Handle& handle, uint64_t frame, bool reusable = true)
    {
        auto it = find(handle.Get());
        if (it != active.end())
            retire(it, frame, reusable);
    }

    void finish_pass(uint64_t frame, bool reusable)
    {
        if (hints) {
            hints->resize(reusable ? request : 0);
            hints = nullptr;
            request = 0;
        }
        for (auto it = active.begin(); it != active.end();) {
            auto current = it++;
            if (current->scratch)
                retire(current, frame, reusable);
        }
    }

    void gc(uint64_t frame, uint64_t age)
    {
        while (!idle.empty() && frame - idle.back().last_used >= age)
            evict();
    }

    void clear()
    {
        active.clear();
        idle.clear();
        counters = {};
    }

    PoolStats stats() const
    {
        auto result = counters;
        result.active = active.size();
        result.idle = idle.size();
        return result;
    }
};
}  // namespace

struct RenderResources::Impl {
    std::mutex mutex;
    uint64_t frame = 0;
    std::thread::id pass_thread;
    BindingSetCache bindings;
    TransientPool<TextureDesc, TextureHandle> textures;
    TransientPool<BufferDesc, BufferHandle> buffers;
    TransientPool<CommandListDesc, CommandListHandle> commands;
    ImmutableCache<ProgramDesc, ProgramHandle> programs;
    ImmutableCache<ShaderDesc, ShaderHandle> shaders;
    ImmutableCache<BindingLayoutDesc, BindingLayoutHandle> layouts;
    ImmutableCache<SamplerDesc, SamplerHandle> samplers;
    ImmutableCache<ComputePipelineDesc, ComputePipelineHandle> compute;
    ImmutableCache<GraphicsKey, GraphicsPipelineHandle> graphics;
    ImmutableCache<PipelineDesc, PipelineHandle> raytracing;

    explicit Impl(const RenderResourceLimits& limits)
        : bindings(limits.binding_sets),
          textures(limits.idle_per_type, limits.idle_texture_bytes, &bindings),
          buffers(limits.idle_per_type, limits.idle_buffer_bytes, &bindings),
          commands(limits.idle_command_lists, UINT64_MAX, nullptr)
    {
    }

    bool in_pass() const
    {
        return pass_thread == std::this_thread::get_id();
    }

    CommandListHandle
    command(nvrhi::IDevice* device, const CommandListDesc& desc, bool scratch)
    {
        // An external lifetime tracker may die before an idle list is reused.
        if (desc.lifetimeTracker)
            return device->createCommandList(desc);
        return commands.acquire(
            desc,
            scratch,
            [&] { return device->createCommandList(desc); },
            [](const auto&) { return 0ull; });
    }
};

RenderResources::RenderResources(RenderResourceLimits limits)
    : limits(limits),
      impl(std::make_shared<Impl>(limits))
{
}

RenderResources::~RenderResources() = default;

void RenderResources::set_device(nvrhi::IDevice* value)
{
    if (value != device && device)
        terminate();
    device = value;
}

void RenderResources::terminate() noexcept
{
    std::lock_guard lock(impl->mutex);
    impl->bindings.clear();
    impl->raytracing.entries.clear();
    impl->graphics.entries.clear();
    impl->compute.entries.clear();
    impl->layouts.entries.clear();
    impl->samplers.entries.clear();
    impl->shaders.entries.clear();
    impl->programs.entries.clear();
    impl->textures.clear();
    impl->buffers.clear();
    impl->commands.clear();
    impl->frame = 0;
}

RenderResources::Impl& RenderResources::state()
{
    if (!device)
        throw std::logic_error("RenderResources requires a device");
    return *impl;
}

RenderResourceStats RenderResources::stats() const
{
    std::lock_guard lock(impl->mutex);
    return { impl->bindings.stats(),
             impl->textures.stats(),
             impl->buffers.stats(),
             impl->commands.stats() };
}

void RenderResources::gc()
{
    std::lock_guard lock(impl->mutex);
    ++impl->frame;
    impl->bindings.gc(limits.idle_frames);
    impl->textures.gc(impl->frame, limits.idle_frames);
    impl->buffers.gc(impl->frame, limits.idle_frames);
    impl->commands.gc(impl->frame, limits.idle_frames);
}

RenderResources::Pass::Pass(RenderResources& owner) : Pass(owner, nullptr)
{
}

RenderResources::Pass::Pass(RenderResources& owner, ReuseHints& hints)
    : Pass(owner, std::addressof(hints))
{
}

RenderResources::Pass::Pass(RenderResources& owner, ReuseHints* hints)
    : owner(owner)
{
    auto& s = owner.state();
    std::lock_guard lock(s.mutex);
    if (s.pass_thread != std::thread::id{})
        throw std::logic_error(
            "Overlapping render passes on one resource pool");
    s.pass_thread = std::this_thread::get_id();
    if (hints) {
        s.textures.hints = std::addressof(hints->textures);
        s.buffers.hints = std::addressof(hints->buffers);
    }
}

void RenderResources::Pass::publish(const void* resource)
{
    if (!resource)
        return;
    auto& s = *owner.impl;
    std::lock_guard lock(s.mutex);
    if (auto it = s.textures.find(resource); it != s.textures.active.end())
        it->scratch = false;
    else if (
        auto buffer = s.buffers.find(resource);
        buffer != s.buffers.active.end())
        buffer->scratch = false;
}

RenderResources::Pass::~Pass()
{
    auto& s = *owner.impl;
    std::lock_guard lock(s.mutex);
    s.pass_thread = {};
    // A failing callback may have left a list open or work unsubmitted.
    s.commands.finish_pass(s.frame, success);
    s.textures.finish_pass(s.frame, success);
    s.buffers.finish_pass(s.frame, success);
}

TextureHandle RenderResources::create(const TextureDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.textures.acquire(
        desc,
        s.in_pass(),
        [&] { return device->createTexture(desc); },
        [&](const auto& h) {
            return device->getTextureMemoryRequirements(h).size;
        });
}

BufferHandle RenderResources::create(const BufferDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.buffers.acquire(
        desc,
        s.in_pass(),
        [&] { return device->createBuffer(desc); },
        [&](const auto& h) {
            if (desc.isVolatile)
                return desc.byteSize;
            return std::max(
                desc.byteSize, device->getBufferMemoryRequirements(h).size);
        });
}

CommandListHandle RenderResources::create(const CommandListDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.command(device, desc, s.in_pass());
}

RenderResources::CommandListLease::CommandListLease(RenderResources& owner)
    : pool(owner.impl)
{
    auto& s = owner.state();
    std::lock_guard lock(s.mutex);
    handle = s.command(owner.device, {}, false);
    if (!handle)
        throw std::runtime_error("Failed to acquire command list");
}

RenderResources::CommandListLease::~CommandListLease()
{
    if (auto s = pool.lock()) {
        std::lock_guard lock(s->mutex);
        s->commands.release(handle, s->frame, !recording);
    }
}

void RenderResources::CommandListLease::open()
{
    recording = true;
    handle->open();
}

void RenderResources::CommandListLease::submit(nvrhi::IDevice* device)
{
    handle->close();
    // The validation backend returns zero for a rejected submission. Leave
    // recording set in that case so the lease discards the command list.
    if (!device->executeCommandList(handle))
        throw std::runtime_error("Command list submission failed");
    recording = false;
}

void RenderResources::release(const TextureHandle& h)
{
    if (!h)
        return;
    std::lock_guard lock(impl->mutex);
    impl->textures.release(h, impl->frame);
}

bool RenderResources::owns(const TextureHandle& h) const
{
    if (!h)
        return false;
    std::lock_guard lock(impl->mutex);
    auto& pool = impl->textures;
    return pool.find(h.Get()) != pool.active.end();
}

void RenderResources::release(const BufferHandle& h)
{
    if (!h)
        return;
    std::lock_guard lock(impl->mutex);
    impl->buffers.release(h, impl->frame);
}

bool RenderResources::owns(const BufferHandle& h) const
{
    if (!h)
        return false;
    std::lock_guard lock(impl->mutex);
    auto& pool = impl->buffers;
    return pool.find(h.Get()) != pool.active.end();
}

void RenderResources::release(const CommandListHandle& h, bool reusable)
{
    if (!h)
        return;
    std::lock_guard lock(impl->mutex);
    impl->commands.release(h, impl->frame, reusable);
}

BindingSetHandle RenderResources::create(
    const BindingSetDesc& desc,
    nvrhi::IBindingLayout* layout)
{
    return state().bindings.get(device, desc, layout);
}

ProgramHandle RenderResources::create(const ProgramDesc& desc)
{
    auto& s = state();
    if (!shader_factory)
        throw std::logic_error("Program creation requires a shader factory");
    std::lock_guard lock(s.mutex);
    return s.programs.get(
        limits.immutable_per_type,
        desc,
        [&] { return shader_factory->createProgram(desc); },
        [](const auto& program) {
            return program->get_error_string().empty();
        });
}

ShaderHandle
RenderResources::create(const ShaderDesc& desc, const void* code, size_t size)
{
    auto& s = state();
    auto create = [&] { return device->createShader(desc, code, size); };
    if (desc.pCustomSemantics || desc.pCoordinateSwizzling || !code || !size)
        return create();
    std::lock_guard lock(s.mutex);
    // A debug name (often a recycled address) cannot identify shader bytecode.
    return s.shaders.get(
        limits.immutable_per_type,
        desc,
        create,
        [code, size](const ShaderHandle& shader) {
            const void* bytes = nullptr;
            size_t length = 0;
            shader->getBytecode(&bytes, &length);
            return bytes && size == length &&
                   std::memcmp(bytes, code, size) == 0;
        });
}

BindingLayoutHandle RenderResources::create(const BindingLayoutDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.layouts.get(limits.immutable_per_type, desc, [&] {
        return device->createBindingLayout(desc);
    });
}

SamplerHandle RenderResources::create(const SamplerDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.samplers.get(limits.immutable_per_type, desc, [&] {
        return device->createSampler(desc);
    });
}

ComputePipelineHandle RenderResources::create(const ComputePipelineDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.compute.get(limits.immutable_per_type, desc, [&] {
        return device->createComputePipeline(desc);
    });
}

PipelineHandle RenderResources::create(const PipelineDesc& desc)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.raytracing.get(limits.immutable_per_type, desc, [&] {
        return device->createRayTracingPipeline(desc);
    });
}

GraphicsPipelineHandle RenderResources::create(
    const GraphicsPipelineDesc& desc,
    nvrhi::IFramebuffer* fb)
{
    auto& s = state();
    if (!fb)
        throw std::invalid_argument("Graphics pipeline requires a framebuffer");
    const auto& info = fb->getFramebufferInfo();
    std::lock_guard lock(s.mutex);
    return s.graphics.get(limits.immutable_per_type, { desc, info }, [&] {
        return device->createGraphicsPipeline(desc, info);
    });
}

FramebufferHandle RenderResources::create(const FramebufferDesc& desc)
{
    return device->createFramebuffer(desc);
}

AccelStructHandle RenderResources::create(const AccelStructDesc& desc)
{
    return device->createAccelStruct(desc);
}

StagingTextureHandle RenderResources::create(
    const StagingTextureDesc& desc,
    nvrhi::CpuAccessMode access)
{
    return device->createStagingTexture(desc, access);
}

RUZINO_NAMESPACE_CLOSE_SCOPE
