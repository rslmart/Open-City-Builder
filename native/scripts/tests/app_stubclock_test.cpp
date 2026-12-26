// The native game's stub SDL clock (app/linux/StubClock.cpp) is live: a cRZTimer sees the time spent inside one call, with no
// frame pump between its start and its reading (the original's cRZTimer reads SDL_GetTicks on every call).
// Then the timers by side (cRZCallbackTimer::Side): with the simulation thread the city's steps fire the city's, the frames that go by
// turns the windows' (platform/CityLock.h).
#include "platform/CityLock.h"
#include "rz/cRZCallbackTimer.h"
#include "rz/cRZTimer.h"
#include "city_owner.h"
#include <SDL.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
namespace linuxapp {
void InstallStubClock();
void PumpTimers(unsigned sides = ~0u);
}
namespace {
void Sleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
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
        const WithoutCity free;
        const std::uint64_t takes = s.mainTakes;
        for (int i = 0; i < 100; ++i) {
            PumpTimers(cRZCallbackTimer::kWindow);   // as FrameFree
            Sleep(2);
        }
        assert(s.mainTakes == takes);   // due timers do not take the city
        assert(window.fired > 3 && window.onMain && !window.withCity);
        assert(city.fired > 3 && !city.onMain && city.withCity);
    }
    {   // the other side is put aside while it looks at the timers: a picture goes on, and what is due fires in the next
        const int fired = window.fired;
        std::atomic<int> at{0};
        std::thread other([&] {
            const std::lock_guard lock(g_timersMutex);
            for (at = 1; at == 1;) Sleep(1);
        });
        while (!at) Sleep(1);
        Sleep(4);
        PumpTimers(cRZCallbackTimer::kWindow);
        assert(window.fired == fired);
        at = 2;
        other.join();
        PumpTimers(cRZCallbackTimer::kWindow);
        for (int i = 0; i < 1000 && window.fired == fired; ++i, Sleep(1)) PumpTimers(cRZCallbackTimer::kWindow);   // (or the simulation's was at them)
        assert(window.fired > fired);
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
    Threads();
    std::puts("stub clock ok");
}
