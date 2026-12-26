// The game's SDL clock and timer as the recovered code sees them: the test stub SDL.h (scripts/tests/stubs), whose timers never
// fire by themselves. The frame loop drives them through these two functions; this file is apart from game_main_linux.cpp
// because the stub's names clash with the real SDL3 the window uses.
#include <SDL.h>

#include "platform/CityLock.h"
#include "platform/SimClock.h"
#include "rz/cRZCallbackTimer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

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

// The timers of a side, with what was added and removed since the last look. The list is its loop's own: the main thread's, or that of who has the city.
static std::vector<StubSDLTimer>& Timers(int list) {
    static std::vector<StubSDLTimer> timers[2];
    for (const StubSDLTimer& change : g_timerChanges[list].Take()) {
        if (change.callback) timers[list].push_back(change);
        else std::erase_if(timers[list], [&](const StubSDLTimer& t) { return t.id == change.id; });
    }
    return timers[list];
}

// Fires every armed timer of these sides whose interval has passed, in the order they were added (a timer is armed from the first pump of its side
// after it was added). The callback answers the next interval; 0 ends the timer. Callbacks may add or remove timers, so each one is looked up
// again by id. One that was removed does not fire any more; if the other side removes it, its callback may be under way.
void PumpTimers(unsigned sides) {
    if (sides & cRZCallbackTimer::kWindow) platform::AssertMainSide("PumpTimers");
    if (sides & cRZCallbackTimer::kCity) platform::AssertCityOwner("PumpTimers");
    const double now = GameNowMs();
    std::vector<SDL_TimerID> due;
    for (const int list : {0, 1}) {
        if (!(sides & (list ? cRZCallbackTimer::kCity : cRZCallbackTimer::kWindow))) continue;
        for (StubSDLTimer& t : Timers(list)) {
            if (t.armedAt < 0) t.armedAt = now;
            else if (now - t.armedAt >= t.interval) due.push_back(t.id);
        }
    }
    std::sort(due.begin(), due.end());
    for (const SDL_TimerID id : due) {
        const auto find = [id](std::vector<StubSDLTimer>& timers) { return std::find_if(timers.begin(), timers.end(), [id](const StubSDLTimer& t) { return t.id == id; }); };
        std::vector<StubSDLTimer>& timers = Timers(StubTimerList(id));
        auto timer = find(timers);
        if (timer == timers.end()) continue;   // removed by an earlier callback of this pump
        if (std::getenv("SC4_DEBUG")) std::printf("debug: timer %d fires\n", id);
        const std::uint32_t next = timer->callback(timer->interval, timer->param);
        Timers(StubTimerList(id));
        timer = find(timers);
        if (timer == timers.end()) continue;
        if (next == 0) {
            timers.erase(timer);
            if (id == g_activeTimerId) { g_timerCallback = nullptr; g_activeTimerId = 0; }
        } else {
            timer->interval = next;
            timer->armedAt = GameNowMs();
        }
    }
}

// The sound output's timers (AudioPlatform::IBackend::AddTimer: a fading sound's 20 ms update) are the same pumped timers, and
// the city's (cRZCallbackTimer::kCity): a fade runs where the rest of the sound code does.
std::uint32_t AddPumpedTimer(std::uint32_t intervalMs, std::uint32_t (*callback)(std::uint32_t, void*), void* context) {
    g_timerSide = cRZCallbackTimer::kCity;
    const SDL_TimerID id = SDL_AddTimer(intervalMs, callback, context);
    g_timerSide = cRZCallbackTimer::kWindow;
    return static_cast<std::uint32_t>(id);
}
void RemovePumpedTimer(std::uint32_t id) { SDL_RemoveTimer(static_cast<SDL_TimerID>(id)); }

}  // namespace linuxapp
