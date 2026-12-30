// Containers the game orders or hashes by object address (as the original does) visit their objects in an order that depends
// on where memory landed. In a fixed-step run (platform/SimClock.h) such a container uses a rank instead: the number of the
// object's addition to it, so two runs of one save visit the objects alike. Outside fixed-step runs nothing changes.
// Use: Add(p) before the object goes into the container, Remove(p) after it left; the container's hash or order asks Hash / Less.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/SimClock.h"

namespace platform {

class StableRanks {
public:
    void Add(const void* p) {
        if (FixedStep()) ranks_.emplace(p, next_++);
    }
    void Remove(const void* p) {
        if (FixedStep()) ranks_.erase(p);
    }
    void Clear() { ranks_.clear(); }
    // The rank of an added object; an object that was never added hashes to 0 and orders last (it is in no container).
    std::size_t Hash(const void* p, std::size_t normal) const {
        if (!FixedStep()) return normal;
        const auto it = ranks_.find(p);
        return it == ranks_.end() ? 0 : static_cast<std::size_t>(it->second);
    }
    bool Less(const void* a, const void* b) const {
        if (!FixedStep()) return std::less<const void*>()(a, b);
        return Rank(a) < Rank(b);
    }

private:
    std::uint64_t Rank(const void* p) const {
        const auto it = ranks_.find(p);
        return it == ranks_.end() ? ~std::uint64_t(0) : it->second;
    }
    std::unordered_map<const void*, std::uint64_t> ranks_;
    std::uint64_t next_ = 1;
};

// What a save lists instead of an address-ordered container's walk, fixed-step or not: its entries sorted by key(entry).
template <class Container, class Key>
std::vector<const typename Container::value_type*> SortedBy(const Container& container, Key key) {
    std::vector<std::pair<decltype(key(*container.begin())), const typename Container::value_type*>> keyed;   // a key costs calls: once each
    keyed.reserve(container.size());
    for (const auto& entry : container) keyed.emplace_back(key(entry), &entry);
    std::sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<const typename Container::value_type*> entries;
    entries.reserve(keyed.size());
    for (const auto& one : keyed) entries.push_back(one.second);
    return entries;
}

// An occupant's key for SortedBy: z, x, height.
template <class Occupant>
std::array<float, 3> PositionKey(Occupant* occupant) {
    float xyz[3] = {0.0f, 0.0f, 0.0f};
    if (occupant) occupant->GetPosition(xyz);
    for (float& value : xyz)
        if (value != value) value = 0.0f;   // not a number, from a damaged save: it would break the sort
    return {xyz[2], xyz[0], xyz[1]};
}

}  // namespace platform
