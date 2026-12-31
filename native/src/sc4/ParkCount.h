#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sc4 {

inline constexpr std::array kParkBandUpper{5u, 10u, 20u, 40u, 80u, 160u};
inline constexpr std::array kParkBandLabels{"0-5", "5-10", "10-20", "20-40", "40-80", "80-160", "160+"};

// The job places per cell over the 9x9 cells around a job (sc4/Parking.h), and how a way to work ends.
inline constexpr std::array kPlaceBandUpper{5u, 10u, 15u, 20u, 30u, 40u, 60u};
inline constexpr std::array kPlaceBandLabels{"0-5", "5-10", "10-15", "15-20", "20-30", "30-40", "40-60", "60+"};
inline constexpr std::array kArrivalLabels{"car", "carwalk", "transit", "walk"};   // carwalk: from a garage or station on foot

inline std::size_t PlaceBand(float places) {
    std::size_t band = 0;
    while (band < kPlaceBandUpper.size() && places >= float(kPlaceBandUpper[band])) ++band;
    return band;
}

// Lower bounds are inclusive. Integer division is exact for comparison against integral boundaries.
inline std::size_t ParkBand(std::uint64_t jobs, std::uint64_t cells) {
    const std::uint64_t density = cells ? jobs / cells : 0;
    std::size_t band = 0;
    while (band < kParkBandUpper.size() && density >= kParkBandUpper[band]) ++band;
    return band;
}

struct ParkCounts {
    std::uint64_t lots = 0, jobs = 0, commuters = 0;
    std::uint64_t car = 0, carwalk = 0, transit = 0, walk = 0, anycar = 0;

    ParkCounts& operator+=(const ParkCounts& other) {
        lots += other.lots;
        jobs += other.jobs;
        commuters += other.commuters;
        car += other.car;
        carwalk += other.carwalk;
        transit += other.transit;
        walk += other.walk;
        anycar += other.anycar;
        return *this;
    }
};

}  // namespace sc4
