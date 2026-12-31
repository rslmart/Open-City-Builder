#include "sc4/ParkCount.h"

#include <cassert>

int main() {
    using namespace sc4;
    assert(ParkBand(0, 4) == 0);
    assert(ParkBand(500, 0) == 0);
    for (std::size_t i = 0; i < kParkBandUpper.size(); ++i) {
        const auto boundary = kParkBandUpper[i] * 3;
        assert(ParkBand(boundary - 1, 3) == i);
        assert(ParkBand(boundary, 3) == i + 1);
    }
    assert(ParkBand(1000, 1) == 6);

    ParkCounts total{1, 20, 12, 3, 2, 6, 3, 5};
    total += ParkCounts{2, 60, 18, 5, 2, 10, 5, 8};
    assert(total.lots == 3 && total.jobs == 80 && total.commuters == 30);
    assert(total.car == 8 && total.carwalk == 4 && total.transit == 16 && total.walk == 8 && total.anycar == 13);
}
