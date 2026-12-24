// The native game's stub SDL clock (app/linux/StubClock.cpp) is live: a cRZTimer sees the time spent inside one call, with no
// frame pump between its start and its reading (the original's cRZTimer reads SDL_GetTicks on every call).
// Then the timers by side (cRZCallbackTimer::Side): two loops fire them, each its own.
#include "rz/cRZCallbackTimer.h"
#include "rz/cRZTimer.h"
#include <SDL.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
namespace linuxapp {
void InstallStubClock();
void PumpTimers(unsigned sides = ~0u);
bool TimerDue(unsigned sides);
}
namespace {
void Sleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
struct Named {
    std::string* fired;
    char name;
    cRZCallbackTimer timer;
    Named(std::string& to, char n, cRZCallbackTimer::Side side) : fired(&to), name(n) {
        timer.SetCallbackFunction([](void* self) { auto* n = static_cast<Named*>(self); *n->fired += n->name; }, this);
        timer.SetSide(side);
        timer.StartPeriodic(2, nullptr);
    }
};
void Sides() {
    using linuxapp::PumpTimers, linuxapp::TimerDue;
    std::string fired;
    Named turn(fired, 't', cRZCallbackTimer::kInTurn), window(fired, 'w', cRZCallbackTimer::kWindow), city(fired, 'c', cRZCallbackTimer::kCity);
    assert(!TimerDue(~0u));   // not armed yet: that needs no turn
    PumpTimers(cRZCallbackTimer::kWindow);   // arms them all
    Sleep(4);
    assert(TimerDue(cRZCallbackTimer::kInTurn));
    PumpTimers(cRZCallbackTimer::kWindow);
    assert(fired == "w" && !TimerDue(cRZCallbackTimer::kWindow) && TimerDue(cRZCallbackTimer::kInTurn));
    PumpTimers(cRZCallbackTimer::kCity);
    assert(fired == "wc");
    Sleep(4);
    fired.clear();
    PumpTimers();   // one loop: all, in the order they were added
    assert(fired == "twc");
    turn.timer.Stop();
    // the simulation thread fires the city's while the main thread's come and go
    std::string mine;
    window.fired = &mine;
    std::thread other([] { for (int i = 0; i < 20; ++i) { PumpTimers(cRZCallbackTimer::kCity); Sleep(1); } });
    for (int i = 0; i < 20; ++i) {
        const Named brief(mine, 'b', cRZCallbackTimer::kWindow);
        PumpTimers(cRZCallbackTimer::kWindow);
        Sleep(1);
    }
    other.join();
    assert(mine.find('w') != std::string::npos && mine.find('c') == std::string::npos);
    assert(fired.size() > 3 && fired.find_first_not_of('c', 3) == std::string::npos);
}
}  // namespace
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
    Sides();
    std::puts("stub clock ok");
}
