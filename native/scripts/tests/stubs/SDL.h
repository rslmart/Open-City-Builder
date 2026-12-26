// Stub SDL.h used to build/test recovered units without SDL installed:
//   clang++ -std=c++20 -Isrc -Iscripts/tests/stubs <test.cpp> <sources...>
#pragma once
#include <cstdint>

// The clock: the game installs g_clockNS (StubClock.cpp, read on every call, as the original's timers read the counter on every
// query); tests leave it unset and set g_ticks / g_ticksNS by hand. A test that only sets g_ticks gets its milliseconds.
inline std::uint64_t (*g_clockNS)() = nullptr;
inline std::uint32_t g_ticks = 0;
inline std::uint64_t g_ticksNS = 0;
inline std::uint64_t SDL_GetTicksNS() {
    if (g_clockNS) return g_clockNS();
    return g_ticksNS ? g_ticksNS : std::uint64_t(g_ticks) * 1'000'000ull;
}
inline std::uint32_t SDL_GetTicks() { return g_clockNS ? static_cast<std::uint32_t>(g_clockNS() / 1'000'000ull) : g_ticks; }
inline std::uint64_t SDL_GetPerformanceCounter() { return 12345; }
inline std::uint64_t SDL_GetPerformanceFrequency() { return 1'000'000'000ull; }

// Timers are never fired by themselves: tests invoke g_timerCallback (the timer this thread added last) by hand; the native game's
// frame loop fires every armed timer when its interval has passed (linuxapp::PumpTimers).
// A callback's return value is the next interval, 0 removes the timer (SDL's contract).
// side: whose loop fires it (rz/cRZCallbackTimer.h, Side); taken from g_timerSide of the thread that adds it. Each loop has a list of its
// own; what any thread adds or removes is handed over to it (no callback: removed), so nobody waits for the other's loop.
#include <atomic>

#include "platform/HandOver.h"
using SDL_TimerID = int;
using SDL_TimerCallback = std::uint32_t (*)(std::uint32_t, void*);
struct StubSDLTimer { SDL_TimerID id; SDL_TimerCallback callback = nullptr; void* param = nullptr; std::uint32_t interval = 0; double armedAt = -1.0; };
inline platform::HandOver<StubSDLTimer> g_timerChanges[2];   // the windows' (side 2), the city's (4)
inline int StubTimerList(SDL_TimerID id) { return id & 1; }
inline thread_local unsigned g_timerSide = 2;
inline thread_local SDL_TimerCallback g_timerCallback = nullptr;
inline thread_local void* g_timerParam = nullptr;
inline thread_local std::uint32_t g_timerInterval = 0;
inline std::atomic<SDL_TimerID> g_timersAdded{0};
inline thread_local SDL_TimerID g_activeTimerId = 0;
inline bool g_timerCreationFails = false;
inline SDL_TimerID SDL_AddTimer(std::uint32_t interval, SDL_TimerCallback cb, void* param) {
    if (g_timerCreationFails) return 0;
    g_timerCallback = cb; g_timerParam = param; g_timerInterval = interval;
    g_activeTimerId = 2 * ++g_timersAdded + (g_timerSide == 4 ? 1 : 0);   // in the order they were added
    g_timerChanges[StubTimerList(g_activeTimerId)].Push({g_activeTimerId, cb, param, interval});
    return g_activeTimerId;
}
inline void SDL_RemoveTimer(SDL_TimerID id) {
    g_timerChanges[StubTimerList(id)].Push({id});
    if (id == g_activeTimerId) { g_timerCallback = nullptr; g_activeTimerId = 0; }
}
