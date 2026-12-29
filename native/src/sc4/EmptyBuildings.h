// Port (built-in mod "realistic"): an abandoned building makes the blocks around it less wanted, the more the longer it stands empty.
#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "sc4/Lot.h"
#include "sc4/cSC4SimGrid.h"

namespace sc4 {

// The points one building takes from the tracts (4 x 4 cells, as the growth developers') around it: `first`, growing to `later` over `days`;
// the full points in the first ring, half in the second, so about 10 cells far; at most `most` for all buildings together: several take no
// more than an old one alone. With 15 the empty ones made ever more empty ones (20 years of a grown 512 city: 9.0 % of the lots, 6.1 without; with 5: 6.6).
struct EmptyBuildingRule { int first = 2, later = 5, days = 730, rings = 2, most = 5; };
inline constexpr int kEmptyBuildingTractSize = 4;

// How long a building stands empty, from what the game saves: an abandoned lot's day is that of its last step down in condition (1 to 4, one
// step in `stepDays`, cSC4LotDeveloper::TestCondition; cSC4Lot::SetCondition sets the day anew, Mac x64 0x1001804c4). One abandoned
// in a poor condition counts up to two steps too old.
inline int EmptyBuildingDays(const cSC4Lot& lot, int stepDays) {
    return (std::clamp<int>(lot.GetCondition(), 1, 4) - 1) * stepDays + std::max(0, lot.GetDaysSinceLastStateChange());
}

// All abandoned lots into one map, a fixed number of tracts each; whole thousandths of a point, so the lots' order does not matter.
// A building's own tracts are left out: below 50 points nobody moves in, so it would keep itself empty.
template <class Lots>
void FillEmptyBuildingMap(const Lots& lots, int stepDays, cSC4SimGrid<std::int16_t>& map) {
    constexpr EmptyBuildingRule rule;
    const int countX = map.GetTractCountX(), countZ = map.GetTractCountZ(), shift = map.GetTractShift();
    std::vector<std::int32_t> sum(static_cast<std::size_t>(countX) * static_cast<std::size_t>(countZ));
    const auto at = [&](int x, int z) -> std::int32_t& { return sum[static_cast<std::size_t>(x) * static_cast<std::size_t>(countZ) + static_cast<std::size_t>(z)]; };
    for (const cSC4Lot* lot : lots) {
        if (!lot || lot->GetState() != kLotStateAbandoned || !lot->GetBuildingType(false)) continue;
        std::int32_t r[4];
        lot->GetBoundingRect(r);
        const int x0 = r[0] >> shift, z0 = r[1] >> shift, x1 = r[2] >> shift, z1 = r[3] >> shift;
        const int points = 1000 * rule.first + 1000 * (rule.later - rule.first) * std::min(EmptyBuildingDays(*lot, stepDays), rule.days) / rule.days;
        for (int x = std::max(0, x0 - rule.rings); x <= std::min(countX - 1, x1 + rule.rings); ++x)
            for (int z = std::max(0, z0 - rule.rings); z <= std::min(countZ - 1, z1 + rule.rings); ++z)
                if (const int ring = std::max({x0 - x, x - x1, z0 - z, z - z1}); ring > 0) at(x, z) += points * (rule.rings + 1 - ring) / rule.rings;
    }
    for (int x = 0; x < countX; ++x)
        for (int z = 0; z < countZ; ++z) map.SetTractValue(x, z, static_cast<std::int16_t>(-std::min(rule.most, (at(x, z) + 500) / 1000)));
}

// The city's map, not saved. The growth developers' monthly sum renews it (`renew`), once for all that start on the same day; a question about
// a cell gets the last one, or one made for it in a city just opened. Null with the mod off: no map is made and no lot looked at.
class EmptyBuildingMap {
public:
    using Grid = cSC4SimGrid<std::int16_t>;
    template <class Fill>
    const Grid* Get(bool on, std::int32_t day, bool renew, Fill&& fill) {
        if (!on) Clear();
        else if (!grid_ || (renew && day_ != day)) {
            if (!grid_) {
                grid_ = std::make_unique<Grid>();
                grid_->SetTractSize(kEmptyBuildingTractSize);
            }
            fill(*grid_);
            day_ = renew ? day : -1;
        }
        return grid_.get();
    }
    void Clear() { grid_.reset(); }

private:
    std::unique_ptr<Grid> grid_;
    std::int32_t day_ = -1;
};

}  // namespace sc4
