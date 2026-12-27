// The events for the city view's tools (platform/ToolEvents.h) with a fake simulation: they are handed on in order between two ticks and
// while the simulation is paused, a named take makes them first, also in the middle of the line, and they go with the view. The names of
// platform/CityNames.h, what says that an input is not finished yet (ToolEvents::Unfinished), and the times of input that rest on it
// (app/InputTimes.h).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <type_traits>
#include <vector>

#include <stdlib.h>

#include "app/InputTimes.h"
#include "platform/ToolEvents.h"
#include "city_owner.h"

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

template <std::size_t N> struct Text {
    char s[N];
    consteval Text(const char (&text)[N]) { std::copy_n(text, N, s); }
};
template <Text name> concept OnTheList = requires { typename std::bool_constant<static_cast<bool>(CityName(name.s))>; };
// The closed list: another name has no value, so CityExclusive("another") does not compile. None of those by which the main thread once took a turn is on it.
static_assert(OnTheList<"photo"> && OnTheList<"save"> && OnTheList<"picture"> && !OnTheList<"">);
static_assert(!OnTheList<"left:photo"> && !OnTheList<"tool:query"> && !OnTheList<"window:0992fd36"> && !OnTheList<"tutorial"> && !OnTheList<"focus"> && !OnTheList<"keys">);
static_assert(!CityName() && CityName("photo") && CityName("photo") == "photo" && !(CityName("photo") == "save"));

