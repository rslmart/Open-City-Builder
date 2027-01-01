#pragma once

#include "sc4/ZoneDeveloper.h"
#include "sc4/cSC4SimGrid.h"

namespace native {

struct GridView final : sc4::IZoneDeveloperGridApi {
    sc4::cSC4SimGrid<std::int16_t>* grid = nullptr;
    int TractShift() const override { return grid ? grid->GetTractShift() : 0; }
    std::int16_t TractValue(int x, int z) const override { return grid ? grid->GetTractValue(x, z) : 0; }
};

}  // namespace native
