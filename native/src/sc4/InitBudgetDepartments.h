// The budget departments the traffic, pollution (sanitation), police and fire simulators' Init create. Each Init runs these on a
// new city and on a loaded one: CreateDepartmentBudget returns the loaded department (cSC4BudgetSimulator::CreateDepartmentBudget,
// original 0x100221680), and CreateLineItem replaces the loaded line of the same id with a zeroed one without releasing the old
// (cSC4DepartmentBudget::CreateLineItem, original 0x100244709), so a load resets these lines. That mirrors an original-game bug.
#pragma once
#include <cstdint>
#include <initializer_list>
#include <tuple>

#include "sc4/BudgetSimulator.h"

namespace sc4 {

// cSC4TrafficSimulator::Init (original 0x100077ac8): roads 0xc921ceea lines 1-3 (0x100078794..0x1000787ea), Mass Transit
// 0xc921ceeb lines 1-3 (0x10007887b, 0x1000788bc, 0x10007890e) are created again on a load. Lines 4-6 only when missing.
inline void EnsureTrafficBudgetDepartments(cSC4BudgetSimulator* budget, std::uint32_t roadsId, std::uint32_t transitId,
                                           float roadsMax, float transitMax) {
    if (!budget) return;
    auto line = [](cSC4DepartmentBudget* d, std::uint32_t id, std::uint32_t name, bool income) {
        if (cSC4LineItem* item = d->CreateLineItem(id, false)) {
            item->SetName(0x6a3ff01c, name);
            if (income) item->SetType(1);
        }
    };
    auto make = [&](std::uint32_t id, std::uint32_t name, float maxFunding, std::initializer_list<std::tuple<std::uint32_t, std::uint32_t, bool>> lines) {
        cSC4DepartmentBudget* d = budget->CreateDepartmentBudget(id, 0xaa369059);
        if (!d) return;
        d->SetDepartmentName(0x6a3ff01c, name);
        d->SetMaxAllowedFundingPercentage(maxFunding);
        for (const auto& [n, label, income] : lines) line(d, n, label, income);
    };
    make(roadsId, 0x4a493b73, roadsMax, {{1, 0xea8446be, false}, {2, 0x2a8446da, false}, {3, 0x2a8446df, false}});
    make(transitId, 0xea493b83, transitMax, {{1, 0xea5f96e7, false}, {2, 0x8a5f978c, true}, {3, 0x6a8b0cfb, false}});
    // every Init, loaded departments too, in this order: the lines a department still lacks
    static constexpr struct { bool transit; std::uint32_t id, name; bool income; } kLater[] = {
        {true, 4, 0x2ab7ea93, false}, {true, 5, 0x8bce33e0, false}, {false, 4, 0xcbce33d5, false},
        {true, 6, 0x8bce33e1, false}, {false, 5, 0x0c3bf3c4, true},  {false, 6, 0xea5f96e7, false}};
    for (const auto& later : kLater) {
        cSC4DepartmentBudget* d = budget->GetDepartmentBudget(later.transit ? transitId : roadsId);
        if (d && !d->GetLineItem(later.id)) line(d, later.id, later.name, later.income);
    }
}

// cSC4PollutionSimulator::Init (original 0x100095092): sanitation 0x6a42a8f5 lines 10/20/30 (0x1000956f7, 0x100095736,
// 0x100095775) are created again on a load.
inline void EnsureSanitationBudgetDepartment(cSC4BudgetSimulator* budget) {
    if (!budget) return;
    cSC4DepartmentBudget* department = budget->CreateDepartmentBudget(0x6a42a8f5, 0x4a357eaf);
    if (!department) return;
    department->SetDepartmentName(0x6a3ff01c, 0xca4938f8);
    department->SetMaxAllowedFundingPercentage(1.2f);
    static constexpr std::pair<std::uint32_t, std::uint32_t> kLines[] = {{10, 0xca57fe96}, {20, 0x4a57fff0}, {30, 0x0a580005}};
    for (const auto& line : kLines)
        if (cSC4LineItem* item = department->CreateLineItem(line.first, false)) item->SetName(0x6a3ff01c, line.second);
}

// cSC4PoliceSimulator::Init (original 0x1000a29e0 / 0x1000a2a70) and cSC4FireProtectionSimulator::Init (0x1002fa988): line 1
// is created again on a load. The department's locally funded objects (dept+0x88) and each station's funding stay.
inline void EnsureProtectionBudgetDepartment(cSC4BudgetSimulator* budget, std::uint32_t id, std::uint32_t nameInstance, float maxFunding) {
    if (!budget) return;
    cSC4DepartmentBudget* department = budget->CreateDepartmentBudget(id, 0x4a357b40);
    if (!department) return;
    department->SetDepartmentName(0x6a3ff01c, nameInstance);
    department->SetMaxAllowedFundingPercentage(maxFunding);
    if (cSC4LineItem* item = department->CreateLineItem(1, true)) item->SetDisplayFlag(1, false);
}

}  // namespace sc4
