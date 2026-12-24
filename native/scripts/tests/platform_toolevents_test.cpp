// The events for the city view's tools (platform/ToolEvents.h) with a fake simulation: they are handed on in order between two ticks and
// while the simulation is paused, a turn takes them first, and they go with the view. So does the migration's take by name
// (platform/LeftAllowed.h), and a key whose end is the main thread's keeps its place.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include "platform/LeftAllowed.h"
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
            if (event.x == 90 && !OnMainThread()) ToolEventQueue().AwaitMain();   // a key whose shortcut is the main thread's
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

    // the closed list: a name on it passes the thread check, another stops the program
    CHECK(LeftAllowed("tool:network") && LeftAllowed("window:2988bc85") && !LeftAllowed("keys") && !LeftAllowed("window:00000000"));
    const auto passes = [](const char* name) {
        const pid_t child = fork();
        if (child == 0) {
            AssertLeftAllowed(name);
            _exit(0);
        }
        int status = 0;
        return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    };
    CHECK(passes("posted") && !passes("keys"));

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

    // the take by name, at the frame's boundary: a queued answer, then the refused event and the two behind it
    ToolEventQueue().hold = [](const std::function<void()>&) {};   // the dialog is shown here
    {
        const CityReleaseWindow window;
        Push(80);
        CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }));
        Push(81);
        Push(82);
        {
            const CityExclusive left("left:tool:query");
            ToolEventQueue().Ask([&] { return ToolEvents::Answer([&] { fake.seen.push_back(-80); }); });
            fake.Hand();
            CHECK(fake.handled == 57);   // not while the dialog is asked
            ToolEventQueue().ShowAsked();
            fake.Hand();
        }
        CHECK(!OwnsCityLock() && !ToolEventQueue().WaitsForTurn() && ToolEventQueue().Empty());
    }
    CHECK(fake.handled == 60 && (std::vector<int>(fake.seen.end() - 4, fake.seen.end()) == std::vector<int>{-80, 80, 81, 82}));

    // one whose end is the main thread's: those behind wait for it, also in a dialog's pump, and follow it
    fake.refuses = false;
    {
        const CityReleaseWindow window;
        Push(90);
        Push(91);
        Push(92);
        CHECK(Wait([&] { return ToolEventQueue().AwaitsMain(); }));
        Sleep(20);
        CHECK(fake.handled == 61 && !CityLockWanted() && !ToolEventQueue().Empty());
    }
    fake.Hand();
    CHECK(fake.handled == 61 && !ToolEventQueue().WaitsForTurn());
    {
        const CityReleaseWindow window;
        ToolEventQueue().MainDone();
        CHECK(Wait([&] { return fake.handled == 63; }));
    }
    CHECK((std::vector<int>(fake.seen.end() - 3, fake.seen.end()) == std::vector<int>{90, 91, 92}));

    // the city is left with events held so: none of them runs, and the next city's do
    {
        const CityReleaseWindow window;
        Push(90);
        Push(93);
        CHECK(Wait([&] { return ToolEventQueue().AwaitsMain(); }));
        {
            const CityExclusive leaving("leave");   // the view goes with the city, which the main thread has for it
            ToolEventQueue().Drop();
            CHECK(!ToolEventQueue().AwaitsMain() && ToolEventQueue().Empty());
        }
        Push(94);
        CHECK(Wait([&] { return fake.handled == 65; }));
    }
    CHECK((std::vector<int>(fake.seen.end() - 2, fake.seen.end()) == std::vector<int>{90, 94}));

    // the view goes: nothing is handed on, and the tools are not known to take anything
    Push(54);
    ToolEventQueue().Drop();
    { const CityReleaseWindow window; Sleep(20); }
    CHECK(fake.handled == 65 && !CityLockWanted() && ToolEventQueue().State() == ToolState{});

    CityShutdownRelease();
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "all tool events tests passed", failures);
    return failures ? 1 : 0;
}
