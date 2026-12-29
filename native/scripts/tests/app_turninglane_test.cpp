// The painted picture of the road with a turning lane (app/TurningLane.h), on a road picture made here: a straight one 13 m wide from top
// to bottom, its yellow line 0.5 m beside the middle of its car paths.
#include <cstdio>

#include "app/TurningLane.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace native::turninglane;

namespace {
constexpr int kSide = 128;   // 8 pixels a metre
std::vector<std::uint8_t> Road(int blue) {
    std::vector<std::uint8_t> rgba;
    for (int row = 0; row < kSide; ++row)
        for (int column = 0; column < kSide; ++column) {
            const double x = (column + 0.5) / 8 - 8;
            if (std::abs(x) > 6.5) rgba.insert(rgba.end(), {0, 0, 0, 0});
            else if (std::abs(x - 0.5) < 0.25) rgba.insert(rgba.end(), {200, 180, static_cast<std::uint8_t>(blue), 255});
            else rgba.insert(rgba.end(), {60, 60, 60, 255});
        }
    return rgba;
}
// How yellow the picture is `x` metres from the cell's middle, `row` pixels from the top: 0 asphalt, 100 the line's own colour.
int Yellow(const std::vector<std::uint8_t>& rgba, double x, int row) {
    const std::uint8_t* p = &rgba[static_cast<std::size_t>(row * kSide + static_cast<int>((x + 8) * 8)) * 4];
    return (p[0] - p[2]) * 100 / 160;
}
}  // namespace

int main() {
    const Line down{{-2.5, 8}, {-2.5, -8}}, up{{2.5, -8}, {2.5, 8}};
    std::vector<std::uint8_t> game = Road(40), white = Road(200);
    const Line line = Centre(down, up, {game, kSide});
    CHECK(line.size() == 33 && std::abs(line.front().y - 8) < 0.05 && std::abs(line.back().y + 8) < 0.05);
    for (const Point& p : line) CHECK(std::abs(p.x - 0.5) < 1e-6);   // on the painted line, not between the paths
    CHECK(Centre(down, up, {white, kSide}).empty() && !Paint({white, kSide}, line, 0, true));   // a texture mod's white line: the picture stays

    std::vector<std::uint8_t> open = game, closed = game, solid = game;
    CHECK(Paint({open, kSide}, line, 0, true) && Paint({closed, kSide}, line, 2, true) && Paint({solid, kSide}, line, 0, false));
    int dashes = 0;
    for (int row = 0; row < kSide; ++row) {
        CHECK(Yellow(open, 0.5, row) == 0);   // the old line is gone, asphalt in its place
        for (const double side : {-1.0, 1.0}) CHECK(Yellow(open, 0.5 + side * kSolid, row) == 100 && Yellow(solid, 0.5 + side * kBroken, row) == 0);
        dashes += Yellow(open, 0.5 + kBroken, row) == 100;
        CHECK(Yellow(open, 0.5 + kBroken, row) == Yellow(open, 0.5 - kBroken, row));
        CHECK(Yellow(open, 4, row) == 0 && open[static_cast<std::size_t>(row * kSide) * 4 + 3] == 0);   // the rest of the road and the ground
    }
    CHECK(dashes > kSide * 2 / 5 && dashes < kSide * 3 / 5);
    // Closed at the top: there the lines are at the ordinary line's place; from 6 m on, and at the bottom, nothing differs.
    CHECK(Yellow(closed, 0.5 + kSolid, 0) == 0 && Yellow(closed, 0.5 + kOldLine, 0) > 50 && Yellow(closed, 0.5 + kSolid / 2, 24) > 30);
    CHECK(std::equal(closed.begin() + 49 * kSide * 4, closed.end(), open.begin() + 49 * kSide * 4));
    if (!failures) std::puts("app_turninglane ok");
    return failures != 0;
}
