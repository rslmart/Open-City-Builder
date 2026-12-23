// The C runtime's rand / srand as the GOG Windows build has them (MSVC 7.1 CRT, Windows 0x009efb9f / 0x009efb92): a per-thread
// state starting at 1, state = state * 0x343fd + 0x269ec3, the result (state >> 16) & 0x7fff, so 0..32767. The game's
// probability tables and products assume that range (the ambience cell multipliers top out at 32767); std::rand on Linux
// and macOS returns up to 2^31 - 1 and has its own sequence, so game code calls these instead.
// One state is shared by whoever owns the city (platform/CityLock.h): the main thread, and the simulation thread while it ticks
// (built-in mod "simthread"), so the simulation draws the one sequence the serial game draws. Every other thread keeps its own.
// With no simulation thread the main thread always owns the city: its state is the one it had before.
#pragma once
#include <cstdint>

#include "platform/CityLock.h"

namespace platform {

inline std::uint32_t& CrtRandState() {
    static std::uint32_t shared = 1;
    thread_local std::uint32_t own = 1;
    return OwnsCityLock() ? shared : own;
}
inline void CrtSrand(std::uint32_t seed) { CrtRandState() = seed; }
inline int CrtRand() {
    std::uint32_t& state = CrtRandState();
    state = state * 0x343fdu + 0x269ec3u;
    return static_cast<int>((state >> 16) & 0x7fffu);
}
constexpr int kCrtRandMax = 0x7fff;

}  // namespace platform
