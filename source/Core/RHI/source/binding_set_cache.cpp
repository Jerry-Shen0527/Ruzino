#include "RHI/ResourceManager/binding_set_cache.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <list>
#include <mutex>
#include <unordered_map>

RUZINO_NAMESPACE_OPEN_SCOPE

struct BindingSetCache::Impl {
    struct Entry {
        uint64_t key;
        nvrhi::BindingSetHandle set;
        uint64_t last_used;
    };
    uint64_t frame = 0;
    using Lru = std::list<Entry>;
    using Index = std::unordered_multimap<uint64_t, Lru::iterator>;

    std::mutex mutex;
    nvrhi::IDevice* owner = nullptr;
    size_t capacity;
    Lru entries;
    Index index;
    BindingCacheStats counters;

    static bool matches(
        nvrhi::IBindingSet* set,
        nvrhi::IBindingLayout* layout,
        const nvrhi::BindingSetDesc& desc)
    {
        if (set->getLayout() != layout)
            return false;
        const auto* stored = set->getDesc();
        if (!stored || stored->trackLiveness != desc.trackLiveness ||
            stored->bindings.size() != desc.bindings.size())
            return false;
        for (size_t i = 0; i < desc.bindings.size(); ++i) {
            const auto& a = stored->bindings[i];
            const auto& b = desc.bindings[i];
            // nvrhi::BindingSetItem::operator== omits arrayElement in this
            // checkout.
            if (a != b || a.arrayElement != b.arrayElement)
                return false;
        }
        return true;
    }

    static uint64_t fingerprint(
        nvrhi::IBindingLayout* layout,
        const nvrhi::BindingSetDesc& desc)
    {
        // Indexing only. Confirm full descriptor equality including collisions.
        uint64_t hash =
            reinterpret_cast<uintptr_t>(layout) ^ desc.bindings.size();
        for (const auto& item : desc.bindings) {
            uint64_t data[2];
            static_assert(sizeof(data) == sizeof(item.rawData));
            std::memcpy(data, item.rawData, sizeof(data));
            const uint64_t view = data[0] ^ std::rotl(data[1], 27);
            const uint64_t meta = uint64_t(item.slot) |
                                  (uint64_t(item.type) << 32) |
                                  (uint64_t(item.dimension) << 40) |
                                  (uint64_t(item.format) << 48);
            const uint64_t resource =
                reinterpret_cast<uintptr_t>(item.resourceHandle);
            const uint64_t auxiliary =
                uint64_t(item.arrayElement) |
                (uint64_t(item.overrideComponentMapping) << 32);
            hash = std::rotl(hash, 17) ^
                   ((resource + view) * 0x9e3779b97f4a7c15ull) ^
                   ((meta ^ std::rotl(auxiliary, 11)) * 0xd6e8feb86659fd93ull);
        }
        return hash ^ (hash >> 29);
    }

    Lru::iterator erase(Lru::iterator last)
    {
        auto [it, end] = index.equal_range(last->key);
        for (; it != end; ++it) {
            if (it->second == last) {
                index.erase(it);
                break;
            }
        }
        ++counters.evictions;
        return entries.erase(last);
    }

    void clear()
    {
        index.clear();
        entries.clear();
        owner = nullptr;
        counters = {};
        frame = 0;
    }

    nvrhi::BindingSetHandle get(
        nvrhi::IDevice* device,
        const nvrhi::BindingSetDesc& desc,
        nvrhi::IBindingLayout* layout)
    {
        std::lock_guard lock(mutex);
        if (owner != device) {
            clear();
            owner = device;
        }
        if (!desc.trackLiveness || !capacity)
            return device->createBindingSet(desc, layout);

        if (!entries.empty() && matches(entries.front().set, layout, desc)) {
            ++counters.hits;
            entries.front().last_used = frame;
            return entries.front().set;
        }
        const uint64_t key = fingerprint(layout, desc);
        auto [it, end] = index.equal_range(key);
        for (; it != end; ++it) {
            auto entry = it->second;
            if (matches(entry->set, layout, desc)) {
                entries.splice(entries.begin(), entries, entry);
                ++counters.hits;
                entry->last_used = frame;
                return entry->set;
            }
        }
        ++counters.misses;
        auto result = device->createBindingSet(desc, layout);
        if (!result)
            return result;
        if (entries.size() == capacity)
            erase(std::prev(entries.end()));
        entries.push_front({ key, result, frame });
        try {
            index.emplace(key, entries.begin());
        }
        catch (...) {
            entries.pop_front();
            throw;
        }
        return result;
    }
};

BindingSetCache::BindingSetCache(size_t capacity)
    : impl(std::make_unique<Impl>())
{
    impl->capacity = capacity;
    impl->index.reserve(capacity);
}

BindingSetCache::~BindingSetCache() = default;

nvrhi::BindingSetHandle BindingSetCache::get(
    nvrhi::IDevice* device,
    const nvrhi::BindingSetDesc& desc,
    nvrhi::IBindingLayout* layout)
{
    return impl->get(device, desc, layout);
}

void BindingSetCache::invalidate(const nvrhi::IResource* resource)
{
    if (!resource)
        return;
    std::lock_guard lock(impl->mutex);
    // Only scan on actual eviction from the pool, never on normal recycling.
    for (auto it = impl->entries.begin(); it != impl->entries.end();) {
        const auto* desc = it->set->getDesc();
        if (!desc || std::any_of(
                         desc->bindings.begin(),
                         desc->bindings.end(),
                         [resource](const auto& item) {
                             return item.resourceHandle == resource;
                         }))
            it = impl->erase(it);
        else
            ++it;
    }
}

void BindingSetCache::gc(uint64_t idle_frames)
{
    std::lock_guard lock(impl->mutex);
    ++impl->frame;
    // Native persistent resources never pass through pool eviction. Do not
    // pin superseded render targets or old scene data indefinitely.
    while (!impl->entries.empty() &&
           impl->frame - impl->entries.back().last_used >= idle_frames)
        impl->erase(std::prev(impl->entries.end()));
}

void BindingSetCache::clear()
{
    std::lock_guard lock(impl->mutex);
    impl->clear();
}

BindingCacheStats BindingSetCache::stats() const
{
    std::lock_guard lock(impl->mutex);
    auto result = impl->counters;
    result.entries = impl->entries.size();
    return result;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
