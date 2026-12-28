// Port: which parts of the city had their ground heights or their lots changed, and when, by blocks of 8 x 8 cells (the automata
// controllers' tracts, 128 m). The walk over the controllers (cSC4AutomataControllerManager::UpdateControllers) skips one only where
// nothing changed since its last visit. One table for all: a block too many only costs a visit.
// Every mark is set by the city's owner (platform/CityLock.h), which is also the only one to walk.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

#include "platform/CityLock.h"
#include "sc4/Revision.h"

namespace sc4 {

class cPlaceRevisions {
public:
    void Cells(int x0, int z0, int x1, int z1) {   // the lots or the ground of these cells changed
        platform::AssertCityOwner("cPlaceRevisions::Cells");
        const std::uint64_t now = NextRevision();
        for (int z = z0 >> 3; z <= z1 >> 3; ++z)
            for (int x = x0 >> 3; x <= x1 >> 3; ++x) blocks_[Index(x, z)] = now;
    }
    void Vertex(int x, int z) { Cells(x - 1, z - 1, x, z); }   // a vertex' height: that of the four cells around it
    void All() {
        platform::AssertCityOwner("cPlaceRevisions::All");
        all_ = NextRevision();
    }
    bool SameSince(std::uint64_t then, int blockX, int blockZ) const { return all_ <= then && blocks_[Index(blockX, blockZ)] <= then; }
    static int BlockOf(float metres) { return std::max(0, static_cast<int>(metres)) >> 7; }

private:
    static constexpr int kSide = 128;   // 1024 cells; beyond it (and one off the city's edge) blocks share a place
    static std::size_t Index(int x, int z) { return static_cast<std::size_t>((z & (kSide - 1)) * kSide + (x & (kSide - 1))); }
    std::uint64_t all_ = 0;
    std::vector<std::uint64_t> blocks_ = std::vector<std::uint64_t>(kSide * kSide, 0);
};
inline cPlaceRevisions& PlaceRevisions() { static cPlaceRevisions places; return places; }

}  // namespace sc4
