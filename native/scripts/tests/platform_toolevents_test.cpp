// The events for the city view's tools (platform/ToolEvents.h) with a fake simulation: they are handed on in order between two ticks and
// while the simulation is paused, a turn takes them first, and they go with the view.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "platform/ToolEvents.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
void Sleep(double ms) { std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms)); }
template <class Until>
bool Wait(Until&& until) {
    for (const double limit = PerfNowMs() + 5000; !until() && PerfNowMs() < limit;) Sleep(0.5);
    return until();
}

struct Fake final : CityWorkerHooks {
    std::vector<int> seen;   // with the city lock
    std::atomic<int> handled{0}, onWorker{0}, ticks{0}, cut{0};
    std::atomic<bool> runs{false};
    std::atomic<bool> refuses{false};
    bool CanTick() override { return runs; }
    double MsUntilTick() override { return 0; }
    void Hand() {
        ToolEventQueue().Drain([&](const ToolEvent&) { return OnMainThread() || !refuses; }, [&](const ToolEvent& event) {
            CHECK(OwnsCityLock());
            if (event.kind == ToolEventKind::Call) return event.call();
            seen.push_back(event.x);
            onWorker += !OnMainThread();
            ++handled;
        });
    }
    void HandleToolEvents() override { Hand(); }
    std::uint32_t Tick(std::uint32_t) override {
        ++ticks;
        for (const double end = PerfNowMs() + 400; PerfNowMs() < end; Sleep(0.2))
            if (CityLockWanted()) { ++cut; break; }
        return 0;
    }
};
void Push(int x) { ToolEventQueue().Push({ToolEventKind::Move, x, 0, 0}); }
}  // namespace

int main() {
    MarkMainThread();
    const ToolState state{0xa766c101, 3, true, false, true, false, true};
    ToolEventQueue().Publish(state);
    CHECK(ToolEventQueue().State() == state);

    Fake fake;
    CityStartWorker(SimThreadMode::Normal, &fake);
    {   // paused: the simulation thread wakes for them, no turn is asked for
        const CityReleaseWindow window;
        for (int x = 1; x <= 50; ++x) Push(x);
        CHECK(Wait([&] { return fake.handled == 50; }) && fake.onWorker == 50 && fake.ticks == 0 && CityLockData().asked == 0);
        // a tick that runs ends for one, and the next begins after it
        fake.runs = true;
        citylock::Wake(CityLockData());
        CHECK(Wait([&] { return fake.ticks > 0; }));
        Push(51);
        CHECK(Wait([&] { return fake.handled == 51 && fake.ticks > 1; }) && fake.cut == 1);
        fake.runs = false;
    }
    const ToolEvents::Waits waits = ToolEventQueue().TakeWaits();
    CHECK(waits.count == 51 && waits.longestMs > 0 && waits.longestMs < 5000 && ToolEventQueue().TakeWaits().count == 0);
    for (int x = 1; x <= 51; ++x) CHECK(fake.seen[static_cast<std::size_t>(x - 1)] == x);

    // a turn begins with those that wait: here the main thread has the city before the simulation thread could take them
    Push(52);
    Push(53);
    CHECK(CityLockWanted());
    fake.Hand();
    fake.seen.push_back(-1);   // the click behind them
    CHECK(fake.onWorker == 51 && !CityLockWanted());
    CHECK((std::vector<int>(fake.seen.begin() + 51, fake.seen.end()) == std::vector<int>{52, 53, -1}));

    // one that the simulation thread does not take waits for a turn, with those behind it, and cuts no tick
    fake.refuses = true;
    {
        const CityReleaseWindow window;
        Push(60);
        CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }));
        Push(61);
        CHECK(!CityLockWanted() && fake.handled == 53);
    }
    fake.Hand();
    CHECK(fake.handled == 55 && fake.onWorker == 51 && fake.seen.back() == 61 && !ToolEventQueue().WaitsForTurn());

    // a call (the speed, a pause) keeps its place between the events, also behind one that waits for a turn, and hurries that turn
    {
        const CityReleaseWindow window;
        Push(70);
        CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }) && !ToolEventQueue().HurriesTurn());
        ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] { fake.seen.push_back(-70); }});
        Push(71);
        CHECK(ToolEventQueue().HurriesTurn() && fake.handled == 55);
    }
    fake.Hand();
    CHECK((std::vector<int>(fake.seen.end() - 3, fake.seen.end()) == std::vector<int>{70, -70, 71}));

    // the view goes: nothing is handed on, and the tools are not known to take anything
    Push(54);
    ToolEventQueue().Drop();
    { const CityReleaseWindow window; Sleep(20); }
    CHECK(fake.handled == 57 && !CityLockWanted() && ToolEventQueue().State() == ToolState{});

    CityShutdownRelease();
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "all tool events tests passed", failures);
    return failures ? 1 : 0;
}
