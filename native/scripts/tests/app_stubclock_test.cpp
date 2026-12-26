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
#include <vector>
namespace linuxapp {
void InstallStubClock();
void PumpTimers(unsigned sides = ~0u);
}
namespace {
void Sleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
struct Seen {   // where a timer last fired
    std::atomic<int> fired{0};
    std::atomic<bool> onMain{false}, withCity{false};
    std::atomic<int>* at = nullptr;   // it says 1 there, and goes on when that is 2 (or after 10 s)
    cRZCallbackTimer timer;
    Seen() {
        timer.SetCallbackFunction([](void* self) {
            auto* seen = static_cast<Seen*>(self);
            seen->onMain = platform::OnMainThread();
            seen->withCity = platform::OwnsCityLock();
            if (seen->at) for (int i = *seen->at = 1; i < 10000 && *seen->at == 1; ++i) Sleep(1);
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
    {   // each side is put aside in the middle of its timers: the other fires its own, adds one to them and takes one away. That one never fires.
        const WithoutCity free;
        for (const bool main : {true, false}) {
            Seen stuck, removed, added;
            std::atomic<int> at{0};
            stuck.at = &at;
            for (Seen* one : {&stuck, &removed, &added}) one->timer.SetSide(main ? cRZCallbackTimer::kWindow : cRZCallbackTimer::kCity);
            const Seen& others = main ? city : window;
            const auto pump = [&](auto until) {
                for (int i = 0; i < 5000 && !until(); ++i, Sleep(1)) PumpTimers(cRZCallbackTimer::kWindow);
                return until();
            };
            const auto meanwhile = [&] {
                const int fired = others.fired;
                const auto on = [&] { return others.fired > fired + 3; };
                if (main) for (int i = 0; i < 5000 && !on(); ++i) Sleep(1);
                const bool went = main ? on() : pump(on);
                removed.timer.Stop();
                added.timer.StartOneShot(1, nullptr);
                const bool still = at == 1;
                at = 2;
                assert(went && still);
            };
            stuck.timer.StartOneShot(1, nullptr);
            removed.timer.StartOneShot(1, nullptr);
            if (main) {
                std::thread other([&] { while (!at) Sleep(1); meanwhile(); });
                assert(pump([&] { return added.fired > 0; }));
                other.join();
            } else {
                while (!at) Sleep(1);
                meanwhile();
                assert(pump([&] { return added.fired > 0; }));
            }
            assert(stuck.fired == 1 && added.fired == 1 && removed.fired == 0 && added.onMain == main);
        }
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
// One loop fires the timers of both sides (the mod off): in the order they were added, those that a callback adds not before the next pump, those it
// takes away not at all, and one that answers an interval is armed anew.
void OneLoop() {
    static std::vector<int> order;
    static cRZCallbackTimer timers[6];
    static int numbers[6] = {0, 1, 2, 3, 4, 5};
    for (int i = 0; i < 6; ++i) {
        timers[i].SetSide(i % 2 ? cRZCallbackTimer::kWindow : cRZCallbackTimer::kCity);
        timers[i].SetCallbackFunction([](void* number) {
            const int n = *static_cast<int*>(number);
            order.push_back(n);
            if (n == 1) timers[2].Stop(), timers[5].Stop(), timers[5].StartOneShot(1, nullptr);
        }, &numbers[i]);
    }
    for (const int i : {4, 1, 2, 0, 5, 3}) i == 3 ? timers[i].StartPeriodic(1, nullptr) : timers[i].StartOneShot(1, nullptr);
    linuxapp::PumpTimers();
    assert(order.empty());
    Sleep(3);
    linuxapp::PumpTimers();
    assert(order == std::vector<int>({4, 1, 0, 3}));
    linuxapp::PumpTimers();   // arms the new one
    Sleep(3);
    linuxapp::PumpTimers();
    assert(order == std::vector<int>({4, 1, 0, 3, 3, 5}));
    timers[3].Stop();
    Sleep(3);
    linuxapp::PumpTimers();
    assert(order.size() == 6);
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
    OneLoop();
    Threads();
    std::puts("stub clock ok");
}
