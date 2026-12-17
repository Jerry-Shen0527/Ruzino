#pragma once

#include <memory>
#include <vector>

#include "RHI/ResourceManager/binding_set_cache.hpp"
#include "RHI/ShaderFactory/shader.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

struct RenderResourceLimits {
    size_t binding_sets = 256;
    size_t immutable_per_type = 128;
    uint64_t idle_texture_bytes = 512ull << 20;
    uint64_t idle_buffer_bytes = 128ull << 20;
    size_t idle_per_type = 128;
    size_t idle_command_lists = 16;
    uint64_t idle_frames = 120;
};

struct PoolStats {
    size_t active = 0;
    size_t idle = 0;
    uint64_t idle_bytes = 0;
    size_t hits = 0;
    size_t misses = 0;
    size_t evictions = 0;
};

struct RenderResourceStats {
    BindingCacheStats bindings;
    PoolStats textures, buffers, commands;
};

// Per-device caches and transient pools. Persistent textures and buffers are
// plain handles created on the device. Device changes require a quiescent
// graph.
class RHI_API RenderResources {
    struct Impl;

   public:
    explicit RenderResources(RenderResourceLimits limits = {});
    ~RenderResources();
    RenderResources(const RenderResources&) = delete;
    RenderResources& operator=(const RenderResources&) = delete;

    void set_device(nvrhi::IDevice* value);
    void terminate() noexcept;
    void gc();
    RenderResourceStats stats() const;

    // A serial render pass owns its scratch allocations until scope exit.
    // Published outputs escape to the graph's last-use / history tracker.
    class RHI_API Pass {
       public:
        // One per scheduled pass. Allocation IDs are hints, never references
        // or reservations. A physical allocation can appear in several passes.
        class ReuseHints {
            friend class Pass;
            std::vector<uint64_t> textures, buffers;
        };

        explicit Pass(RenderResources& owner);
        Pass(RenderResources& owner, ReuseHints& hints);
        ~Pass();
        Pass(const Pass&) = delete;
        Pass& operator=(const Pass&) = delete;
        void publish(const void* resource);
        void submitted() noexcept
        {
            success = true;
        }

       private:
        Pass(RenderResources& owner, ReuseHints* hints);
        RenderResources& owner;
        bool success = false;
    };

    TextureHandle create(const TextureDesc&);
    BufferHandle create(const BufferDesc&);
    CommandListHandle create(const CommandListDesc&);
    // A context may span several passes and can be destroyed after the graph.
    // Only a closed, successfully submitted list can return to the idle pool.
    class RHI_API CommandListLease {
       public:
        explicit CommandListLease(RenderResources& owner);
        ~CommandListLease();
        CommandListLease(const CommandListLease&) = delete;
        CommandListLease& operator=(const CommandListLease&) = delete;
        void open();
        void submit(nvrhi::IDevice* device);
        nvrhi::ICommandList* operator->() const
        {
            return handle.Get();
        }
        operator nvrhi::ICommandList*() const
        {
            return handle.Get();
        }

       private:
        std::weak_ptr<Impl> pool;
        CommandListHandle handle;
        bool recording = false;
    };

    void release(const TextureHandle&);
    void release(const BufferHandle&);
    void release(const CommandListHandle&, bool reusable = true);
    bool owns(const TextureHandle&) const;
    bool owns(const BufferHandle&) const;

    BindingSetHandle create(const BindingSetDesc&, nvrhi::IBindingLayout*);
    ProgramHandle create(const ProgramDesc&);
    ShaderHandle create(const ShaderDesc&, const void* code, size_t size);
    BindingLayoutHandle create(const BindingLayoutDesc&);
    SamplerHandle create(const SamplerDesc&);
    ComputePipelineHandle create(const ComputePipelineDesc&);
    GraphicsPipelineHandle create(
        const GraphicsPipelineDesc&,
        nvrhi::IFramebuffer*);
    PipelineHandle create(const PipelineDesc&);

    // Views and mutable objects with caller-controlled lifetimes.
    FramebufferHandle create(const FramebufferDesc&);
    AccelStructHandle create(const AccelStructDesc&);
    StagingTextureHandle create(
        const StagingTextureDesc&,
        nvrhi::CpuAccessMode);

    // Source compatibility for non-graph users. Only a checked-out pool
    // allocation needs returning. All other handles follow native RAII.
    template<class T>
    void destroy(const nvrhi::RefCountPtr<T>& handle)
    {
        if constexpr (
            std::is_same_v<T, nvrhi::ITexture> ||
            std::is_same_v<T, nvrhi::IBuffer> ||
            std::is_same_v<T, nvrhi::ICommandList>)
            release(handle);
    }

    nvrhi::IDevice* device = nullptr;
    ShaderFactory* shader_factory = nullptr;

   private:
    RenderResourceLimits limits;
    std::shared_ptr<Impl> impl;
    Impl& state();
};

RUZINO_NAMESPACE_CLOSE_SCOPE
