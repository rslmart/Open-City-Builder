// The events for the city view's tools (platform/ToolEvents.h) with a fake simulation: they are handed on in order between two ticks and
// while the simulation is paused, a turn takes them first, and they go with the view. So does the migration's take by name
// (platform/LeftAllowed.h), what says that an input is not finished yet (ToolEvents::Unfinished), and the times of input that rest on it
// (app/InputTimes.h).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app/InputTimes.h"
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
    bool openBefore = false;
    bool CanTick() override { return runs; }
    double MsUntilTick() override { return 0; }
    void Hand() {
        ToolEventQueue().Drain([&](const ToolEvent&) { return OnMainThread() || !refuses; }, [&](const ToolEvent& event) {
            CHECK(OwnsCityLock());
            if (event.kind == ToolEventKind::Call) return event.call();
            if (event.kind == ToolEventKind::Command) return ToolEventQueue().Drop();   // one that leaves the city
            seen.push_back(event.x);
            onWorker += !OnMainThread();
            ++handled;
        });
        CHECK(!OnMainThread() || !openBefore || ToolEventQueue().Unfinished());   // not finished while State() is that of before
        ToolEventQueue().Publish({});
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
    setenv("SC4_PERFLOG", "/dev/null", 1);   // before anyone asks: FinishedAt is stamped only with the log on
    MarkMainThread();
    const ToolState state{0xa766c101, 3, true, false, true, false, true, true, true, "tool:drive", "tool:query", "tools", true};
    ToolEventQueue().Publish(state);
    CHECK(ToolEventQueue().State() == state);

    // the closed list: a name on it passes the thread check, another stops the program
    CHECK(!LeftAllowed("tool:network") && !LeftAllowed("window:0992fd36") && !LeftAllowed("window:2988bc85") && !LeftAllowed("keys") && !LeftAllowed("view") && !LeftAllowed("scroll") && LeftAllowed("photo") && !LeftAllowed("command") && !LeftAllowed("window:00000000") && !LeftAllowed("tool:query"));
    CHECK(LeftStays("photo") && !LeftAllowed("focus") && !LeftAllowed("event") && !LeftAllowed("tutorial") && !LeftAllowed("tools") && !LeftStays("scroll"));   // those that stay go by the name alone
    const auto passes = [](const char* name) {
        const pid_t child = fork();
        if (child == 0) {
            AssertLeftAllowed(name);
            _exit(0);
        }
        int status = 0;
        return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    };
    CHECK(passes("photo") && !LeftAllowed("posted") && !passes("scroll"));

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

    // what later input waits for: a button from its send until State() shows what it did; a plain move is nothing to wait for, and a drag's
    // move is none for another move
    Push(54);
    CHECK(!ToolEventQueue().Unfinished());
    ToolEventQueue().Push({ToolEventKind::Move, 54, 0, 0x10});
    CHECK(ToolEventQueue().Unfinished() && !ToolEventQueue().Unfinished(true));
    ToolEventQueue().Push({ToolEventKind::DownL, 55, 0, 0});
    CHECK(ToolEventQueue().Unfinished(true));
    fake.openBefore = true;
    fake.Hand();
    fake.openBefore = false;
    CHECK(!ToolEventQueue().Unfinished());

    // one that the simulation thread does not take waits for a turn, with those behind it, and cuts no tick
    fake.refuses = true;
    {
        const CityReleaseWindow window;
        Push(60);
        CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }) && ToolEventQueue().Unfinished());   // also a move, once refused
        Push(61);
        CHECK(!CityLockWanted() && fake.handled == 56);
    }
    fake.Hand();
    CHECK(fake.handled == 58 && fake.onWorker == 51 && fake.seen.back() == 61 && !ToolEventQueue().WaitsForTurn());

    // a call (the speed, a pause) keeps its place between the events, also behind one that waits for a turn, and hurries that turn
    {
        const CityReleaseWindow window;
        Push(70);
        CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }) && !ToolEventQueue().HurriesTurn());
        ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] { fake.seen.push_back(-70); }});
        Push(71);
        CHECK(ToolEventQueue().HurriesTurn() && fake.handled == 58);
    }
    fake.Hand();
    CHECK((std::vector<int>(fake.seen.end() - 3, fake.seen.end()) == std::vector<int>{70, -70, 71}));

    // the take by name, at the frame's boundary: a queued answer, then the refused event and the two behind it
    {
        const CityReleaseWindow window;
        Push(80);
        CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }));
        Push(81);
        Push(82);
        {
            const CityExclusive left("left:tool:query");
            {   // with the keys of the event that asks, to the answer's end
                const InputKeys keys{5, 1};
                const InputScope event(&keys);
                ToolEventQueue().Ask([&] {
                    CHECK(tInputKeys && tInputKeys->mods == 5);
                    return ToolEvents::Answer([&] {
                        CHECK(tInputKeys && tInputKeys->mods == 5);
                        fake.seen.push_back(-80);
                    });
                });
            }
            fake.Hand();
            CHECK(fake.handled == 60 && ToolEventQueue().Unfinished() && !ToolEventQueue().HurriesTurn());   // not while the dialog is asked, which needs no turn
            ToolEventQueue().ShowAsked();
            CHECK(ToolEventQueue().Unfinished());   // nor until its answer has run
            fake.Hand();
            CHECK(!ToolEventQueue().Unfinished());
        }
        CHECK(!OwnsCityLock() && !ToolEventQueue().WaitsForTurn() && ToolEventQueue().Empty());
    }
    CHECK(fake.handled == 63 && (std::vector<int>(fake.seen.end() - 4, fake.seen.end()) == std::vector<int>{-80, 80, 81, 82}));

    // the city is left with an event's end still the main thread's, a key behind it and a dialog's answer still waiting: none of it runs or is
    // waited for, and the next city's events do
    fake.refuses = false;
    {
        const CityReleaseWindow window;
        ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] { ToolEventQueue().AwaitMain([&] { fake.seen.push_back(-94); }, "photo"); }});
        CHECK(Wait([&] { return ToolEventQueue().AwaitsMain(); }) && std::string(ToolEventQueue().AwaitsMain()) == "photo" && ToolEventQueue().Unfinished() && ToolEventQueue().HurriesTurn());
        ToolEventQueue().Push({.kind = ToolEventKind::KeyDown, .x = 93, .id = 0x51});
        {
            const CityExclusive leaving("leave");   // the view goes with the city, which the main thread has for it
            ToolEventQueue().Ask([&] { return ToolEvents::Answer([&] { fake.seen.push_back(-93); }); });
            ToolEventQueue().ShowAsked();
            // the player closes the game under the first of two dialogs: the second is not shown, and goes with the city
            int shown = 0;
            for (int i = 0; i < 2; ++i) ToolEventQueue().Ask([&] { ++shown; ToolEventQueue().quit = true; return ToolEvents::Answer(); });
            ToolEventQueue().ShowAsked();
            CHECK(shown == 1 && platform::CityLockData().asking && !ToolEventQueue().Asks());
            ToolEventQueue().quit = false;
            ToolEventQueue().Drop();
            CHECK(!platform::CityLockData().asking);
            CHECK(!ToolEventQueue().AwaitsMain() && ToolEventQueue().Empty() && !ToolEventQueue().Unfinished());
        }
        Push(94);
        CHECK(Wait([&] { return fake.handled == 64; }));
    }
    CHECK(fake.seen.back() == 94);

    // an event that itself leaves the city (a shortcut) is not finished twice, nor is one handled just before it
    Push(95);
    ToolEventQueue().Push({.kind = ToolEventKind::KeyDown, .x = 95, .id = 0x51});
    ToolEventQueue().Push({.kind = ToolEventKind::Command, .id = 1});
    fake.Hand();
    CHECK(!ToolEventQueue().Unfinished());

    // the times of input (app/InputTimes.h): from arrival to finished, by the real queue's word. A line for those over one frame (16 ms here)
    {
        using native::InputTimes;
        InputTimes times;
        const auto look = [&](double now, bool dialog = false) { return times.Look(ToolEventQueue(), dialog, now, 16); };
        const double base = 1e9;   // later than any publish: what is handled on the spot ends at the look
        times.Kept("tools", base - 1);   // before this one arrived: not what it waited for
        times.Taken(InputTimes::Key, "Q down", base, base + 1);
        CHECK(look(base + 30) == std::vector<std::string>{"input key Q down ms=30.0 line=1.0 for=-"});
        times.Taken(InputTimes::Key, "Q down", base, base + 1);
        CHECK(look(base + 10).empty());   // under a frame: counted, no line
        times.Kept("earlier", base + 5);
        times.Taken(InputTimes::Key, "Q up", base, base + 20);
        CHECK(look(base + 50) == std::vector<std::string>{"input key Q up ms=50.0 line=20.0 for=earlier"});
        // one that went to the queue ends when what it did is published, not when the main thread looks
        double arrived = PerfNowMs();
        times.Taken(InputTimes::Click, "left down", arrived, arrived);
        ToolEventQueue().Push({ToolEventKind::DownL, 96, 0, 0});
        CHECK(look(PerfNowMs()).empty());
        fake.Hand();
        Sleep(40);
        CHECK(look(PerfNowMs()).empty());
        // one that the simulation thread does not take: it waited for what refused it
        fake.refuses = true;
        {
            const CityReleaseWindow window;
            arrived = PerfNowMs();
            times.Taken(InputTimes::Click, "left up", arrived, arrived);
            ToolEventQueue().Push({ToolEventKind::UpL, 97, 0, 0});
            CHECK(Wait([&] { return ToolEventQueue().WaitsForTurn(); }));
        }
        ToolEventQueue().Refused("tool:drive");
        CHECK(look(PerfNowMs()).empty());
        Sleep(40);
        fake.Hand();
        fake.refuses = false;
        std::vector<std::string> lines = look(PerfNowMs());
        CHECK(lines.size() == 1 && lines[0].find("input click left up ms=") == 0 && lines[0].find(" for=tool:drive") != std::string::npos);
        // a handler's dialog is all that the player waits for: the event ends there, whatever is still open
        times.Taken(InputTimes::Click, "right down", base, base);
        ToolEventQueue().Push({ToolEventKind::DownL, 98, 0, 0});
        CHECK(look(base + 30).empty() && look(base + 30, true).size() == 1);
        fake.Hand();
        CHECK(InputTimes().Summary().empty());
        InputTimes many;
        for (int ms = 100; ms > 0; --ms) {
            many.Taken(InputTimes::Wheel, "up", base, base);
            many.Look(ToolEventQueue(), false, base + ms, 1000);
        }
        lines = many.Summary();
        CHECK(lines.size() == InputTimes::kKinds && lines[0] == "input summary click n=0 median=0.0 p90=0.0 p99=0.0 max=0.0");
        CHECK(lines.size() > 2 && lines[2] == "input summary wheel n=100 median=50.0 p90=90.0 p99=99.0 max=100.0");
    }

    // a save makes the calls that wait, and nothing else: what an event left for this thread, a menu's list and what a call asks the player come
    // after it, the question first. And with the city in hand no call overtakes what an event left
    {
        ToolEvents& queue = ToolEventQueue();
        std::vector<int> order;
        const auto note = [&order](int what) { return [&order, what] { order.push_back(what); }; };
        {
            const CityReleaseWindow window;
            queue.Push({.kind = ToolEventKind::Call, .call = [&] { queue.AwaitMain(note(3), "photo"); }});
            CHECK(Wait([&] { return queue.AwaitsMain(); }));
        }
        CHECK(queue.Empty() && !CityCallsAtOnce());
        queue.Push({.kind = ToolEventKind::Call, .call = note(4), .stays = true});
        queue.Push({.kind = ToolEventKind::Call, .call = [&] {
            order.push_back(0);
            AskInTurn([&] { order.push_back(1); return 2; }, [&](int answer) { order.push_back(answer); });
        }});
        FinishCityCalls();
        CHECK(order == std::vector<int>{0} && queue.AwaitsMain() && queue.Asks() && queue.Unfinished());
        FinishToolEvents();   // a change of the tools
        CHECK((order == std::vector<int>{0, 1, 2, 3, 4}) && queue.Empty() && !queue.Asks() && !queue.Unfinished() && CityCallsAtOnce());
    }

    // the view goes: nothing is handed on, and the tools are not known to take anything
    Push(54);
    ToolEventQueue().Drop();
    { const CityReleaseWindow window; Sleep(20); }
    CHECK(fake.handled == 69 && !CityLockWanted() && ToolEventQueue().State() == ToolState{});

    CityShutdownRelease();
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "all tool events tests passed", failures);
    return failures ? 1 : 0;
}
