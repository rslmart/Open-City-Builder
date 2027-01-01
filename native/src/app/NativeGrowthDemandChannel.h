#pragma once

#include "sc4/GrowthDeveloper.h"
#include "sc4/cSC4Demand.h"

namespace native {

// One demand channel: vslot 0x40 / 0x88 of cSC4Demand.
struct DemandChannel final : sc4::IGrowthDemandApi {
    sc4::cSC4Demand* demand = nullptr;
    float GetValue() const override { return demand ? demand->QuerySupplyValue() : 0.0f; }
    float GetActiveValue() const override { return demand ? demand->QueryActiveDemandValue() : 0.0f; }
    void AddToDemand(float amount) override { if (demand) demand->AddToDemandValue(amount); }
};

}  // namespace native