struct Fake final : CityWorkerHooks {
    std::vector<int> seen;   // with the city lock
    std::atomic<int> handled{0}, onWorker{0}, ticks{0}, cut{0};
    std::atomic<bool> runs{false};
    bool openBefore = false;
    bool CanTick() override { return runs; }
    double MsUntilTick() override { return 0; }
    void Hand() {
        ToolEventQueue().Drain([&](const ToolEvent& event) {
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
            if (CityLockWanted()) {
                const bool none = ToolEventQueue().Empty();
                FinishToolEvents();   // a step's: it makes nothing
                CHECK(ToolEventQueue().Empty() == none);
                ++cut;
                break;
            }
        return 0;
    }
};
void Push(int x) { ToolEventQueue().Push({ToolEventKind::Move, x, 0, 0}); }
}  // namespace

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);   // before anyone asks: FinishedAt is stamped only with the log on
    MarkMainThread();
    const ToolState state{0xa766c101, 3, true, false, true, false};
    ToolEventQueue().Publish(state);
    CHECK(ToolEventQueue().State() == state);

    Fake fake;
    CityStartWorker(SimThreadMode::Normal, &fake);
    {   // paused: the simulation thread wakes for them, the main thread's take is not needed
        const WithoutCity window;
        for (int x = 1; x <= 50; ++x) Push(x);
        CHECK(Wait([&] { return fake.handled == 50; }) && fake.onWorker == 50 && fake.ticks == 0);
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

    // a named take begins with those that wait: here the main thread has the city before the simulation thread could take them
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

    // input stays in the order in which it was made, also with something in the middle that needs a named take (a shortcut, by AwaitMain): the
    // simulation thread makes what is before it and nothing behind it, a call included; the main thread with the city makes the rest
    ToolEvents& line = ToolEventQueue();
    const auto leaves = [&](int what) {
        line.Push({.kind = ToolEventKind::Call, .call = [&fake, &line, what] { line.AwaitMain([&fake, what] { fake.seen.push_back(what); }, "photo"); }});
        CHECK(Wait([&] { return line.AwaitsMain() == "photo"; }));
    };
    {
        const WithoutCity window;
        Push(60);
        leaves(-60);
        Push(61);
        line.Push({.kind = ToolEventKind::Call, .call = [&] { fake.seen.push_back(-70); }});
        Push(71);
        CHECK(Wait([] { return !CityLockWanted(); }) && line.Unfinished());   // they cut no tick
        CHECK(fake.handled == 57 && fake.onWorker == 52);
    }
    fake.Hand();
    CHECK(fake.handled == 59 && fake.onWorker == 52 && !line.AwaitsMain());
    CHECK((std::vector<int>(fake.seen.end() - 5, fake.seen.end()) == std::vector<int>{60, -60, 61, -70, 71}));

    // a question that was asked meanwhile, and its answer, come before that step
    {
        const WithoutCity window;
        leaves(80);
        Push(81);
        Push(82);
        {
            const CityExclusive photo("photo");
            {   // with the keys of the event that asks, to the answer's end
                const InputKeys keys{5, 1};
                const InputScope event(&keys);
                line.Ask([&] {
                    CHECK(tInputKeys && tInputKeys->mods == 5);
                    return ToolEvents::Answer([&] {
                        CHECK(tInputKeys && tInputKeys->mods == 5);
                        fake.seen.push_back(-80);
                    });
                });
            }
            fake.Hand();
            CHECK(fake.handled == 59 && line.Unfinished());   // not while the dialog is asked
            line.ShowAsked();
            CHECK(line.Unfinished());   // nor until its answer has run
            fake.Hand();
            CHECK(!line.Unfinished());
        }
        CHECK(!OwnsCityLock() && line.Empty());
    }
    CHECK(fake.handled == 61 && (std::vector<int>(fake.seen.end() - 4, fake.seen.end()) == std::vector<int>{-80, 80, 81, 82}));

    // the city is left with an event's end still the main thread's, a key behind it and a dialog's answer still waiting: none of it runs or is
    // waited for, and the next city's events do
    {
        const WithoutCity window;
        leaves(-94);
        CHECK(ToolEventQueue().Unfinished());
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
        CHECK(Wait([&] { return fake.handled == 62; }));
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
        const std::vector<std::string> lines = many.Summary();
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
            const WithoutCity window;
            queue.Push({.kind = ToolEventKind::Call, .call = [&] { queue.AwaitMain(note(3), "photo"); }});
            CHECK(Wait([&] { return static_cast<bool>(queue.AwaitsMain()); }));
        }
        CHECK(queue.Empty() && !CityCallsAtOnce());
        queue.Push({.kind = ToolEventKind::Call, .call = note(4), .stays = true});
        queue.Push({.kind = ToolEventKind::Call, .call = [&] {
            order.push_back(0);
            AskPlayer([&] { order.push_back(1); return 2; }, [&](int answer) { order.push_back(answer); });
        }});
        FinishCityCalls();
        CHECK(order == std::vector<int>{0} && queue.AwaitsMain() && queue.Asks() && queue.Unfinished());
        FinishToolEvents();   // a change of the tools
        CHECK((order == std::vector<int>{0, 1, 2, 3, 4}) && queue.Empty() && !queue.Asks() && !queue.Unfinished() && CityCallsAtOnce());

        // a save's call opens a dialog, whose pump shows what waits: a window command is made there, not asked for again
        queue.Push({.kind = ToolEventKind::Call, .call = [&] {
            AskPlayer([&] { CHECK(!ToolReplies::Wait()); return 0; });
            queue.ShowAsked();
            CHECK(ToolReplies::Wait());
        }});
        FinishCityCalls();
        CHECK(!queue.Asks());
        FinishToolEvents();
    }

    {   // What was drawn near a mouse event is known while that one is handled, and to none that is handled within it or behind it.
        std::vector<std::size_t> drawn;
        const auto look = [&] { drawn.push_back(ToolEventQueue().Drawn() ? ToolEventQueue().Drawn()->size() : 0); };
        ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] { look(), fake.Hand(), look(); }, .drawn = std::vector<scene::MovingPlace>(3)});
        for (int i = 0; i < 2; ++i) ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = look});
        fake.Hand(), look();
        CHECK((drawn == std::vector<std::size_t>{3, 0, 0, 3, 0}));
    }

    {   // the main thread is put aside just as it asks whether an event is to go: the simulation goes on with those before it, and leaves the
        // view that the event is made on. No other is changed while the event waits.
        int views = 0;
        std::atomic<bool> before{false};
        const auto change = [&] { line.WhileNoMouseWaits([&] { ++views; }); };
        {
            const WithoutCity window;
            line.Push({.kind = ToolEventKind::Call, .call = [&] { before = true; }});
            CHECK(!line.Push({ToolEventKind::Move, 1, 0, 0}, [&] { CHECK(Wait([&] { return before.load(); })); change(); return false; }));
        }
        CHECK(views == 0);
        change();
        CHECK(views == 1);
        Push(97);
        change();
        CHECK(views == 1);
        fake.Hand();
        change();
        CHECK(views == 2 && fake.seen.back() == 97);
        // the simulation is put aside in the middle of a change: the event goes, whatever is seen, and what is sent keeps its order
        std::atomic<bool> stands{false}, sent{false};
        {
            const WithoutCity window;
            line.Push({.kind = ToolEventKind::Call, .call = [&] {
                line.WhileNoMouseWaits([&] {
                    stands = true;
                    CHECK(Wait([&] { return sent.load(); }));
                    ++views;
                });
            }});
            CHECK(Wait([&] { return stands.load(); }));
            for (int x = 1000; x < 1100; ++x) CHECK(line.Push({ToolEventKind::DownL, x, 0, 0}, [] { CHECK(false); return false; }));
            CHECK(!line.Empty() && line.Unfinished(true));
            sent = true;
            CHECK(Wait([&] { return !line.Unfinished(); }) && line.Empty());
        }
        CHECK(views == 3);
        for (int x = 0; x < 100; ++x) CHECK(fake.seen[fake.seen.size() - 100 + static_cast<std::size_t>(x)] == 1000 + x);
    }
    {   // of a mouse that rests while the view moves only the last behind the first is handed on
        for (int x = 1; x < 5; ++x) line.Push({.x = x, .mods = 0x10, .resting = true});
        Push(5);
        fake.Hand();
        CHECK((std::vector<int>(fake.seen.end() - 3, fake.seen.end()) == std::vector<int>{1, 4, 5}) && !line.Unfinished() && line.Empty());
    }

    // the view goes: nothing is handed on, and the tools are not known to take anything
    const int handled = fake.handled;
    Push(54);
    ToolEventQueue().pointerX = 300, ToolEventQueue().pointerY = 200;
    ToolEventQueue().Drop();
    CHECK(ToolEventQueue().pointerX == 0 && ToolEventQueue().pointerY == 0);   // nor where the mouse was over it
    { const WithoutCity window; Sleep(20); }
    CHECK(fake.handled == handled && !CityLockWanted() && ToolEventQueue().State() == ToolState{});

    CityShutdownRelease();
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "all tool events tests passed", failures);
    return failures ? 1 : 0;
}
