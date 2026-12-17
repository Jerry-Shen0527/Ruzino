#pragma once

#include <nvrhi/nvrhi.h>

#include <memory>

#include "RHI/api.h"

RUZINO_NAMESPACE_OPEN_SCOPE

struct BindingCacheStats {
    size_t entries = 0;
    size_t hits = 0;
    size_t misses = 0;
    size_t evictions = 0;
};

// One cache per device owner. Returned handles can outlive any cache entry.
// Release cached references before shutting down the device.
class RHI_API BindingSetCache {
   public:
    explicit BindingSetCache(size_t capacity = 256);
    ~BindingSetCache();
    BindingSetCache(const BindingSetCache&) = delete;
    BindingSetCache& operator=(const BindingSetCache&) = delete;

    nvrhi::BindingSetHandle get(
        nvrhi::IDevice* device,
        const nvrhi::BindingSetDesc& desc,
        nvrhi::IBindingLayout* layout);
    void invalidate(const nvrhi::IResource* resource);
    void gc(uint64_t idle_frames = 120);
    void clear();
    BindingCacheStats stats() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
