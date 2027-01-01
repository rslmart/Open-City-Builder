#pragma once

#include "sc4/cSTETerrain.h"

namespace native {

inline bool ZoneCellHasWater(const sc4::cSTETerrain* terrain, int x, int z) {
    return terrain && x >= 0 && z >= 0 &&
           terrain->CellHasWater(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z));
}

}  // namespace native
