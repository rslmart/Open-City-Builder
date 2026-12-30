// Two pictures of the same view compared, for the lab and the tests of the built-in mod "modernbase" (CityCards.h).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace gd {

struct CardDifference {
    struct Patch { int x0, y0, x1, y1; std::size_t points; };
    std::size_t any = 0, more = 0;     // points that differ at all, and by more than 1 of 255
    int largest = 0, x = 0, y = 0;     // and where
    std::vector<Patch> patches;        // those larger than 2x2 of points that differ by more than 1 (touching, corners too), the largest first
    bool Holds(std::size_t points) const { return more * 1000 <= points && patches.empty(); }   // the plan's rule
};
// Rows of blue, green, red, alpha from the top left; the alpha is no part of the picture.
inline CardDifference CompareCards(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, int width, int height) {
    CardDifference d;
    std::vector<bool> differs(std::size_t(width) * height);
    for (std::size_t i = 0; i < differs.size(); ++i) {
        int most = 0;
        for (std::size_t c = 0; c < 3; ++c) most = std::max(most, std::abs(int(a[i * 4 + c]) - int(b[i * 4 + c])));
        d.any += most > 0, d.more += most > 1, differs[i] = most > 1;
        if (most > d.largest) d.largest = most, d.x = int(i % width), d.y = int(i / width);
    }
    std::vector<std::pair<int, int>> todo;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            if (!differs[std::size_t(y) * width + x]) continue;
            CardDifference::Patch patch{x, y, x, y, 0};
            differs[std::size_t(y) * width + x] = false;
            for (todo.assign(1, {x, y}); !todo.empty();) {
                const auto [px, py] = todo.back();
                todo.pop_back();
                ++patch.points;
                patch.x0 = std::min(patch.x0, px), patch.x1 = std::max(patch.x1, px), patch.y0 = std::min(patch.y0, py), patch.y1 = std::max(patch.y1, py);
                for (int ny = std::max(0, py - 1); ny <= std::min(height - 1, py + 1); ++ny)
                    for (int nx = std::max(0, px - 1); nx <= std::min(width - 1, px + 1); ++nx)
                        if (differs[std::size_t(ny) * width + nx]) differs[std::size_t(ny) * width + nx] = false, todo.push_back({nx, ny});
            }
            if (patch.x1 - patch.x0 > 1 || patch.y1 - patch.y0 > 1) d.patches.push_back(patch);
        }
    std::sort(d.patches.begin(), d.patches.end(), [](const auto& p, const auto& q) { return p.points > q.points; });
    return d;
}

}  // namespace gd
