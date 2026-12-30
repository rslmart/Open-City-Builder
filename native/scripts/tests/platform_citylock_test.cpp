// The city lock (platform/CityLock.h) with a fake simulator: rule H (a tick ends when the main thread asks), the turnstile, the
// steps and their pace, park, the day wait, quit (worker asleep, after a cut tick, parked, from a thread without the city), lockstep
// (one tick per request, the counted clock handed over, refused when parked), the one way to have the whole city with the
// simulation stopped (CityExclusive), a test script's ways with the thread (app/ScriptView.h), the state without a city and a load's hand-over, the
// worker hidden for a tutorial city and the owner checks. A panel's calls to the city (platform/ToolEvents.h, CityCall and
// CityRefresh): at once with the city, else made by the simulation thread and answered on the main one, in the order they were made,
// and a token that is cancelled or gone.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "app/ScriptView.h"
#include "platform/CityDialog.h"
#include "platform/CityLock.h"
#include "platform/CrtRand.h"
#include "platform/ToolEvents.h"
#include "city_owner.h"
#include "city_stops.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
double Now() { return PerfNowMs(); }
void Sleep(double ms) { std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms)); }

struct Fake final : CityWorkerHooks {
    std::atomic<bool> can{true}, once{false};   // once: the next tick closes the gate behind it
    std::atomic<double> untilMs{0.0};
    std::atomic<double> tickMs{0.0};
    std::atomic<std::uint32_t> days{0};
    std::atomic<int> ticks{0}, cutByWanted{0}, startedWanted{0}, ownedInTick{0}, clockInTick{0};
    std::atomic<std::uint32_t> lastNumber{0};
    std::atomic<bool> busy{false};   // a tick has begun; read and written relaxed: it tells the thread sanitizer nothing about the order
    std::atomic<int> drawn{-1};   // a random draw made in the tick (the shared rand state)
    bool CanTick() override { return can; }
    double MsUntilTick() override { return untilMs; }
    std::atomic<int> steps{0}, ticksBeforeStep{-1}, stepsTickWindows{0};
    std::atomic<double> stepMs{0.0};
    std::atomic<bool> pauses{false};
    std::atomic<bool> behind{false};
    bool Behind() override { return behind; }
    std::atomic<int> work{0}, works{0}, worksAfterTick{0};   // pieces left, pieces made (by the owner), ticks among them
    std::atomic<bool> holds{false}, refuses{false};   // refuses: the next step leaves what was asked for to a later one
    std::atomic<double> dueAt{-1.0};   // one piece that the clock brings
    double MsUntilWork() override { return dueAt < 0.0 ? -1.0 : std::max(dueAt - Now(), 0.0); }
    bool HasWork() override { return work > 0 || (dueAt >= 0.0 && Now() >= dueAt); }
    void Work() override {
        if (dueAt >= 0.0 && Now() >= dueAt) {
            dueAt = -1.0;
            ++work;
        }
        if (OwnsCityLock()) ++works;
        if (ticks > 0) ++worksAfterTick;
        const double end = Now() + 2;
        while (Now() < end && !CityLockWanted()) Sleep(0.2);
        --work;
    }
    bool HoldsSteps() override { return holds; }
    std::atomic<int> turnsEnded{0};
    void EndPart() override { if (OwnsCityLock()) ++turnsEnded; }
    void Step() override {
        if (OwnsCityLock()) ++steps;
        if (TickHasCity()) ++stepsTickWindows;
        if (pauses) can = false;   // an effect that the step starts pauses the simulation
        int none = -1;
        ticksBeforeStep.compare_exchange_strong(none, ticks);
        if (stepMs > 0.0) Sleep(stepMs);
        if (refuses.exchange(false)) CityLockData().pace.left = true, AskCityStep(true);
    }
    std::atomic<int> events{0};
    void HandleToolEvents() override {
        ToolEventQueue().Drain([this](const ToolEvent& event) {
            if (event.call) event.call();   // a panel's
            else ++events;
        });
    }
    std::uint32_t Tick(std::uint32_t number) override {
        ++ticks;
        busy.store(true, std::memory_order_relaxed);
        if (once) can = false;
        lastNumber = number;
        if (OwnsCityLock()) ++ownedInTick;
        if (FixedStepState().owner.load() == std::this_thread::get_id()) ++clockInTick;
        if (CityLockWanted()) ++startedWanted;
        drawn = CrtRand();
        const double end = Now() + tickMs;
        while (Now() < end) {   // the budget checks: the tick ends at the first one that sees the main thread waiting
            if (CityLockWanted()) { ++cutByWanted; break; }
            Sleep(0.2);
        }
        return days;
    }
};

void Reset() {   // after CityShutdownRelease: a fresh lock for the next mode
    CityLockState& s = CityLockData();
    s.quit = false;
    s.parkDepth = 0;
    s.lockstepRequests = s.lockstepDone = s.days = 0;
    s.mode = SimThreadMode::Off;
    s.hooks = nullptr;
}
}  // namespace

