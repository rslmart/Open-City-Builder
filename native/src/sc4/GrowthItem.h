// One tract of a growth or decline list, shared by the growth developer and the building development simulator.
#pragma once

#include <cstdint>

namespace sc4 {

// cISC4GrowthDeveloper::GrowthItem (0xc bytes): one tract of a growth/decline list. `style` is the
// per-item style index the last map-update stage assigned (see the quirk in GrowthDeveloper.h).
struct GrowthItem {
    std::int32_t x = 0;        // +0x00 tract x
    std::int32_t z = 0;        // +0x04 tract z
    std::int32_t style = 1;    // +0x08 style index (starts at 1 in the list-building stage)
};
static_assert(sizeof(GrowthItem) == 0xc, "GrowthItem must stay 0xc bytes");

}  // namespace sc4
