// The seed of a generator the original seeds from the clock at launch: the wall-clock seconds XOR a constant of its own.
// Fixed-step runs keep the constant the port always used, so their saves stay the same. SC4_RANDOMSEED=N takes the clock's
// place in other runs, so that two launches draw the same numbers.
#pragma once
#include <cstdint>
#include <cstdlib>

#include "platform/SimClock.h"

namespace platform {

inline std::uint32_t LaunchSeed(std::uint32_t originalXor, std::uint32_t fixedStepSeed) {
    if (FixedStep()) return fixedStepSeed;
    const char* text = std::getenv("SC4_RANDOMSEED");
    const auto clock = text && *text ? static_cast<std::uint32_t>(std::strtoull(text, nullptr, 0)) : static_cast<std::uint32_t>(CalendarNow());
    const std::uint32_t seed = clock ^ originalXor;
    return seed == 0 || seed == 0xffffffffu ? originalXor : seed;   // cRZRandom reads the clock again for these two
}

}  // namespace platform
