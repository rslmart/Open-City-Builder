#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace sc4 {

// port (mod "realistic", realistic.parking=MINUTES): a driver to a job in a dense centre needs time to park. The measure is the job
// places (low, medium and high; not freight) in the 9x9 cells around the job's cell, divided by 81. None of it is saved: the table
// is made from the lots when a city is opened and when a traffic round begins, and the searches only read it.
struct ParkingTable {
    static constexpr float kDefaultMinutes = 0.8f;
    static constexpr float kFreePlaces = 12.0f, kFullPlaces = 36.0f;   // none up to the first, the whole time from the second on
    int width = 0, depth = 0;
    std::vector<float> places;   // [x * depth + z]: job places per cell over the 9x9 cells around (x, z)

    // `own`: the job places of each cell, [x * depth + z]. Cells outside the city hold none.
    void Fill(int w, int d, const std::vector<double>& own) {
        width = w;
        depth = d;
        const std::size_t row = std::size_t(d) + 1;
        std::vector<double> sum(row * (std::size_t(w) + 1), 0.0);   // sum[(x, z)]: all cells before x and before z
        for (int x = 0; x < w; ++x)
            for (int z = 0; z < d; ++z)
                sum[(x + 1) * row + z + 1] = own[std::size_t(x) * d + z] + sum[x * row + z + 1] + sum[(x + 1) * row + z] - sum[x * row + z];
        places.assign(std::size_t(w) * std::size_t(d), 0.0f);
        for (int x = 0; x < w; ++x)
            for (int z = 0; z < d; ++z) {
                const std::size_t x0 = std::max(x - 4, 0), x1 = std::min(x + 5, w), z0 = std::max(z - 4, 0), z1 = std::min(z + 5, d);
                places[std::size_t(x) * d + z] = float((sum[x1 * row + z1] - sum[x0 * row + z1] - sum[x1 * row + z0] + sum[x0 * row + z0]) / 81.0);
            }
    }

    float Places(int x, int z) const {
        return unsigned(x) < unsigned(width) && unsigned(z) < unsigned(depth) ? places[std::size_t(x) * depth + z] : 0.0f;
    }
    // The time to park at a job on the cell, `top` the whole time.
    float Minutes(int x, int z, float top) const {
        return top * std::clamp((Places(x, z) - kFreePlaces) / (kFullPlaces - kFreePlaces), 0.0f, 1.0f);
    }
};

}  // namespace sc4
