// The native game's stub SDL clock (app/linux/StubClock.cpp) is live: a cRZTimer sees the time spent inside one call, with no
// frame pump between its start and its reading (the original's cRZTimer reads SDL_GetTicks on every call).
#include "rz/cRZTimer.h"
#include <SDL.h>
#include <cassert>
#include <chrono>
#include <cstdio>
namespace linuxapp { void InstallStubClock(); }
int main() {
    linuxapp::InstallStubClock();
    assert(SDL_GetTicks() >= 1 && SDL_GetTicksNS() >= 1'000'000ull);   // never 0: a timer started at tick 0 counts as stopped
    cRZTimer us(cRZTimer::kMicroseconds);
    cRZTimer ms(cRZTimer::kMilliseconds);
    us.Start();
    ms.Start();
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
    while (std::chrono::steady_clock::now() < until) {}
    assert(us.GetElapsedTimeU32() >= 3000);
    assert(ms.GetElapsedTimeU32() >= 3);
    std::puts("stub clock ok");
}
