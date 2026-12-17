#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Ruzino {

// A compiled output lifetime ends at the last scheduled reader. Multiple
// output slots can alias the same underlying resource (e.g. a bypass pass).
// Extend the physical lifetime before retiring this pass's inputs.
template<class Value>
class FrameResources {
   public:
    void compile(size_t passes, size_t outputs)
    {
        last_use.assign(outputs, SIZE_MAX);
        retirements.assign(passes, {});
    }

    void read(size_t slot, size_t pass, bool exported)
    {
        auto& end = last_use.at(slot);
        if (end == SIZE_MAX)
            end = pass;
        end = exported ? retirements.size() : std::max(end, pass);
    }

    void schedule(size_t slot, const void* key, const Value& value)
    {
        hold(key, value, last_use.at(slot));
    }

    void pin(const void* key, const Value& value)
    {
        hold(key, value, retirements.size());
    }

    void transfer_to_history(const void* key)
    {
        live.erase(key);
    }

    template<class Release>
    void retire(size_t pass, Release release)
    {
        auto& keys = retirements.at(pass);
        for (auto key : keys) {
            auto it = live.find(key);
            if (it != live.end() && it->second.end == pass) {
                release(it->second.value);
                live.erase(it);
            }
        }
        keys.clear();
    }

    template<class Release>
    void finish(Release release)
    {
        for (auto& [key, entry] : live)
            release(entry.value);
        live.clear();
        for (auto& keys : retirements)
            keys.clear();
    }

   private:
    struct Entry {
        size_t end;
        Value value;
    };
    std::vector<size_t> last_use;
    std::vector<std::vector<const void*>> retirements;
    std::unordered_map<const void*, Entry> live;

    void hold(const void* key, const Value& value, size_t end)
    {
        if (!key)
            return;
        auto [it, inserted] = live.try_emplace(key, end, value);
        if (!inserted && it->second.end >= end)
            return;
        it->second.end = end;
        if (end < retirements.size())
            retirements[end].push_back(key);
    }
};
}  // namespace Ruzino
