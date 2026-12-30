// The ground as the static view on the card has it (built-in mod "modernbase", port: CityBase.h), point by point: what of it is another now makes stale
// what lies on it.
#pragma once

#include <cstdint>
#include <vector>

namespace scene {

struct BaseGround {
    struct Point {
        float height = 0.0f;
        std::uint8_t colour[3] = {}, split = 0;   // its own part, without the daylight; its cell's: which way the two halves lie
        friend bool operator==(const Point&, const Point&) = default;
    };
    std::vector<Point> points;
    std::uint32_t seen = 0;   // of the terrain view's changes
};

}  // namespace scene
