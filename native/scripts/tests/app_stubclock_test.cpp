// The native game's stub SDL clock (app/linux/StubClock.cpp) is live: a cRZTimer sees the time spent inside one call, with no
// frame pump between its start and its reading (the original's cRZTimer reads SDL_GetTicks on every call).
// Then the timers by side (cRZCallbackTimer::Side): two loops fire them, each its own; with the simulation thread the city's steps and
// the frames that go by turns are those two (platform/CityLock.h).
#include "platform/CityLock.h"
#include "rz/cRZCallbackTimer.h"
#include "rz/cRZTimer.h"
#include <SDL.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
namespace linuxapp {
void InstallStubClock();
void PumpTimers(unsigned sides = ~0u);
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
    using linuxapp::PumpTimers;
    std::string fired;
    Named window(fired, 'w', cRZCallbackTimer::kWindow), city(fired, 'c', cRZCallbackTimer::kCity);
    PumpTimers(cRZCallbackTimer::kWindow);   // arms them all
    Sleep(4);
    PumpTimers(cRZCallbackTimer::kWindow);
    assert(fired == "w");
    PumpTimers(cRZCallbackTimer::kCity);
    assert(fired == "wc");
    Sleep(4);
    fired.clear();
    PumpTimers();   // one loop: all, in the order they were added
    assert(fired == "wc");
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
struct Seen {   // where a timer last fired
    std::atomic<int> fired{0};
    std::atomic<bool> onMain{false}, withCity{false};
    cRZCallbackTimer timer;
    Seen() {
        timer.SetCallbackFunction([](void* self) {
            auto* seen = static_cast<Seen*>(self);
            seen->onMain = platform::OnMainThread();
            seen->withCity = platform::OwnsCityLock();
            ++seen->fired;
        }, this);
    }
};
struct Steps final : platform::CityWorkerHooks {   // a paused city: its steps pump the city's timers (app/NativeSimThread.cpp)
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    void Step() override { linuxapp::PumpTimers(cRZCallbackTimer::kCity); }
};
void Threads() {
    using linuxapp::PumpTimers;
    platform::MarkMainThread();
    platform::CityLockState& s = platform::CityLockData();
    Steps steps;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &steps);
    Seen window, city, ring;   // window and ring: the side a timer has that none was set for
    city.timer.SetSide(cRZCallbackTimer::kCity);
    window.timer.StartPeriodic(2, nullptr);
    city.timer.StartPeriodic(2, nullptr);
    {
        const platform::CityLoop loop;
        std::uint64_t turns = 0;
        for (int i = 0; i < 101; ++i) {   // the first frame hands the steps over; due timers ask for no turn
            const platform::NestScope nest;
            PumpTimers(cRZCallbackTimer::kWindow);   // as FrameFree
            if (platform::CityBeginFrame(true, i == 0)) platform::CityHandStep(true);
            platform::CityEndFrame();
            if (i == 0) turns = s.turnsTaken;
            Sleep(2);
        }
        assert(s.turnsTaken == turns && s.waits == 0);
        assert(window.fired > 3 && window.onMain && !window.withCity);
        assert(city.fired > 3 && !city.onMain && city.withCity);
    }
    {   // a dialog: the steps are parked and the modal loop, which has the city, pumps every side
        const platform::ParkScope dialog;
        ring.timer.StartPeriodic(2, nullptr);
        PumpTimers();
        Sleep(4);
        PumpTimers();
        assert(ring.fired == 1 && ring.onMain && ring.withCity);
    }
    window.timer.Stop();
    city.timer.Stop();
    ring.timer.Stop();
    platform::CityShutdownRelease();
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
    Threads();
    std::puts("stub clock ok");
}