int main() {
    MarkMainThread();
    CityLockState& s = CityLockData();

    // eligibility: the Vulkan row keeps the serial path, the GL row gets normal mode; fixed step only with the lockstep switch
    CHECK(SimThreadModeFor(true, false, false, false) == SimThreadMode::Off);
    CHECK(SimThreadModeFor(true, false, false, true) == SimThreadMode::Normal);
    CHECK(SimThreadModeFor(false, false, false, true) == SimThreadMode::Off);
    CHECK(SimThreadModeFor(true, true, false, true) == SimThreadMode::Off);
    CHECK(SimThreadModeFor(true, true, true, true) == SimThreadMode::Lockstep);
    CHECK(SimThreadModeFor(true, true, true, false) == SimThreadMode::Off);

    // a take by no name stops a thread-check build, and so does an ordinary frame that has the city outside of a take that ends in it
    const auto stops = [](const char* why, auto body) { const std::string said = Beside(body); return said.starts_with("thread check: ") && said.find(why) != std::string::npos; };
    const auto frame = [](auto body) {
        const CityFrameCheck check(true);
        body();
        check.Ends();
    };
    CHECK(stops("took the city by no name", [] { citylock::AcquireMain(CityLockData()); }));
    CHECK(stops("an ordinary frame had the city", [frame] { const CityExclusive whole("save"); frame([] {}); }));
    CHECK(Beside([frame] { frame([] { const CityExclusive whole("save"); }); }).empty());
    // ... and one that takes a small lock which is not on the list; with the city, and between two frames, it may
    CHECK(stops("takes the lock \"msg\"", [frame] { frame([] { CountedMutex<std::mutex, CountedLockId::Messages>().lock(); }); }));
    CHECK(Beside([frame] {
        frame([] { CountedMutex<std::mutex, CountedLockId::Resources>().lock(); });
        frame([] { const CityExclusive whole("save"); CountedMutex<std::mutex, CountedLockId::Messages>().lock(); });
        CountedMutex<std::mutex, CountedLockId::Messages>().lock();
    }).empty());
    // ... of some it is one side alone that may: the other one looks up without them
    const auto inStep = [](auto body) { std::thread([&] { tWaitsForNone = true; body(); }).join(); };
    CHECK(Beside([=] {
        frame([] { CountedMutex<std::mutex, CountedLockId::Fonts>().lock(); });
        inStep([] { CountedMutex<std::mutex, CountedLockId::Com>().lock(), CountedMutex<std::mutex, CountedLockId::Sounds>().lock(), CountedMutex<std::mutex, CountedLockId::Listeners>().lock(); });
    }).empty());
    CHECK(stops("takes the lock \"com\"", [frame] { frame([] { CountedMutex<std::mutex, CountedLockId::Com>().lock(); }); }));
    CHECK(stops("takes the lock \"sounds\"", [frame] { frame([] { CountedMutex<std::mutex, CountedLockId::Sounds>().lock(); }); }));
    CHECK(stops("takes the lock \"fonts\"", [inStep] { inStep([] { CountedMutex<std::mutex, CountedLockId::Fonts>().lock(); }); }));
    CHECK(stops("takes the lock \"images\"", [inStep] { inStep([] { CountedMutex<std::mutex, CountedLockId::Images>().lock(); }); }));
    CHECK(stops("takes the lock \"services\"", [inStep] { inStep([] { CountedMutex<std::mutex, CountedLockId::Services>().lock(); }); }));

    // the pace, on a counted clock: ticks of 15 ms and steps that cost what is given. While the simulation is behind, the steps get 30 % of the
    // time, but there are 10 a second at least (as long as that leaves the ticks half) and 30 at most; when it is not, 30
    const auto run = [](double step, bool behind) {
        struct { double steps, ticks; } a{0, 0};
        CityPace pace;
        double at = 0;
        while (at < 60000) {
            if (at >= pace.Next()) {
                pace.StepOver(at, at + step, behind);
                at += step;
                ++a.steps;
            } else {
                const double ms = behind ? 15 : 1;
                at += ms;
                a.ticks += ms;
            }
        }
        a.steps /= at / 1000;
        a.ticks /= at;
        return a;
    };
    {
        const auto cheap = run(3, true), middle = run(12, true), dear = run(25, true), dearest = run(45, true), over = run(100, true), idle = run(25, false);
        CHECK(cheap.steps > 28 && cheap.steps < 30.5 && cheap.ticks > 0.85);
        CHECK(middle.steps > 22 && middle.steps < 26 && middle.ticks > 0.68 && middle.ticks < 0.76);
        CHECK(dear.steps > 11 && dear.steps < 12.5 && dear.ticks > 0.68);
        CHECK(dearest.steps > 9.5 && dearest.steps < 10.5);   // never fewer, up to a cost of 50 ms
        CHECK(over.ticks > 0.49 && over.steps > 4.5);         // a dearer one leaves the ticks half of the time
        CHECK(idle.steps > 28 && idle.steps < 30.5);
    }
    {   // a press brings the next step at the shortest, once; and so it is for all once the simulation has caught up
        CityPace pace;
        pace.StepOver(10, 40, true);
        CHECK(pace.Next() == 110);
        pace.pressed = true;
        CHECK(pace.Next() == 10 + kStepMs);
        pace.StepOver(50, 80, true);
        CHECK(!pace.pressed && pace.Next() > 140);
        pace.behind = false;
        CHECK(pace.Next() < 50 + kStepMs + 0.01);
        pace.StepOver(100, 150, true);
        CHECK(pace.slow);
        pace.StepOver(200, 230, true);
        CHECK(!pace.slow);
        // a dear step that could not show its view: the one that shows it does not wait, and the pause after that is by its own cost
        pace.StepOver(1000, 1500, true, true);
        CHECK(pace.Next() == 1000 + kStepMs);
        pace.StepOver(1550, 1580, true);
        CHECK(pace.Next() == 1650);
        pace.StepOver(2000, 2500, true);
        CHECK(pace.Next() == 3000);
    }

    // no worker: windows do nothing, the main thread owns the city, nothing is wanted
    {
        WithoutCity window;
        CHECK(!window.Open() && OwnsCityLock() && !CityLockWanted() && TickHasCity() && !CityRunsAlone());
    }
    CityShutdownRelease();   // no worker: nothing
    CHECK(!CityLockstepTick(1, true));
    {   // the mod off: a panel's call is made and shown inside the call, a refresh as well
        CityToken token;
        int step = 0, worked = 0, shown = 0;
        const auto work = [&] { return worked = ++step; };
        const auto show = [&](int n) { shown = ++step; CHECK(n == worked); };
        CHECK(CityCallsAtOnce());
        CityCall(token, work, show);
        CHECK(worked == 1 && shown == 2);
        CityRefresh(token, work, show);
        CityRefresh(token, work, show);
        CHECK(worked == 5 && shown == 6 && CityCallsWaited().count == 0);
    }
    {   // no worker (the mod off): a script's verbs run no frame of their own and move nothing; its input is just run
        int ran = 0;
        const auto never = [] { CHECK(false); };
        CHECK(!native::MoveScriptView({never, [] { return true; }, never, never, [] { return false; }}, 3));
        native::PlayScriptInput(never, [] { return true; }, [&] { ++ran; });
        CHECK(ran == 1);
        int seen = 0;   // ... and its wait for models asks the loader before each frame, with none added
        CHECK(native::WaitForModels([&] { ++seen; }, [&] { return seen == 2; }, 10) == 2 && seen == 2);
    }

    // ---- normal mode ----
    Fake fake;
    fake.can = false;
    CityStartWorker(SimThreadMode::Normal, &fake);
    CHECK(CityWorkerExists() && OwnsCityLock());
    // a gate closed: released, the worker only looks and sleeps
    { WithoutCity window; CHECK(window.Open() && !OwnsCityLock()); Sleep(20); }
    CHECK(fake.ticks == 0 && OwnsCityLock());
    fake.can = true;
    CHECK(CityRunsAlone() && CityStepsNow() && !TickHasCity());   // whoever has it: a window's tick leaves the city to the steps
    // park: a worker that gets the lock while parked makes no tick and no step
    {
        const ParkScope park;
        const int steps = fake.steps;
        CHECK(CityRunsAlone() && !CityStepsNow());
        Sleep(50);   // a step is due
        { WithoutCity window; CHECK(window.Open()); Sleep(60); }
        CHECK(fake.ticks == 0 && fake.steps == steps);
    }
    // else the worker ticks, owning the lock; back-to-back while work is due
    fake.tickMs = 2.0;
    { WithoutCity window; Sleep(30); }
    CHECK(fake.ticks >= 2 && fake.ownedInTick == fake.ticks);
    // rule H: taking the city back cuts a long tick at its next check; the main thread waits for that, not for the tick's budget
    fake.tickMs = 400.0;
    fake.cutByWanted = 0;
    s.mainWaitMs = 0;
    { WithoutCity window; Sleep(20); }
    CHECK(fake.cutByWanted >= 1 && s.mainWaitMs < 300.0);
    // the turnstile: over many windows, at most one tick starts while the main thread is already waiting (one that took the
    // lock in the gap before the main thread reached the turnstile); a tick never runs to its budget against a waiting main thread
    // (on a busy machine that gap can now and then be long enough for several)
    fake.tickMs = 3.0;
    const int windows = 50;
    int crowded = 0;
    for (int i = 0; i < windows; ++i) {
        const int before = fake.startedWanted;
        { WithoutCity window; Sleep(1); }
        crowded += fake.startedWanted > before + 1;
    }
    CHECK(crowded <= windows / 5);
    // the day wait (R3): returns once the worker passed a day, well before its limit
    fake.tickMs = 1.0;
    fake.days = 1;
    {
        WithoutCity window;
        const double began = Now();
        CityWaitForDay(CityDays(), 5000);
        CHECK(Now() - began < 2500);
    }
    // a day the worker passes right after the release, before the wait starts, still ends the wait at once
    {
        const std::uint64_t daysBefore = CityDays();
        fake.once = true;                           // one tick, one day, then no more
        fake.tickMs = 200.0;
        const int ticks0 = fake.ticks;
        WithoutCity window;
        const double limit = Now() + 5000;
        {   // the count is held up: the worker keeps the city lock until its day is counted, or the day would fall to a later window
            const std::lock_guard lock(s.progressMutex);
            while (fake.ticks == ticks0 && Now() < limit) Sleep(0.5);
            Sleep(300);
            const bool free = s.city.try_lock();
            if (free) s.city.unlock();
            CHECK(!free && s.days == daysBefore);
        }
        while (CityDays() == daysBefore && Now() < limit) Sleep(0.5);
        CHECK(CityDays() == daysBefore + 1);
        const double began = Now();
        CityWaitForDay(daysBefore, 3000);
        CHECK(Now() - began < 1500);
    }
    fake.once = false;
    fake.can = true;
    fake.days = 0;
    // the cadence: a positive wait makes the worker sleep (a wake re-reads the gates)
    fake.untilMs = 1e6;
    const int before = fake.ticks;
    { WithoutCity window; Sleep(20); }
    CHECK(fake.ticks == before);
    fake.untilMs = 0.0;
    CHECK(TakeCityFrameStats().ticks > 0 && TakeCityFrameStats().ticks == 0);
    // the frame line's holds: a release in the middle of a frame restarts the hold, the held time adds up both parts
    {
        const double began = Now();
        TakeCityFrameStats();
        Sleep(20);
        { WithoutCity window; Sleep(5); }
        Sleep(5);
        const CityFrameStats frame = TakeCityFrameStats();
        CHECK(frame.heldParts == 2 && frame.holdMs >= 5.0 && frame.heldMs >= frame.holdMs + 20.0);
        CHECK(frame.heldMs + frame.waitMs <= Now() - began + 0.01);
    }
    // what needs the city takes it by name at the tick's next check, however long the tick would be, and the ticks go on right after it
    {
        fake.tickMs = 400.0;
        fake.cutByWanted = 0;
        const WithoutCity free;
        double longest = 0;
        for (int i = 0; i < 10; ++i) {
            const int from = fake.ticks;
            for (const double limit = Now() + 5000; fake.ticks == from && Now() < limit;) Sleep(0.5);
            CHECK(fake.ticks > from && !CityLockWanted());   // a tick of 400 ms runs again after every take
            const double began = Now();
            { const CityExclusive named("cheat"); }
            longest = std::max(longest, Now() - began);
        }
        CHECK(fake.cutByWanted >= 10 && longest < 100.0);
    }
    // a zoom or a turn: its step comes in the middle of a tick, not after it
    {
        fake.tickMs = 1000.0;
        const WithoutCity free;
        const int from = fake.ticks;
        for (const double limit = Now() + 5000; fake.ticks == from && Now() < limit;) Sleep(0.5);
        const int steps = fake.steps, cuts = fake.cutByWanted;
        const double began = Now();
        AskCityStep(true);
        while (fake.steps == steps && Now() < began + 5000) Sleep(0.5);
        CHECK(fake.steps == steps + 1 && fake.cutByWanted == cuts + 1 && Now() - began < 500.0);
    }
    // the city's steps come by themselves, at their own pace, also while the simulation is paused; one that is due goes before the next tick
    {
        fake.tickMs = 1.0;
        const auto window = [](double ms) { WithoutCity open; Sleep(ms); };
        fake.can = false;
        window(10);
        fake.ticks = fake.steps = fake.stepsTickWindows = fake.turnsEnded = 0;
        window(400);
        CHECK(fake.steps >= 4 && fake.steps <= 14 && fake.ticks == 0 && fake.stepsTickWindows == fake.steps);
        Sleep(100);
        const int before = fake.ticks;
        fake.ticksBeforeStep = -1;
        fake.can = true;
        window(20);
        CHECK(fake.ticksBeforeStep == before && fake.ticks > before);
        Sleep(100);
        fake.can = fake.pauses = true;   // a pause from inside the step: no tick after it, and the next step comes all the same
        window(20);
        const int stopped = fake.ticks, steps = fake.steps;
        window(100);
        CHECK(fake.steps > steps && fake.ticks == stopped);
        fake.pauses = false;
        // behind, with dear steps: the simulation has its share between two; and gives it up once it has caught up
        fake.behind = true;
        fake.stepMs = 35.0;
        window(60);
        CHECK(s.pace.behind && s.pace.every == kStepMaxMs);
        fake.behind = false;
        fake.stepMs = 0.0;
        window(150);
        CHECK(!s.pace.behind);
        CHECK(fake.ticks + fake.steps == fake.turnsEnded);   // each tick and each step ended once
        fake.can = true;
    }
    // a panel's calls to the city. Without it: `work` on the simulation thread with the city, also while it does not tick (a hidden pause),
    // `show` on this thread without the city, in a later run of the replies
    {
        fake.can = false;
        const std::thread::id main = std::this_thread::get_id();
        struct Panel {
            CityToken token;
            int shown = 0, last = 0;
        };
        std::atomic<int> works{0}, wrong{0};
        const auto work = [&] {
            wrong += !OwnsCityLock() || std::this_thread::get_id() == main;
            return ++works;
        };
        const auto show = [main](Panel* panel) {
            return [panel, main](int n) {
                CHECK(std::this_thread::get_id() == main && !OwnsCityLock());
                ++panel->shown;
                panel->last = n;
            };
        };
        // the window closes once `n` calls are made: this thread has the city again, so the drain that made them is over
        const auto made = [&](int n) {
            {
                const WithoutCity window;
                const double limit = Now() + 5000;
                while (works < n && Now() < limit) Sleep(0.5);
            }
            CHECK(works == n);
        };
        const auto answers = [] {
            const WithoutCity window;
            ToolReplyQueue().Run();
        };
        // this thread has the city: both at once
        const int ticks = fake.ticks;
        Panel panel;
        CityCall(panel.token, [] { return 5; }, [&](int n) { panel.last = n; });
        CityRefresh(panel.token, [] { return 6; }, [&](int n) { panel.shown = n; });
        CHECK(panel.last == 5 && panel.shown == 6 && CityCallsWaited().count == 0);
        panel.shown = 0;
        // Two panels. A change is made though its token died before the city came to it, and nothing is shown of it. The second panel goes
        // while its answer is already in the list that the replies run from: nothing of it is touched.
        auto second = std::make_unique<Panel>(), gone = std::make_unique<Panel>();
        std::atomic<int> changes{0};
        ++s.parkDepth;   // the simulation thread takes nothing yet
        {
            const WithoutCity window;
            CityCall(panel.token, work, [&](int) { second.reset(); ++panel.shown; });
            CityCall(second->token, work, show(second.get()));
            CityCall(gone->token, [&] { ++changes; return ++works; }, show(gone.get()));
            gone.reset();
            Sleep(20);
            CHECK(works == 0 && panel.shown == 0);
        }
        --s.parkDepth;
        made(3);
        CHECK(changes == 1 && panel.shown == 0);
        answers();
        CHECK(panel.shown == 1 && !second && CityCallsWaited().count == 1 && CityCallsWaited().longestMs >= 20.0);
        // a refresh: one under way, and one more after it for all that was wanted meanwhile
        panel.shown = works = 0;
        const auto refresh = [&] { CityRefresh(panel.token, work, show(&panel)); };
        ++s.parkDepth;
        {
            const WithoutCity window;
            refresh();
            refresh();
            CityRefresh(panel.token, work, [&](int n) { ++panel.shown; panel.last = 10 * n; });
        }
        --s.parkDepth;
        made(1);
        { const WithoutCity window; Sleep(10); }
        CHECK(works == 1);
        answers();
        made(2);
        answers();
        { const WithoutCity window; Sleep(10); }
        CHECK(works == 2 && panel.shown == 2 && panel.last == 20);   // as it was wanted last
        // another choice: what is under way is not shown, and the next is asked at once
        ++s.parkDepth;
        {
            const WithoutCity window;
            refresh();
            panel.token.Cancel();
            refresh();
        }
        --s.parkDepth;
        made(4);
        answers();
        { const WithoutCity window; Sleep(10); }
        CHECK(works == 4 && panel.shown == 3 && panel.last == 4);
        CHECK(wrong == 0 && fake.ticks == ticks);
        // with the city and nothing waiting a call is made at once. While a change waits (A), a change and a read made with the city
        // wait behind it
        std::string city, read;
        ++s.parkDepth;
        {
            const WithoutCity window;
            CityCall(panel.token, [&] { return city += 'A', 0; }, [](int) {});
        }
        CHECK(!CityCallsAtOnce());
        CityCall(panel.token, [&] { return city += 'B', 0; }, [](int) {});
        CityCall(panel.token, [&] { return city; }, [&](const std::string& now) { read = now; });
        CHECK(city.empty() && read.empty());
        fake.HandleToolEvents();   // whoever has the city makes them all
        --s.parkDepth;
        CHECK(city == "AB" && read == "AB" && CityCallsAtOnce());
        // a call made while an event is handled on this thread, nothing else waiting, is made after that event
        city.clear();
        ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] {
            CityCall(panel.token, [&] { return city += 'b', 0; }, [](int) {});
            city += 'a';
        }});
        fake.HandleToolEvents();
        CHECK(city == "ab");
        // answers run while this thread has the city. One asks again, which is made at once: what was wanted before it is not made after it
        panel.shown = works = 0;
        const auto held = [&](int n) {
            ++panel.shown;
            panel.last = n;
        };
        const auto ask = [&] { CityRefresh(panel.token, work, held); };
        ++s.parkDepth;
        {
            const WithoutCity window;
            CityRefresh(panel.token, work, [&](int n) {
                held(n);
                if (panel.shown == 1) ask();
            });
            ask();
        }
        --s.parkDepth;
        made(1);
        ToolReplyQueue().Run();
        { const WithoutCity window; Sleep(10); }
        CHECK(works == 2 && panel.shown == 2 && panel.last == 2);
        // ... and a refresh made at once is newer than the answer that is still on its way, which is not shown after it
        panel.shown = works = 0;
        ++s.parkDepth;
        {
            const WithoutCity window;
            ask();
        }
        --s.parkDepth;
        made(1);
        ask();
        ToolReplyQueue().Run();
        CHECK(works == 2 && panel.shown == 1 && panel.last == 2);
        // an answer that asks again itself: that is the last one wanted, and what waited from before is not made after it
        panel.shown = works = 0;
        ++s.parkDepth;
        {
            const WithoutCity window;
            CityRefresh(panel.token, work, [&](int) { refresh(); });
            CityRefresh(panel.token, work, [&](int) { panel.shown += 100; });
        }
        --s.parkDepth;
        made(1);
        answers();
        made(2);
        answers();
        { const WithoutCity window; Sleep(10); }
        CHECK(works == 2 && panel.shown == 1);
        // an answer that ends its panel: what was wanted meanwhile is not asked
        auto last = std::make_unique<Panel>();
        works = 0;
        ++s.parkDepth;
        {
            const WithoutCity window;
            CityRefresh(last->token, work, [&](int) { last.reset(); });
            CityRefresh(last->token, work, [](int) {});
        }
        --s.parkDepth;
        made(1);
        answers();
        { const WithoutCity window; Sleep(10); }
        CHECK(works == 1 && !last);
        // what a call holds is let go with the city, never by the thread that asked: no copy of the call is left there
        struct Thing {
            std::atomic<int> gone{0}, without{0};
            void Release() { without += !OwnsCityLock(), ++gone; }
        } thing;
        {
            const WithoutCity window;
            for (int i = 0; i < 20000; ++i) LetGoWithCity(&thing);
            const double limit = Now() + 5000;
            while (thing.gone < 20000 && Now() < limit) Sleep(0.5);
        }
        CHECK(thing.gone == 20000 && thing.without == 0);
        {   // ahead of a save: what a call wants of the windows comes after them all, and what stays (a menu's) after the save
            std::string order;
            ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&order] {
                ToolReplyQueue().Make([&order] { order += "menu "; }, true);
                ToolReplyQueue().Make([&order] { order += "shown "; });
            }});
            ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&order] { order += "call "; }});
            FinishCityCalls();
            CHECK(order == "call shown ");
            ToolReplyQueue().Run();
            CHECK(order == "call shown menu ");
        }
        // an answer that comes while the queue is gone through keeps the worker's flag set until it is made, whatever cleared it
        {
            ToolEvents& queue = ToolEventQueue();
            std::atomic<int> back{0};
            const auto returns = [&] { std::thread([&] { queue.Return([&] { ++back; }); }).join(); };
            const auto none = [](const ToolEvent&) {};
            queue.Push({.kind = ToolEventKind::Move});
            queue.Drain([&](const ToolEvent&) { returns(); });   // while the last one is handled
            CHECK(back == 1 && !s.toolEvents && queue.Empty());
            queue.Push({.kind = ToolEventKind::Call, .call = [] {}});
            returns();
            queue.DrainCalls();   // a save's: the last call goes, the answer stays
            CHECK(back == 1 && s.toolEvents);
            queue.Drain(none);
            CHECK(back == 2 && !s.toolEvents);
            // ... and at any moment of a drain's last look: the next answer comes from another thread as soon as one is made, and this
            // one drains when the flag says so, as the worker does
            constexpr int kAnswers = 100000;
            std::atomic<bool> lost{false};
            std::thread other([&] {
                for (int i = 0; i < kAnswers && !lost; ++i) {
                    queue.Return([&] { ++back; });
                    while (back < i + 3 && !lost) {}
                }
            });
            for (double limit = Now() + 2000; back < kAnswers + 2 && !lost;) {
                if (s.toolEvents) queue.Drain(none), limit = Now() + 2000;
                else if (Now() > limit) lost = true;
            }
            other.join();
            CHECK(!lost && queue.Empty());
            queue.Drain(none);
        }
        CityCallsWaited() = {};
        fake.can = true;
    }
    // work that was left in pieces runs ahead of the ticks, the main thread gets between two pieces, and no step comes while the
    // work holds them
    {
        fake.tickMs = 1.0;
        fake.can = false;
        { WithoutCity window; Sleep(5); }
        fake.ticks = fake.steps = fake.works = fake.worksAfterTick = 0;
        fake.work = 1000;
        fake.holds = true;
        fake.can = true;
        { const WithoutCity window; Sleep(120); }
        CHECK(fake.works >= 10 && fake.works < 1000 && fake.ticks == 0 && fake.steps == 0);
        // but the one that shows a press, and the one that makes a zoom: also when the first could not. The next zoom's waits.
        struct { bool press, refused; int steps; } const asks[] = {{true, false, 1}, {false, true, 2}, {false, false, 0}};
        for (const auto& ask : asks) {
            fake.steps = 0;
            fake.refuses = ask.refused;
            ask.press ? void(s.pace.pressed = true) : AskCityStep(true);
            { const WithoutCity window; Sleep(80); }
            CHECK(fake.steps == ask.steps && !s.pace.pressed);
        }
        fake.ticks = fake.worksAfterTick = 0;
        s.pace.ticked = true;   // (else one goes ahead of a zoom's, and of the step after one that showed nothing)
        {
            const WithoutCity window;
            const int steps = fake.steps;
            double longest = 0;
            for (int i = 0; i < 5; ++i) {
                const double began = Now();
                { const CityExclusive named("save"); }
                longest = std::max(longest, Now() - began);
                Sleep(10);
            }
            CHECK(longest < 500.0 && fake.steps == steps);
            fake.holds = false;
            fake.work = 20;
            Sleep(150);
            CHECK(fake.work == 0 && fake.steps > steps && fake.ticks > 0 && fake.worksAfterTick == 0);
        }
        fake.work = 0;
    }
    // CityExclusive: it takes the city and gives it back, also nested in another and when left early; what the mouse sends meanwhile is
    // handled after it
    {
        fake.tickMs = 1.0;
        fake.can = true;
        fake.days = 0;
        const WithoutCity free;
        const auto ticking = [&] {
            const int from = fake.ticks;
            const double limit = Now() + 5000;
            while (fake.ticks < from + 3 && Now() < limit) Sleep(0.5);
            return fake.ticks >= from + 3;
        };
        CHECK(ticking());
        {
            const CityExclusive save("save");
            CHECK(OwnsCityLock() && save.Gives());
            const int ticks = fake.ticks, events = fake.events, steps = fake.steps;
            ToolEventQueue().Push({});
            {
                const CityExclusive inner("cheat");
                CHECK(OwnsCityLock() && !inner.Gives());
            }
            CHECK(OwnsCityLock());
            Sleep(60);
            CHECK(fake.ticks == ticks && fake.events == events && fake.steps == steps);
        }
        CHECK(!OwnsCityLock() && s.parkDepth == 0);
        CHECK(ticking() && fake.events == 1);
        [] {
            const CityExclusive load("load");
            if (OwnsCityLock()) return;
            std::printf("FAIL line %d: the scope took nothing\n", __LINE__);
            ++failures;
        }();
        CHECK(!OwnsCityLock() && s.parkDepth == 0);
        // a dialog: what was sent before it is made first
        fake.tickMs = 20.0;
        fake.busy.store(false, std::memory_order_relaxed);
        for (const double limit = Now() + 5000; !fake.busy.load(std::memory_order_relaxed) && Now() < limit;) Sleep(0.5);
        bool made = false;
        ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] { made = OnMainThread(); }});   // a tick runs: this thread is next
        {
            const CityDialog dialog("taxes");
            CHECK(OwnsCityLock() && s.parkDepth == 1 && made);
        }
        CHECK(!OwnsCityLock());
    }
    // a test script's ways (app/ScriptView.h): between its frames it has the city by its name. Its moves, its input and its waits play frames in
    // which the city is free from the first on, as in the game's own loop: none is counted, and none takes the city by no name
    {
        const WithoutCity outside;
        const std::uint64_t unnamed = s.unnamedTakes, counted = s.unnamedFrames;
        static int left;
        left = 0;
        native::g_scriptLeaves = [] { CHECK(OwnsCityLock()); ++left; };
        int frames = 0;
        const auto frame = [&] {
            const CityFrameCheck check(true);
            CHECK(!OwnsCityLock());
            Sleep(1);   // the display
            check.Ends();
            if (++frames == 3) native::g_modelsIn = true;
        };
        {
            const native::ScriptRuns script;
            CHECK(OwnsCityLock() && s.exclusive == 1);
            int moved = 0, held = 0, pressed = 0, waited = 2;
            bool free = true;
            const native::ScriptView view{frame, [&] { return free; }, [&] { CHECK(!OwnsCityLock()); ++moved; }, [&] { CHECK(OwnsCityLock()); ++held; }, [] { return false; }};
            CHECK(native::MoveScriptView(view, 3) && moved == 3 && held == 0 && left == 1);
            CHECK(OwnsCityLock() && s.exclusive == 1);
            // input: it comes while the city is free, a call on the city gives it back, and the end waits for what it did
            native::PlayScriptInput(view.frame, [&] { return waited-- > 0; }, [&] {
                CHECK(!OwnsCityLock());
                { const CityExclusive whole("script"); CHECK(OwnsCityLock()); }
                CHECK(!OwnsCityLock());
                ++pressed;
            });
            CHECK(pressed == 1 && waited < 0 && OwnsCityLock() && left == 2);
            // the wait for the view's models, and one frame more; the loader is not asked, as the city is not here
            native::g_modelsIn = false;
            frames = 0;
            CHECK(native::WaitForModels(frame, [] { CHECK(false); return false; }, 10) == 3 && frames == 4 && OwnsCityLock());
            CHECK(s.unnamedFrames == counted);
            // where the view cannot be moved without the city it is taken for the move
            free = false;
            CHECK(native::MoveScriptView(view) && moved == 3 && held == 1);
            {   // one in another's frames gives and takes nothing
                const native::ScriptFrames outer;
                CHECK(outer.Open() && !OwnsCityLock());
                { const native::ScriptFrames inner; CHECK(!inner.Open()); }
                CHECK(!OwnsCityLock());
            }
            CHECK(OwnsCityLock());
        }
        CHECK(!OwnsCityLock() && s.unnamedTakes == unnamed && s.exclusive == 0);
        native::g_scriptLeaves = [] {};
    }
    {   // inputburst's round: every press has its release, the arrow changes side each round, and the zoning drag is undone by Escape
        // while the button is still down
        using B = native::BurstEvent;
        const std::vector<B> round = native::BurstRound(0, 1, 2, 3, 4);
        int keys = 0, buttons = 0, undone = 0, drags = 0;
        for (const B& e : round) {
            keys += e.type == B::KeyDown ? 1 : e.type == B::KeyUp ? -1 : 0;
            buttons += e.type == B::Down ? 1 : e.type == B::Up ? -1 : 0;
            drags += e.type == B::Drag;
            undone += buttons == 1 && drags && e.type == B::KeyDown && e.key == native::BurstKey::Escape;
        }
        CHECK(round.size() == 24 && keys == 0 && buttons == 0 && drags == 2 && undone == 1);
        CHECK(round[5].key == native::BurstKey::Right && native::BurstRound(1, 1, 2, 3, 4)[5].key == native::BurstKey::Left);
    }
    // quit after a cut tick: the main thread got the lock back mid-tick, then quits; the worker exits and is joined
    fake.tickMs = 400.0;
    { WithoutCity window; Sleep(10); }
    CityShutdownRelease();
    CHECK(!CityWorkerExists() && OwnsCityLock());
    { WithoutCity window; CHECK(!window.Open()); }   // quit is final
    CityShutdownRelease();                                   // a second call does nothing

    // a drag and a wheel that is turned without a pause: with every step comes the next press or zoom. A tick that is due comes between each two
    // steps, in a drag ahead of the work that waits as well, and it runs to its end; but for the one step of the wheel that comes at once
    struct Hurry final : CityWorkerHooks {
        const bool wheel;
        const double cost;   // a step's: one that leaves time to the next, one over kStepMs, one over half of kStepMaxMs
        const double tools;  // ... and the drag's own work ahead of it, longer than kStepMs: a tick comes after every second step at least
        std::atomic<int> steps{0}, bare{0}, starved{0};   // steps with no tick since the last one; with none that ran to its end
        int ticks = 1, whole = 1;
        Hurry(bool turns, double ms, double ahead) : wheel(turns), cost(ms), tools(ahead) {}
        bool CanTick() override { return true; }
        double MsUntilTick() override { return 0.0; }
        std::uint32_t Tick(std::uint32_t) override {
            ++ticks;
            for (const double end = Now() + 5; Now() < end; Sleep(0.2))
                if (CityLockWanted()) return 0;
            return ++whole, 0;
        }
        bool Behind() override { return true; }
        void HandleToolEvents() override { CityLockData().toolEvents = false, CityLockData().pace.pressed = true, Sleep(tools); }
        bool HasWork() override { return !wheel; }
        void Work() override { Sleep(1); }
        void Step() override {
            bare += std::exchange(ticks, 0) == 0;
            starved += std::exchange(whole, 0) == 0;
            ++steps;
            Sleep(cost);
            wheel ? AskCityStep(true) : CityLockData().toolEvents.store(true);
        }
    };
    for (const bool wheel : {false, true}) {
        for (const auto& [cost, tools] : {std::pair{10.0, 0.0}, {10.0, 40.0}, {40.0, 0.0}, {kStepMaxMs / 2 + 2, 0.0}}) {
            if (wheel && tools > 0) continue;
            Reset();
            s.pace = {};
            Hurry hurry(wheel, cost, tools);
            CityStartWorker(SimThreadMode::Normal, &hurry);
            {
                const WithoutCity window;   // (its end cuts a tick)
                for (int i = 0; i < 5000 && hurry.steps < 6; ++i) Sleep(1);
                CHECK(hurry.steps >= 6 && (tools > 0 ? 2 * hurry.bare <= hurry.steps + 1 : hurry.bare == 0 && hurry.starved == wheel));
            }
            CityShutdownRelease();
            s.toolEvents = s.stepAsked = false;
        }
    }

    // A save among the tools' events, right ahead of a step, while the simulation is behind: it is no cost of that step's, so the next one comes
    // as ever, behind a tick. After a step that takes 120 ms itself the next comes twice that after its start
    constexpr double kSaveMs = 600;
    struct SaveAhead final : CityWorkerHooks {
        std::atomic<int> steps{0};
        int ticks = 0, ticksAt[4] = {};
        double began[4] = {};
        bool CanTick() override { return true; }
        double MsUntilTick() override { return 0.0; }
        std::uint32_t Tick(std::uint32_t) override { return ++ticks, Sleep(5), 0; }
        bool Behind() override { return true; }
        void HandleToolEvents() override { CityLockData().toolEvents = false, Sleep(kSaveMs); }
        void Step() override {
            if (steps < 4) began[steps] = Now(), ticksAt[steps] = ticks;
            Sleep(steps == 2 ? 120 : 10);
            if (steps == 0) CityLockData().toolEvents = true;   // the save comes ahead of the second
            ++steps;
        }
    };
    {
        Reset();
        s.pace = {};
        SaveAhead save;
        CityStartWorker(SimThreadMode::Normal, &save);
        {
            const WithoutCity window;
            for (int i = 0; i < 5000 && save.steps < 4; ++i) Sleep(1);
        }
        CityShutdownRelease();
        CHECK(save.steps >= 4 && save.began[1] - save.began[0] >= kSaveMs);
        CHECK(save.began[2] - save.began[1] < kSaveMs && save.ticksAt[2] > save.ticksAt[1]);   // (it was twice the save)
        CHECK(save.began[3] - save.began[2] >= 240 && save.ticksAt[3] > save.ticksAt[2]);
    }

    // Views that come one after the other while the simulation is behind, each with a load (W, three pieces) before it can be shown: V a step that
    // takes one, P the one that shows the last, T a tick or several. A single view is shown ahead of the due tick. Of more, asked for as a turn
    // is, moved to by a scroll or with a press each, a tick comes after two steps at the latest, and the last is shown as a single one is
    struct Views final : CityWorkerHooks {
        enum Way { Turn, Scroll, Press };
        const Way way;
        const double cost;
        std::atomic<int> left;   // views still to come
        int pieces = 0;
        std::atomic<bool> shown{false};
        std::string order;       // the worker's, until it is joined
        Views(Way w, double ms, int views) : way(w), cost(ms), left(views) {}
        bool CanTick() override { return true; }
        double MsUntilTick() override { return 0.0; }
        std::uint32_t Tick(std::uint32_t) override {
            if (!order.ends_with('T')) order += 'T';
            Sleep(1);
            return 0;
        }
        bool Behind() override { return true; }
        void HandleToolEvents() override { CityLockData().toolEvents = false, CityLockData().pace.pressed = true; }
        bool HasWork() override { return pieces > 0; }
        void Work() override { order += 'W', --pieces, Sleep(15); }
        bool HoldsSteps() override { return pieces > 0; }
        void Step() override {
            Sleep(cost);
            if (left == 0) {
                order += pieces ? '-' : 'P';
                shown = pieces == 0;
                return;
            }
            order += 'V', pieces = 3;
            if (--left == 0) return;
            if (way == Turn) AskCityStep(true);
            if (way == Press) CityLockData().toolEvents = true;
        }
    };
    struct { Views::Way way; double cost; int views; const char* order; } const views[] = {
        {Views::Turn, 60, 1, "TVWWWPT"}, {Views::Turn, 60, 3, "TVWWWTVWWWTVWWWPT"}, {Views::Scroll, 60, 3, "TVWWWVWWWTVWWWPT"}, {Views::Press, 60, 3, "TVVTVWWWPT"},
        {Views::Turn, 5, 1, "TVWWWP"},   {Views::Turn, 5, 3, "TVWWWTVWWWTVWWWP"},   {Views::Scroll, 5, 3, "TVWWWVWWWTVWWWP"}};   // (cheap ones: the load is what lasts)
    for (const auto& [way, cost, count, order] : views) {
        Reset();
        s.pace = {};
        Views hooks(way, cost, count);
        CityStartWorker(SimThreadMode::Normal, &hooks);
        AskCityStep(true);
        {
            const WithoutCity window;
            for (int i = 0; i < 5000 && !hooks.shown; ++i) Sleep(1);
            Sleep(20);   // the tick after it
        }
        CityShutdownRelease();
        s.toolEvents = s.stepAsked = false;
        CHECK(hooks.order.starts_with(order));
        if (!hooks.order.starts_with(order)) std::printf("  way %d, cost %.0f: %s, not %s\n", way, cost, hooks.order.c_str(), order);
    }

    // The simulation keeps up and the steps are dear (a huge city while the game is paused): the work that waits (W, one piece or several) takes the
    // tick's place between two steps (S) three times, then the tick (T) comes. As soon as the simulation has work of its own that is due, its
    // tick goes ahead, and after it the pace is the one of a simulation that is behind
    struct Lender final : CityWorkerHooks {
        const int dayAt;   // the step after which a day is due (0: none); less than 0: due in the piece of work that uses up the time after that step
        std::atomic<int> steps{0};
        double worked = 0;   // since the last step
        bool day = false;
        std::string order;   // the worker's, until it is joined
        explicit Lender(int at) : dayAt(at) {}
        bool CanTick() override { return true; }
        double MsUntilTick() override { return 0.0; }
        std::uint32_t Tick(std::uint32_t) override { return order += 'T', day = false, Sleep(5), 0; }
        bool Behind() override { return day; }
        bool HasWork() override { return true; }
        void Work() override {
            if (!order.ends_with('W')) order += 'W';
            const double start = Now();
            Sleep(5);
            const double before = worked;
            worked += Now() - start;
            if (steps == -dayAt && before < kLentMs && worked + 1 >= kLentMs) Sleep(2), day = true;
        }
        void Step() override { order += 'S', Sleep(kStepMs + 5), day = ++steps == dayAt, worked = 0; }
    };
    for (const auto& [dayAt, order] : {std::pair{0, "SWSWSWSTSWSWSWST"}, {2, "SWSWTSWSWSWST"}, {-2, "SWSWTS"}}) {
        Reset();
        s.pace = {};
        s.pace.stepAt = Now() - 1000;   // the first step is due
        Lender hooks(dayAt);
        CityStartWorker(SimThreadMode::Normal, &hooks);
        {
            const WithoutCity window;
            for (int i = 0; i < 5000 && hooks.steps < 9; ++i) Sleep(1);
        }
        CityShutdownRelease();
        CHECK(hooks.order.starts_with(order));
        if (!hooks.order.starts_with(order)) std::printf("  day after step %d: %s, not %s\n", dayAt, hooks.order.c_str(), order);
    }

    // quit with the worker asleep (no deadline)
    Reset();
    Fake sleeper;
    sleeper.can = false;
    CityStartWorker(SimThreadMode::Normal, &sleeper);
    { WithoutCity window; Sleep(10); }
    CityShutdownRelease();
    CHECK(!CityWorkerExists() && sleeper.ticks == 0);

    // work that comes due by the clock: the worker, asleep with no other deadline, wakes for it
    Reset();
    Fake timed;
    timed.can = false;
    const double due = Now() + 100.0;
    timed.dueAt = due;
    CityStartWorker(SimThreadMode::Normal, &timed);
    {
        WithoutCity window;
        while (timed.works == 0 && Now() < due + 3000.0) Sleep(0.5);
        CHECK(timed.works == 1 && Now() >= due);
    }
    CityShutdownRelease();

    // quit while parked
    Reset();
    Fake parked;
    CityStartWorker(SimThreadMode::Normal, &parked);
    {
        ParkScope park;
        CityShutdownRelease();
    }
    CHECK(!CityWorkerExists() && parked.ticks == 0);

    // nocity and the hand-over, with a paused city: the region screen has the city and there are no steps; a load that failed keeps it, over
    // an open city too; a load gives it back at the next boundary of a frame, and the worker makes the first picture; a leave keeps it
    Reset();
    Fake loads;
    loads.can = false;
    CityStartWorker(SimThreadMode::Normal, &loads, false);
    {
        const auto gives = [] { return CityHandOver([] {}); };
        const auto load = [](bool good) {   // as cSC4App::LoadCity: what was open goes first
            const CityExclusive whole("load");
            SetCityUp(false);
            if (good) SetCityUp(true);
        };
        const auto here = [&] { return s.owner.load() == std::this_thread::get_id(); };
        const auto stepped = [&](int from) {
            for (const double limit = Now() + 5000; loads.steps == from && Now() < limit;) Sleep(0.5);
            return loads.steps > from;
        };
        CHECK(NoCity() && !gives() && here() && TickHasCity());
        load(false);
        CHECK(NoCity() && !gives() && here());
        {
            const CityExclusive outer("dialog");   // not under the feet of what loaded it
            load(true);
            CHECK(!CityHandOver([] { CHECK(false); }));
        }
        CHECK(here() && !NoCity());   // ... nor by the end of what it was loaded in
        bool ready = false;
        CHECK(CityHandOver([&] { ready = OwnsCityLock(); }) && ready && !OwnsCityLock() && !gives());
        CHECK(stepped(0) && loads.ticks == 0);
        load(true);   // another city, from the city: kept until the next frame
        CHECK(here() && !NoCity() && gives() && !OwnsCityLock());
        load(false);   // back to the region screen, or a load that fails over an open city: no step
        const int steps = loads.steps;
        CHECK(here() && NoCity() && !gives());
        Sleep(50);
        CHECK(loads.steps == steps);
        load(true);
        CHECK(gives());
        { const CityExclusive leave("leave"); SetCityUp(false); }
        CHECK(here() && !gives());
        // a tutorial city, the region screen, a plain city (as cSC4App::LoadCity and the screens do it): while the worker is hidden a
        // load hands nothing over; shown again on the region screen it leaves the city with this thread; the plain city's load hands over
        const auto screen = [](bool tutorial) {
            const CityExclusive whole("load");
            SetCityUp(false);
            CityHideWorker(tutorial);
            SetCityUp(true);
        };
        screen(true);
        CHECK(!gives() && here() && CityWorkerHidden());
        { const CityExclusive leave("leave"); SetCityUp(false); }
        CityHideWorker(false);
        CHECK(!gives() && here() && NoCity() && CityWorkerExists());
        const int before = loads.steps;
        screen(false);
        CHECK(gives() && stepped(before));
    }
    // quit from a frame that has not the city: taken by that name
    const std::uint64_t unnamed = s.unnamedTakes;
    CHECK(!OwnsCityLock());
    CityShutdownRelease();
    CHECK(!CityWorkerExists() && OwnsCityLock() && s.unnamedTakes == unnamed);
    s.ends = false;

    // ---- a tutorial city: the worker hidden ----
    Reset();
    Fake tutorial;
    tutorial.can = false;
    CityHideWorker(true);   // without a thread: nothing
    CHECK(!CityWorkerHidden());
    CityStartWorker(SimThreadMode::Normal, &tutorial);
    const auto released = [](double ms) { WithoutCity window; Sleep(ms); return window.Open(); };
    {
        std::atomic<bool> done{false};
        std::thread other([&] {   // a job's or the sound's thread asks while the switches are made (for SAN=thread)
            [[maybe_unused]] volatile bool active = false;   // the answer is kept, or the compiler drops the read
            while (!done) { CHECK(!OwnsCityLock()); active = SimThreadActive(); Sleep(0.1); }
        });
        released(20);   // the worker sleeps
        const int steps = tutorial.steps;
        s.toolEvents = s.stepAsked = true;   // what an event and a zoom left behind
        CityHideWorker(true);
        CHECK(!s.stepAsked);
        AskCityStep(true);
        CHECK(!s.stepAsked);
        CHECK(!CityWorkerExists() && CityWorkerHidden() && !SimThreadActive() && OwnsCityLock() && !CityLockWanted());
        CHECK(!CityRunsAlone() && TickHasCity());   // the main thread makes the steps
        tutorial.can = true;
        CityHideWorker(true);   // a second tutorial city
        CHECK(!released(60) && !CityHandOver([] {}) && tutorial.ticks == 0 && tutorial.steps == steps);
        {   // a window's or a panel's call: at once, from a paint too
            const PaintScope paint(true);
            bool asked = false, answered = false;
            platform::AskCity([&] { asked = true; });
            ToolEventQueue().Return([&] { answered = true; });
            CHECK(asked && answered && ToolEventQueue().Empty());
        }
        CityHideWorker(false);
        CHECK(CityWorkerExists() && !CityWorkerHidden() && CitySimThreadMode() == SimThreadMode::Normal && OwnsCityLock());
        const double limit = Now() + 5000;
        {   // let go, it wakes
            WithoutCity window;
            while (tutorial.ticks == 0 && Now() < limit) Sleep(0.5);
        }
        CHECK(tutorial.ticks > 0);
        done = true;
        other.join();
        // CityExclusive across a switch: the city stays with the main thread
        for (const bool again : {false, true}) {   // hidden in the scope; hidden and shown again in it
            CHECK(CityHandOver([] {}) && !OwnsCityLock());
            {
                const CityExclusive whole("load");
                CityHideWorker(true);
                if (again) CityHideWorker(false);
            }
            CHECK(s.owner.load() == std::this_thread::get_id());
            CityHideWorker(false);
        }
    }
    CityHideWorker(true);   // quit from a tutorial city
    CityShutdownRelease();
    CHECK(!CityWorkerHidden() && !CityWorkerExists() && !s.thread.joinable());
    if (s.thread.joinable()) return 1;

    // ---- lockstep ----
    Reset();
    Fake step;
    CityStartWorker(SimThreadMode::Lockstep, &step);
    { WithoutCity window; CHECK(!window.Open()); }
    {
        CHECK(!CityRunsAlone() && TickHasCity() && !CityHandOver([] {}));   // the city is the main thread's, between two ticks
        AskCityStep(true);
        CHECK(!s.stepAsked);
        CHECK(CityLockstepTick(7, true) && step.ticks == 1 && step.lastNumber == 7);
        CHECK(CityLockstepTick(8, true) && CityLockstepTick(9, true) && step.ticks == 3 && step.lastNumber == 9);
        CHECK(step.clockInTick == 3 && step.ownedInTick == 3 && OwnsCityLock());
        CHECK(FixedStepState().owner.load() == std::this_thread::get_id());   // handed back
        CHECK(CityLockstepTick(10, false) && step.ticks == 3);              // no simulator: nothing ticks
        // the rand state: the lock's owner draws one sequence, the main thread before and after the tick, the worker in it
        std::uint32_t state = CrtRandState();
        const auto next = [&state] { state = state * 0x343fdu + 0x269ec3u; return static_cast<int>((state >> 16) & 0x7fffu); };
        const int a = next(), b = next(), c = next();
        CHECK(CrtRand() == a);
        CHECK(CityLockstepTick(10, true) && step.drawn == b);
        CHECK(CrtRand() == c);
        {
            ParkScope park;
            CHECK(!CityLockstepTick(11, true) && step.ticks == 4);          // refused while parked
        }
    }
    Sleep(20);
    CHECK(step.ticks == 4);   // never a tick without a request
    CityShutdownRelease();
    CHECK(!CityWorkerExists() && !CityLockstepTick(12, true));

    std::printf("%s\n", failures ? "FAILED" : "city lock: all checks passed");
    return failures ? 1 : 0;
}
