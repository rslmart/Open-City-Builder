// The game's SDL clock and timer as the recovered code sees them: the test stub SDL.h (scripts/tests/stubs), whose timers never
// fire by themselves. The frame loop drives them through these two functions; this file is apart from game_main_linux.cpp
// because the stub's names clash with the real SDL3 the window uses.
#include <SDL.h>

#include "platform/SimClock.h"
#include "rz/cRZCallbackTimer.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace linuxapp {

// The machine's clock: the frame laps, the frame pacing and the limits of a test script's waits.
double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// The game's clock (platform/SimClock.h: counted in a fixed-step run): the ticks the recovered code reads and the pumped timers.
static double GameNowMs() {
    return std::chrono::duration<double, std::milli>(platform::ClockNow().time_since_epoch()).count();
}

// SDL_GetTicks / SDL_GetTicksNS for the stub SDL clock: the game's clock since start-up, read on every call (GOG's cRZTimer,
// 0x00890377, reads the performance counter on every query, so a budget measured inside one call runs out), never 0 (a
// cRZTimer started at tick 0 counts as stopped). Under SC4_FIXEDSTEP every read on the main thread moves the counted clock on.
static std::uint64_t GameClockNs() {
    static const auto start = platform::ClockNow();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(platform::ClockNow() - start).count();
    return 1'000'000ull + static_cast<std::uint64_t>(ns < 0 ? 0 : ns);
}

void InstallStubClock() { g_clockNS = &GameClockNs; }

std::uint32_t GameTicks() { return SDL_GetTicks(); }

// PumpTimers would fire one of these sides (cRZCallbackTimer::Side) now.
bool TimerDue(unsigned sides) {
    const double now = GameNowMs();
    const std::lock_guard<std::mutex> lock(g_timersMutex);
    for (const StubSDLTimer& t : g_timers)
        if ((t.side & sides) && t.armedAt >= 0 && now - t.armedAt >= t.interval) return true;
    return false;
}

// Fires every armed timer of these sides whose interval has passed (a timer is armed from the first pump after it was added, of any
// side). The callback answers the next interval; 0 ends the timer. Callbacks may add or remove timers, so each one is looked up again
// by id. A side's timers are pumped and removed by one thread at a time: the main thread, or who has the city.
void PumpTimers(unsigned sides) {
    const double now = GameNowMs();
    std::vector<SDL_TimerID> due;
    std::unique_lock<std::mutex> lock(g_timersMutex);
    for (StubSDLTimer& t : g_timers) {
        if (t.armedAt < 0) t.armedAt = now;
        else if ((t.side & sides) && now - t.armedAt >= t.interval) due.push_back(t.id);
    }
    for (SDL_TimerID id : due) {
        StubSDLTimer timer{};
        bool live = false;
        for (const StubSDLTimer& t : g_timers) if (t.id == id) { timer = t; live = true; break; }
        if (!live) continue;   // removed by an earlier callback of this pump
        lock.unlock();
        if (std::getenv("SC4_DEBUG")) std::printf("debug: timer %d fires\n", id);
        const std::uint32_t next = timer.callback(timer.interval, timer.param);
        lock.lock();
        for (auto it = g_timers.begin(); it != g_timers.end(); ++it) {
            if (it->id != id) continue;
            if (next == 0) {
                g_timers.erase(it);
                if (id == g_activeTimerId) { g_timerCallback = nullptr; g_activeTimerId = 0; }
            } else {
                it->interval = next;
                it->armedAt = GameNowMs();
            }
            break;
        }
    }
}

// The sound output's timers (AudioPlatform::IBackend::AddTimer: a fading sound's 20 ms update) are the same pumped timers, and
// the city's (cRZCallbackTimer::kCity): a fade runs where the rest of the sound code does.
std::uint32_t AddPumpedTimer(std::uint32_t intervalMs, std::uint32_t (*callback)(std::uint32_t, void*), void* context) {
    g_timerSide = cRZCallbackTimer::kCity;
    const SDL_TimerID id = SDL_AddTimer(intervalMs, callback, context);
    g_timerSide = cRZCallbackTimer::kInTurn;
    return static_cast<std::uint32_t>(id);
}
void RemovePumpedTimer(std::uint32_t id) { SDL_RemoveTimer(static_cast<SDL_TimerID>(id)); }

}  // namespace linuxapp
