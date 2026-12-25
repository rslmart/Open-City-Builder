// The city lock (platform/CityLock.h) with a fake simulator: release windows only at depth 0, rule H (a tick ends when the main
// thread asks), the turnstile, park, the day wait, quit (worker asleep, after a cut tick, parked), lockstep (one tick per
// request, the counted clock handed over, refused when parked), the one way to have the whole city with the simulation stopped
// (CityExclusive), a test script's ways with the thread (app/ScriptView.h), the state without a city and a load's hand-over, the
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

#include "app/CityInbox.h"
#include "app/ScriptView.h"
#include "platform/CityDialog.h"
#include "platform/CityLock.h"
#include "platform/CrtRand.h"
#include "platform/ToolEvents.h"
#include "platform/TurnCause.h"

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
    std::atomic<int> steps{0}, ticksBeforeStep{-1};
    std::atomic<bool> pauses{false};
    std::atomic<bool> behind{false};
    bool Behind() override { return behind; }
    std::atomic<int> work{0}, works{0}, worksAfterTick{0};   // pieces left, pieces made (by the owner), ticks among them
    std::atomic<bool> holds{false};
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
    void EndTurn() override { if (OwnsCityLock()) ++turnsEnded; }
    void Step() override {
        if (OwnsCityLock()) ++steps;
        if (pauses) can = false;   // an effect that the step starts pauses the simulation
        ticksBeforeStep = ticks.load();
    }
    std::atomic<int> events{0};
    void HandleToolEvents() override {
        ToolEventQueue().Drain([](const ToolEvent&) { return true; }, [this](const ToolEvent& event) {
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
    s.lockstepAsked = s.lockstepDone = s.days = 0;
    s.mode = SimThreadMode::Off;
    s.hooks = nullptr;
    s.handOver = false;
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

    // the pace, on a counted clock: ticks of 15 ms, steps and turns that cost what is given, a turn each `turnEvery` ms. While the simulation
    // is behind, steps and turns get 30 % of the time, but there are 10 steps a second at least and 30 at most; when it is not, 30
    const auto run = [](double step, double turn, double turnEvery, bool behind) {
        struct { double steps, ticks; } a{0, 0};
        CityPace pace;
        double at = 0, nextTurn = 0;
        while (at < 60000) {
            if (at >= nextTurn) {   // it asks for no step of its own unless one is due
                pace.TurnOver(at + turn, turn);
                at += turn;
                nextTurn += turnEvery;
            } else if (at >= pace.Next()) {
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
        const auto cheap = run(3, 1, 100, true), middle = run(12, 3, 100, true), dear = run(25, 3, 100, true), dearest = run(60, 10, 100, true),
                   idle = run(25, 3, 100, false), scrolls = run(25, 5, 1000.0 / 60, true);
        CHECK(cheap.steps > 28 && cheap.steps < 30.5 && cheap.ticks > 0.85);
        CHECK(middle.steps > 18 && middle.steps < 23 && middle.ticks > 0.68 && middle.ticks < 0.76);
        CHECK(dear.steps > 9.8 && dear.steps < 11.5 && dear.ticks > 0.68);
        CHECK(dearest.steps > 9.5 && dearest.steps < 10.5);   // never fewer, whatever it costs
        CHECK(idle.steps > 28 && idle.steps < 30.5);
        CHECK(scrolls.steps > 9.5 && scrolls.steps < 10.5 && scrolls.ticks > 0.4);
    }
    {   // a turn for the interval alone keeps away for the turn before and a step, twice; not at all once the simulation has caught up
        CityPace pace;
        CHECK(pace.StepDue(0));
        pace.TurnOver(10, 10);
        CHECK(pace.Left(10) <= 0 && pace.StepDue(10));
        pace.StepOver(10, 35, true);
        CHECK(pace.Left(35) <= 0 && !pace.StepDue(80) && pace.StepDue(106) && pace.Next() == 110);
        pace.TurnOver(70, 10);
        CHECK(pace.Left(70) == 60);
        pace.TurnOver(170, 100);
        CHECK(pace.Left(170) == kStepMaxMs);
        pace.SetBehind(false);
        CHECK(pace.Left(170) <= 0 && pace.StepDue(20) && pace.Next() == 10 + kStepMs);
    }

    // no worker: windows do nothing, the main thread owns the city, nothing is wanted
    {
        CityReleaseWindow window;
        CHECK(!window.Open() && OwnsCityLock() && !CityLockWanted());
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
    { CityReleaseWindow window; CHECK(window.Open() && !OwnsCityLock()); Sleep(20); }
    CHECK(fake.ticks == 0 && OwnsCityLock());
    fake.can = true;
    // nesting: no window inside Frame()/a handler/a modal loop, so no tick
    {
        NestScope nest;
        CityReleaseWindow window;
        CHECK(!window.Open());
        Sleep(20);
    }
    CHECK(fake.ticks == 0);
    // the frame's free part: the worker ticks inside Frame() (depth 1), but not in a frame in a handler, in a park scope or held on purpose
    {
        NestScope frame;
        {
            NestScope inner;
            CityFreePart part(true);
            CHECK(!part.Open());
        }
        {
            ParkScope park;
            CityFreePart part(true);
            CHECK(!part.Open());
        }
        { CityFreePart part(false); CHECK(!part.Open() && OwnsCityLock()); }
        const double limit = Now() + 5000;
        {
            CityFreePart part(true);
            CHECK(part.Open() && !OwnsCityLock());
            while (fake.ticks == 0 && Now() < limit) Sleep(0.5);
        }
        CHECK(fake.ticks > 0 && OwnsCityLock());
    }
    fake.ticks = 0;
    fake.ownedInTick = 0;
    // park: no window inside a park scope; and a worker that gets the lock while parked does not tick
    {
        ParkScope park;
        CityReleaseWindow window;
        CHECK(!window.Open());
    }
    ++s.parkDepth;
    { CityReleaseWindow window; CHECK(window.Open()); Sleep(20); }
    --s.parkDepth;
    CHECK(fake.ticks == 0);
    // released at depth 0: the worker ticks, owning the lock; back-to-back while work is due
    fake.tickMs = 2.0;
    { CityReleaseWindow window; Sleep(30); }
    CHECK(fake.ticks >= 2 && fake.ownedInTick == fake.ticks);
    // rule H: closing the window cuts a long tick at its next check; the main thread waits for that, not for the tick's budget
    fake.tickMs = 400.0;
    fake.cutByWanted = 0;
    s.mainWaitMs = 0;
    { CityReleaseWindow window; Sleep(20); }
    CHECK(fake.cutByWanted >= 1 && s.mainWaitMs < 300.0);
    // the turnstile: over many windows, at most one tick starts while the main thread is already waiting (one that took the
    // lock in the gap before the main thread reached the turnstile); a tick never runs to its budget against a waiting main thread
    // (on a busy machine that gap can now and then be long enough for several)
    fake.tickMs = 3.0;
    const int windows = 50;
    int crowded = 0;
    for (int i = 0; i < windows; ++i) {
        const int before = fake.startedWanted;
        { CityReleaseWindow window; Sleep(1); }
        crowded += fake.startedWanted > before + 1;
    }
    CHECK(crowded <= windows / 5);
    // the day wait (R3): returns once the worker passed a day, well before its limit
    fake.tickMs = 1.0;
    fake.days = 1;
    {
        CityReleaseWindow window;
        const double began = Now();
        window.WaitForDay(5000);
        CHECK(Now() - began < 2500);
    }
    // a day the worker passes right after the release, before the wait starts, still ends the wait at once
    {
        const auto daysPassed = [&s] { std::lock_guard lock(s.wakeMutex); return s.days; };
        const std::uint64_t daysBefore = daysPassed();
        fake.once = true;                           // one tick, one day, then no more
        fake.tickMs = 200.0;
        const int ticks0 = fake.ticks;
        CityReleaseWindow window;
        const double limit = Now() + 5000;
        {   // the count is held up: the worker keeps the city lock until its day is counted, or the day would fall to a later window
            std::unique_lock lock(s.wakeMutex);
            while (fake.ticks == ticks0 && Now() < limit) {   // the worker needs it too on its way to the tick
                lock.unlock();
                Sleep(0.5);
                lock.lock();
            }
            Sleep(300);
            const bool free = s.city.try_lock();
            if (free) s.city.unlock();
            CHECK(!free && s.days == daysBefore);
        }
        while (daysPassed() == daysBefore && Now() < limit) Sleep(0.5);
        CHECK(daysPassed() == daysBefore + 1);
        const double began = Now();
        window.WaitForDay(3000);
        CHECK(Now() - began < 1500);
    }
    fake.once = false;
    fake.can = true;
    fake.days = 0;
    // the cadence: a positive wait makes the worker sleep (a wake re-reads the gates)
    fake.untilMs = 1e6;
    const int before = fake.ticks;
    { CityReleaseWindow window; Sleep(20); }
    CHECK(fake.ticks == before);
    fake.untilMs = 0.0;
    CHECK(TakeCityFrameStats().ticks > 0 && TakeCityFrameStats().ticks == 0);
    // the frame line's holds: a release in the middle of a frame restarts the hold, the held time adds up both parts
    {
        const double began = Now();
        TakeCityFrameStats();
        Sleep(20);
        { CityReleaseWindow window; Sleep(5); }
        Sleep(5);
        const CityFrameStats frame = TakeCityFrameStats();
        CHECK(frame.heldParts == 2 && frame.holdMs >= 5.0 && frame.heldMs >= frame.holdMs + 20.0);
        CHECK(frame.heldMs + frame.releasedMs + frame.waitMs <= Now() - began + 0.01);
    }
    // turns: the loop's frames never wait for the simulation. A refused one asks, the tick that runs ends at its next check and the
    // simulation waits for the main thread to come; a turn asked for and never taken holds it up for kTurnHoldMs at a time only
    {
        fake.tickMs = 400.0;
        fake.cutByWanted = 0;
        {
            const CityLoop loop;
            const auto frame = [&](bool wants, auto&& inTurn) {
                const NestScope nest;
                const bool turn = CityBeginFrame(true, wants);
                CHECK(turn == OwnsCityLock());
                if (turn) inTurn();
                CityEndFrame();
                CHECK(!OwnsCityLock());
                return turn;
            };
            const auto nothing = [] {};
            CHECK(frame(true, nothing));   // the first has the city still
            const auto ticking = [&](int more) {
                const int from = fake.ticks;
                const double limit = Now() + 5000;
                while (fake.ticks < from + more && Now() < limit) Sleep(0.5);
                return fake.ticks >= from + more;
            };
            CHECK(ticking(1));
            CHECK(!frame(false, nothing) && s.turnsRefused == 0 && !CityLockWanted());   // it does not want one: nothing is asked
            double longest = 0;
            int turns = 0, refused = 0;
            for (int i = 0; i < 10; ++i) {
                CHECK(ticking(1));   // a tick of 400 ms runs again after every turn
                const double began = Now();
                refused += !frame(true, nothing);
                longest = std::max(longest, Now() - began);
                Sleep(20);   // the display; more than a budget slice
                turns += frame(true, nothing);
            }
            CHECK(refused == 10 && turns == 10 && fake.cutByWanted >= 10 && longest < 100.0);
            CHECK(s.waits == 0 && s.pictures == 22 && s.turnsTaken == 11 && s.turnsRefused == 10);
            // the main thread asks and does not come: one tick ends early, then the ask has expired and the others run their length
            CHECK(ticking(1));   // one of 400 ms, so that the ask does not fall between two ticks
            fake.cutByWanted = 0;
            CityAskTurn();
            fake.tickMs = 5.0;
            CHECK(ticking(6) && fake.cutByWanted == 1 && !CityLockWanted());
            // a patient turn that finds the city taken takes its ask back, so the tick runs on; the third in a row asks at once
            fake.tickMs = 400.0;
            CHECK(ticking(1));
            fake.cutByWanted = 0;
            const auto patient = [] {
                const NestScope nest;
                const bool turn = CityBeginFrame(true, true, true);
                CityEndFrame();
                return turn;
            };
            TakeCityFrameStats();
            CHECK(!patient() && !CityLockWanted() && !patient() && !CityLockWanted());
            Sleep(20);
            CHECK(fake.cutByWanted == 0 && !patient() && CityLockWanted());
            Sleep(20);
            CHECK(fake.cutByWanted == 1 && patient() && s.patientTries == 0);
            const double stood = TakeCityFrameStats().stoodMs;
            CHECK(stood > 1 && stood < kTurnHoldMs);
            // a click under load: it asks at once, whatever the share, and has its turn at the next frame
            CHECK(ticking(1));
            CHECK(!frame(true, nothing) && CityLockWanted());
            Sleep(20);
            CHECK(frame(true, nothing));
            fake.tickMs = 5.0;
            // a turn: the free part ends it, a park scope and a window in it do not
            const auto freePart = [&] {
                { const ParkScope park; const CityReleaseWindow window; CHECK(!window.Open()); }
                CHECK(OwnsCityLock());
                { const CityFreePart part(true); CHECK(part.Open()); }
                CHECK(!OwnsCityLock());
            };
            bool took = false;
            for (int i = 0; i < 50 && !took; ++i) {   // the first try may meet a tick, and asks
                took = frame(true, freePart);
                Sleep(10);
            }
            CHECK(took);
            // a picture that needs the city waits, and is counted; so is a frame that cannot go by turns
            {
                const NestScope nest;
                CHECK(!CityBeginFrame(true, false));
                CityNeed(CityNeedReason::Store);
                CHECK(OwnsCityLock() && s.waits == 1 && s.needs[static_cast<int>(CityNeedReason::Store)] == 1);
                CityEndFrame();
            }
            {
                const NestScope nest;
                CHECK(CityBeginFrame(false, false) && OwnsCityLock() && s.waits == 2 && s.needs[static_cast<int>(CityNeedReason::Frame)] == 1);
                CityEndFrame();
                CHECK(OwnsCityLock());   // kept, as outside the loop
            }
            frame(true, nothing);
        }
        CHECK(OwnsCityLock() && !s.turns && !s.loop);
    }
    // the city's step: once for each turn that asks, before the next tick, also while the simulation is paused; not in a park, nor when
    // the frame runs inside something else or has no city view (the main thread makes it then)
    {
        fake.tickMs = 1.0;
        const auto window = [](double ms) { CityReleaseWindow open; Sleep(ms); };
        CHECK(!CityHandStep(true) && !s.stepsHere);   // not from a frame
        const auto ask = [](bool view) { const NestScope frame; return CityHandStep(view); };
        CHECK(!ask(false));
        const auto unended = [&] { return fake.ticks + fake.steps - fake.turnsEnded; };
        const int unendedBefore = unended();
        window(10);
        CHECK(fake.steps == 0);
        const int before = fake.ticks;
        CHECK(ask(true) && s.stepsHere);
        { const ParkScope park; Sleep(5); }
        CHECK(fake.steps == 0);
        window(20);
        CHECK(fake.steps == 1 && fake.ticksBeforeStep == before && fake.ticks > before && !s.stepAsked);
        fake.can = false;
        window(10);
        const int paused = fake.ticks;
        CHECK(ask(true));
        window(20);
        CHECK(fake.steps == 2 && fake.ticks == paused);
        fake.can = fake.pauses = true;   // a pause from inside the step: no tick after it, and the next step comes all the same
        CHECK(ask(true));
        window(20);
        const int stopped = fake.ticks;
        CHECK(ask(true));
        window(20);
        CHECK(fake.steps == 4 && fake.ticks == stopped);
        fake.pauses = false;
        fake.can = true;
        CHECK(ask(true) && !ask(false) && !s.stepsHere);   // the view goes: what it asked for is not made
        window(10);
        CHECK(fake.steps == 4);
        // behind: after the step the simulation has its share, in which a turn asks for no other; and gives it up once it has caught up
        fake.behind = true;
        CHECK(ask(true));
        Sleep(60);
        window(20);
        CHECK(fake.steps == 5 && s.pace.behind && s.pace.every == kStepMaxMs);   // a turn of 60 ms
        CHECK(ask(true) && !s.stepAsked);
        fake.behind = false;
        window(10);
        CHECK(fake.steps == 5 && ask(true) && s.stepAsked);
        window(10);
        CHECK(fake.steps == 6 && unended() == unendedBefore);   // each tick and each step ended once
    }
    // while the frames go by turns the steps come without one, also while the simulation is paused, at their own pace; a turn that was asked
    // for goes before them; none once the frames stop going by turns
    {
        fake.steps = 0;
        fake.can = false;
        {
            const CityLoop loop;
            {
                const NestScope frame;
                CHECK(CityBeginFrame(true, true) && CityHandStep(true));
                CityEndFrame();
            }
            const std::uint64_t turns = s.turnsTaken;
            Sleep(400);
            CHECK(fake.steps >= 4 && fake.steps <= 14 && s.turnsTaken == turns && !CityLockWanted());
            int taken = 0;
            for (int i = 0; i < 5; ++i) {
                CityAskTurn();
                Sleep(40);   // a step is due by now: it waits for the turn
                const int steps = fake.steps;
                const NestScope frame;
                taken += CityBeginFrame(true, true) && fake.steps == steps;
                CityEndFrame();
            }
            CHECK(taken >= 4);
        }
        const int steps = fake.steps;
        { CityReleaseWindow open; Sleep(80); }
        CHECK(fake.steps == steps);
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
                const CityReleaseWindow window;
                const double limit = Now() + 5000;
                while (works < n && Now() < limit) Sleep(0.5);
            }
            CHECK(works == n);
        };
        const auto answers = [] {
            const CityReleaseWindow window;
            ToolReplyQueue().Run();
        };
        // a turn: this thread has the city, so both at once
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
            const CityReleaseWindow window;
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
            const CityReleaseWindow window;
            refresh();
            refresh();
            CityRefresh(panel.token, work, [&](int n) { ++panel.shown; panel.last = 10 * n; });
        }
        --s.parkDepth;
        made(1);
        { const CityReleaseWindow window; Sleep(10); }
        CHECK(works == 1);
        answers();
        made(2);
        answers();
        { const CityReleaseWindow window; Sleep(10); }
        CHECK(works == 2 && panel.shown == 2 && panel.last == 20);   // as it was wanted last
        // another choice: what is under way is not shown, and the next is asked at once
        ++s.parkDepth;
        {
            const CityReleaseWindow window;
            refresh();
            panel.token.Cancel();
            refresh();
        }
        --s.parkDepth;
        made(4);
        answers();
        { const CityReleaseWindow window; Sleep(10); }
        CHECK(works == 4 && panel.shown == 3 && panel.last == 4);
        CHECK(wrong == 0 && fake.ticks == ticks);
        // with the city and nothing waiting a call is made at once. While a change waits (A), a change and a read made with the city, as in a
        // turn, wait behind it
        std::string city, read;
        ++s.parkDepth;
        {
            const CityReleaseWindow window;
            CityCall(panel.token, [&] { return city += 'A', 0; }, [](int) {});
        }
        CHECK(!CityCallsAtOnce());
        CityCall(panel.token, [&] { return city += 'B', 0; }, [](int) {});
        CityCall(panel.token, [&] { return city; }, [&](const std::string& now) { read = now; });
        CHECK(city.empty() && read.empty());
        fake.HandleToolEvents();   // the turn's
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
            const CityReleaseWindow window;
            CityRefresh(panel.token, work, [&](int n) {
                held(n);
                if (panel.shown == 1) ask();
            });
            ask();
        }
        --s.parkDepth;
        made(1);
        ToolReplyQueue().Run();
        { const CityReleaseWindow window; Sleep(10); }
        CHECK(works == 2 && panel.shown == 2 && panel.last == 2);
        // ... and a refresh made at once is newer than the answer that is still on its way, which is not shown after it
        panel.shown = works = 0;
        ++s.parkDepth;
        {
            const CityReleaseWindow window;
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
            const CityReleaseWindow window;
            CityRefresh(panel.token, work, [&](int) { refresh(); });
            CityRefresh(panel.token, work, [&](int) { panel.shown += 100; });
        }
        --s.parkDepth;
        made(1);
        answers();
        made(2);
        answers();
        { const CityReleaseWindow window; Sleep(10); }
        CHECK(works == 2 && panel.shown == 1);
        // an answer that ends its panel: what was wanted meanwhile is not asked
        auto last = std::make_unique<Panel>();
        works = 0;
        ++s.parkDepth;
        {
            const CityReleaseWindow window;
            CityRefresh(last->token, work, [&](int) { last.reset(); });
            CityRefresh(last->token, work, [](int) {});
        }
        --s.parkDepth;
        made(1);
        answers();
        { const CityReleaseWindow window; Sleep(10); }
        CHECK(works == 1 && !last);
        // what a call holds is let go with the city, never by the thread that asked: no copy of the call is left there
        struct Thing {
            std::atomic<int> gone{0}, without{0};
            void Release() { without += !OwnsCityLock(), ++gone; }
        } thing;
        {
            const CityReleaseWindow window;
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
            queue.Drain([&](const ToolEvent&) { returns(); return false; }, none);   // refused: it waits for a turn
            CHECK(back == 0 && s.toolEvents);
            queue.Drain([](const ToolEvent&) { return true; }, none);
            CHECK(back == 1 && !s.toolEvents && queue.Empty());
            queue.Push({.kind = ToolEventKind::Call, .call = [] {}});
            returns();
            queue.DrainCalls();   // a save's: the last call goes, the answer stays
            CHECK(back == 1 && s.toolEvents);
            queue.Drain([](const ToolEvent&) { return true; }, none);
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
                if (s.toolEvents) queue.Drain([](const ToolEvent&) { return true; }, none), limit = Now() + 2000;
                else if (Now() > limit) lost = true;
            }
            other.join();
            CHECK(!lost && queue.Empty());
            queue.Drain([](const ToolEvent&) { return true; }, none);
        }
        CityCallsWaited() = {};
        fake.can = true;
    }
    // work that was left in pieces runs ahead of the ticks, a turn gets between two pieces, and no step of its own comes while
    // the work holds it
    {
        fake.tickMs = 1.0;
        fake.can = false;
        { CityReleaseWindow window; Sleep(5); }
        fake.ticks = fake.steps = fake.works = fake.worksAfterTick = 0;
        fake.work = 1000;
        fake.holds = true;
        {
            const CityLoop loop;
            {
                const NestScope frame;
                CHECK(CityBeginFrame(true, true) && CityHandStep(true));
                fake.can = true;
                CityEndFrame();
            }
            Sleep(120);
            const int steps = fake.steps;   // the one the turn asked for
            CHECK(fake.works >= 10 && fake.works < 1000 && fake.ticks == 0 && steps <= 1);
            int taken = 0;
            double longest = 0;
            for (int i = 0; i < 5; ++i) {
                const double began = Now();
                const NestScope frame;
                bool turn = CityBeginFrame(true, true);
                for (int tries = 0; !turn && tries < 20; ++tries) {
                    Sleep(1);
                    turn = CityBeginFrame(true, true);
                }
                longest = std::max(longest, Now() - began);
                taken += turn;
                CityEndFrame();
                Sleep(10);
            }
            CHECK(taken == 5 && longest < 500.0 && fake.steps == steps);
            fake.holds = false;
            fake.work = 20;
            Sleep(150);
            CHECK(fake.work == 0 && fake.steps > steps && fake.ticks > 0 && fake.worksAfterTick == 0);
        }
        fake.work = 0;
    }
    // when a turn is wanted: never without a cause; a click at once; the rest at the interval and after the simulation's share, what
    // only waits to be heard less often
    {
        constexpr std::uint32_t held = Bit(TurnCause::Held), later = Bit(TurnCause::Later), input = Bit(TurnCause::Input);
        CHECK(!TurnWanted(0, false, 1e9, 33, 0) && TurnWanted(input, true, 0, 33, 100));
        CHECK(!TurnWanted(input, false, 20, 33, 0) && TurnWanted(input, false, 33, 33, 0) && !TurnWanted(input, false, 33, 33, 20));
        CHECK(!TurnWanted(held, false, 60, 33, 0) && TurnWanted(held, false, 100, 33, 0) && TurnWanted(held | input, false, 60, 33, 0));
        CHECK(!TurnWanted(later, false, 200, 33, 0) && TurnWanted(later, false, 250, 33, 0) && TurnWanted(later | held, false, 100, 33, 0));
        CHECK(!(kPictureCauses & (held | later)) && (kPictureCauses & Bit(TurnCause::Store)));
        CHECK(TurnCauseNames(held | input | Bit(TurnCause::Shake)) == "input+held+shake" && TurnCauseNames(0) == "-");
    }
    // CityExclusive: between two pictures that go by turns it takes the city and gives it back, also nested in another and when left early;
    // in a turn it keeps the turn's end from letting the simulation in; what the mouse sends meanwhile is handled after it
    {
        fake.tickMs = 1.0;
        fake.can = true;
        fake.days = 0;
        const CityLoop loop;
        const auto frame = [](bool wants) {
            const NestScope nest;
            CityBeginFrame(true, wants);
            CityEndFrame();
        };
        frame(false);   // the first has the city still
        CHECK(!OwnsCityLock());
        const auto ticking = [&] {
            const int from = fake.ticks;
            const double limit = Now() + 5000;
            while (fake.ticks < from + 3 && Now() < limit) Sleep(0.5);
            return fake.ticks >= from + 3;
        };
        CHECK(ticking());
        const std::uint64_t waits = s.waits;
        {
            const CityExclusive save("save");
            CHECK(OwnsCityLock());
            const int ticks = fake.ticks, events = fake.events;
            ToolEventQueue().Push({});
            {
                const CityExclusive inner("cheat");
                CHECK(OwnsCityLock());
            }
            CHECK(OwnsCityLock());
            Sleep(30);
            CHECK(fake.ticks == ticks && fake.events == events);
        }
        CHECK(!OwnsCityLock() && s.turns && s.parkDepth == 0 && s.nest == 0 && s.waits == waits);
        CHECK(ticking() && fake.events == 1);
        [] {
            const CityExclusive load("load");
            if (OwnsCityLock()) return;
            std::printf("FAIL line %d: the scope took nothing\n", __LINE__);
            ++failures;
        }();
        CHECK(!OwnsCityLock() && s.parkDepth == 0);
        {   // inside a turn: the picture's free part and the frame's end leave the city where it is
            const NestScope nest;
            for (int i = 0; i < 100 && !CityBeginFrame(true, true); ++i) Sleep(2);
            CHECK(OwnsCityLock());
            {
                const CityExclusive dialog("dialog");
                { const CityFreePart part(true); CHECK(!part.Open()); }
                CHECK(OwnsCityLock());
            }
            CHECK(OwnsCityLock());   // the turn's, not the scope's to give
            CityEndFrame();
            CHECK(!OwnsCityLock());
        }
        {   // the steps come without a turn: the scope takes that away once it has the city, which the simulation thread reads it with
            fake.tickMs = 20.0;
            {
                const NestScope nest;
                for (int i = 0; i < 100 && !CityBeginFrame(true, true); ++i) Sleep(2);
                CHECK(OwnsCityLock());
                CityHandStep(true);
                CityEndFrame();
            }
            static bool before;
            before = false;
            s.beforeHook = [] { before = CityLockData().stepsAlone; };   // the thread is about to go for the city
            fake.busy.store(false, std::memory_order_relaxed);
            for (const double limit = Now() + 5000; !fake.busy.load(std::memory_order_relaxed) && Now() < limit;) Sleep(0.5);
            CHECK(fake.busy.load(std::memory_order_relaxed));
            {
                const CityExclusive save("busy");
                CHECK(before && !s.stepsAlone);
            }
            CHECK(s.stepsAlone);
            s.beforeHook = nullptr;
            // a dialog: its pictures are kept as a turn's are, nothing counts as a wait, and what was sent before it is made first
            fake.busy.store(false, std::memory_order_relaxed);
            for (const double limit = Now() + 5000; !fake.busy.load(std::memory_order_relaxed) && Now() < limit;) Sleep(0.5);
            const std::uint64_t waited = s.waits;
            bool made = false;
            ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [&] { made = OnMainThread(); }});   // a tick runs: this thread is next
            {
                const CityDialog dialog("taxes");
                CHECK(OwnsCityLock() && !s.turns && s.parkDepth == 1 && made);
                { const CityExclusive inner("dialog", true); CHECK(s.turns); { const CityExclusive second("dialog", true); } CHECK(s.turns); }
                CHECK(!s.turns);
                {
                    const NestScope frame;
                    CityEndFrame();   // no frame of the dialog's lets the city go
                    CHECK(OwnsCityLock());
                }
            }
            CHECK(!OwnsCityLock() && s.turns && s.stepsAlone && s.waits == waited);
            {   // the question of a save or a leave, whoever took the city
                const CityExclusive leave("leave");
                { const CityExclusive inner("dialog", true); CHECK(s.turns); }
                CHECK(!s.turns);
            }
            CHECK(!OwnsCityLock() && s.turns);
        }
    }
    // a test script's ways (app/ScriptView.h): its moves and its input come between two pictures, while the city is free; where the view
    // cannot be moved so, the city is taken for the move
    {
        int moved = 0, held = 0, pressed = 0, waited = 2;
        bool free = true;
        const native::ScriptView view{[] {
                                          Sleep(1);   // the display
                                          const NestScope nest;
                                          CityBeginFrame(true, false);
                                          CityEndFrame();
                                      },
                                      [&] { return free; },
                                      [&] { CHECK(!OwnsCityLock()); ++moved; },
                                      [&] { CHECK(OwnsCityLock()); ++held; },
                                      [] { return false; }};
        CHECK(native::MoveScriptView(view, 3) && moved == 3 && held == 0);
        CHECK(OwnsCityLock() && !s.loop);
        free = false;
        CHECK(native::MoveScriptView(view) && moved == 3 && held == 1);
        native::PlayScriptInput(view.frame, [&] { return waited-- > 0; }, [&] { CHECK(!OwnsCityLock()); ++pressed; });
        CHECK(pressed == 1 && waited < 0 && OwnsCityLock() && !s.loop);
    }
    {   // a script's wait for the view's models: the game's own loop, so the city is free between its frames, and the loader is asked with the
        // city only; after the wait one more frame, which has it
        native::g_modelsIn = false;
        int frames = 0, asked = 0;
        const auto frame = [&] {
            const NestScope nest;
            CityBeginFrame(true, false);
            CityEndFrame();
            if (++frames == 3) native::g_modelsIn = true;
        };
        CHECK(native::WaitForModels(frame, [&] { CHECK(OwnsCityLock()); ++asked; return false; }, 10) == 3);
        CHECK(frames == 4 && asked == 1 && OwnsCityLock() && !CityLockData().loop);
        native::g_modelsIn = true;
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
    { CityReleaseWindow window; Sleep(10); }
    CityShutdownRelease();
    CHECK(!CityWorkerExists() && OwnsCityLock());
    { CityReleaseWindow window; CHECK(!window.Open()); }   // quit is final: no window after it
    CityShutdownRelease();                                   // a second call does nothing

    // quit with the worker asleep (no deadline)
    Reset();
    Fake sleeper;
    sleeper.can = false;
    CityStartWorker(SimThreadMode::Normal, &sleeper);
    { CityReleaseWindow window; Sleep(10); }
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
        CityReleaseWindow window;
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

    // nocity and the hand-over, with a paused city: the region screen has the city, lets no release window open and takes no turns or
    // steps; a load that failed keeps it, over an open city too; a load gives it back at the end of its top-level frame, whatever else
    // in that frame would let it go, and the worker makes the first picture; a leave keeps it
    Reset();
    Fake loads;
    loads.can = false;
    CityStartWorker(SimThreadMode::Normal, &loads, false);
    {
        const auto present = [] { const CityReleaseWindow window; return window.Open(); };   // as Present and the nap
        const auto frame = [](bool byTurns, const auto& in) {
            const NestScope nest;
            CityBeginFrame(byTurns, true);
            in();
            CityEndFrame();
            CityHandOver();
        };
        const auto load = [](bool good) {   // as cSC4App::LoadCity: what was open goes first
            const CityExclusive whole("load");
            SetCityUp(false);
            if (good) SetCityUp(true);
        };
        {
            const CityLoop loop;
            const std::uint64_t pictures = s.pictures;
            CHECK(NoCity());
            frame(false, [] {});
            CHECK(!present());
            frame(false, [&] { load(false); });
            Sleep(50);
            CHECK(NoCity() && !present() && s.owner.load() == std::this_thread::get_id() && loads.steps == 0 && s.pictures == pictures);
            frame(false, [&] {
                { const NestScope handler; load(true); CityHandOver(); CHECK(!CityPictureStays()); }
                CHECK(OwnsCityLock() && CityPictureStays());   // not under the feet of what loaded it; its own picture is kept
            });
            CHECK(!NoCity() && !OwnsCityLock());
            const double limit = Now() + 5000;
            while (loads.steps == 0 && Now() < limit) Sleep(0.5);
            CHECK(loads.steps > 0 && loads.ticks == 0);
            present();
            CHECK(!OwnsCityLock() && s.owner.load() != std::this_thread::get_id());   // presenting takes nothing back
            frame(false, [] {});   // a frame that cannot go by turns yet has the city again
            CHECK(OwnsCityLock());
            frame(true, [] {});
            CHECK(!OwnsCityLock());
            load(true);   // another city, from the city: kept until the next frame's end
            CHECK(OwnsCityLock() && !NoCity() && !s.turns);
            { const NestScope nest; CityHandOver(false); CHECK(OwnsCityLock()); }   // ... and while no picture stands to start from
            frame(true, [&] { CHECK(!s.turns); });
            CHECK(!OwnsCityLock());
            {   // a load in a frame that went by turns: an early end of the turn and the picture's free part that follow leave the lock here
                const NestScope nest;
                while (!CityBeginFrame(true, true)) Sleep(1);
                load(true);
                CityEndFrame();
                { const CityFreePart part(true); }
                CHECK(s.owner.load() == std::this_thread::get_id());
                CityHandOver();
                CHECK(!OwnsCityLock());
            }
            { const CityExclusive dialog("dialog"); load(true); }   // ... inside another exclusive use, whose end does not give it back
            CHECK(OwnsCityLock() && !s.turns);
            frame(true, [] {
                { const CityFreePart part(true); }
                CHECK(OwnsCityLock());
            });
            CHECK(!OwnsCityLock());
            load(false);   // back to the region screen
            CHECK(!present() && s.owner.load() == std::this_thread::get_id() && NoCity() && !s.turns && !s.stepsAlone);
            {   // a load that fails over an open city, whose view still stands: no turn, no step for it, no window
                load(true);
                frame(true, [] {});
                load(false);
                const int steps = loads.steps;
                frame(true, [] { CHECK(!CityHandStep(true)); });
                CHECK(OwnsCityLock() && !s.turns && !present());
                Sleep(50);
                CHECK(loads.steps == steps);
            }
            load(true);
            for (const bool byTurns : {true, false}) {   // no picture yet: neither what the frame asks for nor the wait after it lets the worker in
                const int steps = loads.steps, worked = loads.ticks;
                loads.can = true;
                {
                    const NestScope nest;
                    CHECK(CityBeginFrame(byTurns, true) && !CityHandStep(true));
                    CityEndFrame();
                    CityHandOver(false);
                }
                { const CityReleaseWindow window; Sleep(30); }
                CHECK(OwnsCityLock() && loads.steps == steps && loads.ticks == worked && !NoCity());
                loads.can = false;
            }
            frame(true, [] {});
            CHECK(!OwnsCityLock());
            {   // a leave inside a turn: the frame's end leaves the city with the main thread
                const NestScope nest;
                while (!CityBeginFrame(true, true)) Sleep(1);
                { const CityExclusive leave("leave"); SetCityUp(false); }
                CityEndFrame();
                CHECK(OwnsCityLock());
            }
        }
        {   // a tutorial city, the region screen, a plain city (as cSC4App::LoadCity and the screens do it): while the worker is hidden a
            // load hands nothing over; shown again on the region screen it leaves the city with this thread; the plain city's load hands over
            const CityLoop loop;
            const auto screen = [](bool tutorial) {
                const CityExclusive whole("load");
                SetCityUp(false);
                CityHideWorker(tutorial);
                SetCityUp(true);
            };
            frame(false, [&] { screen(true); CHECK(!CityPictureStays()); });
            CHECK(s.owner.load() == std::this_thread::get_id() && !s.turns && CityWorkerHidden());
            frame(false, [] {
                { const CityExclusive leave("leave"); SetCityUp(false); }
                CityHideWorker(false);
            });
            CHECK(s.owner.load() == std::this_thread::get_id() && !s.turns && NoCity() && CityWorkerExists());
            const int steps = loads.steps;
            frame(false, [&] { screen(false); });
            CHECK(!OwnsCityLock());
            const double limit = Now() + 5000;
            while (loads.steps == steps && Now() < limit) Sleep(0.5);
            CHECK(loads.steps > steps);
        }
        load(true);
        {
            const NestScope nest;
            CityHandOver();   // outside the loop (a script's frames): kept, as ever
            CHECK(OwnsCityLock() && !CityPictureStays());
        }
        // a verb that is played (app/ScriptView.h): from its start to its end its frames are the loop's, so its input comes while the
        // city is free; its call on the city is one exclusive use that gives it back; its end waits for what it did
        int waiting = 2;
        {
            const native::PlayedInput played([&] { frame(true, [] {}); }, [&] { return waiting-- > 0; });
            CHECK(!OwnsCityLock());
            { const CityExclusive whole("script"); CHECK(OwnsCityLock()); }
            CHECK(!OwnsCityLock());
        }
        CHECK(waiting < 0 && OwnsCityLock() && !s.loop);
    }
    CityShutdownRelease();
    CHECK(!CityWorkerExists());

    // ---- a tutorial city: the worker hidden ----
    Reset();
    Fake tutorial;
    tutorial.can = false;
    CityHideWorker(true);   // without a thread: nothing
    CHECK(!CityWorkerHidden());
    CityStartWorker(SimThreadMode::Normal, &tutorial);
    const auto released = [](double ms) { CityReleaseWindow window; Sleep(ms); return window.Open(); };
    {
        std::atomic<bool> done{false};
        std::thread other([&] {   // a job's or the sound's thread asks while the switches are made (for SAN=thread)
            [[maybe_unused]] volatile bool active = false;   // the answer is kept, or the compiler drops the read
            while (!done) { CHECK(!OwnsCityLock()); active = SimThreadActive(); Sleep(0.1); }
        });
        const CityLoop loop;
        released(20);   // the worker sleeps with no deadline
        {   // switched in a frame that goes by turns, with what turns leave behind
            const NestScope frame;
            CHECK(CityBeginFrame(true, true) && CityHandStep(true));
            CityAskTurn();
            s.toolEvents = true;
            CityHideWorker(true);
            CHECK(!CityWorkerExists() && CityWorkerHidden() && !SimThreadActive() && OwnsCityLock() && !CityLockWanted());
            CHECK(!s.turns && !s.stepsAlone && !s.stepsHere && !s.stepAsked);
            CityEndFrame();
            CHECK(s.owner.load() == std::this_thread::get_id());   // the city stays
        }
        tutorial.can = true;
        {
            const NestScope frame;
            CHECK(!CityHandStep(true));   // the main thread makes the steps
        }
        CityHideWorker(true);   // a second tutorial city
        CHECK(!released(30) && tutorial.ticks == 0 && tutorial.steps == 0);
        {   // a turn decision made before the switch: no turn, and nothing lets the city go
            const NestScope frame;
            CHECK(CityBeginFrame(true, true) && !s.turns);
            CityEndFrame();
            CHECK(s.owner.load() == std::this_thread::get_id());
            s.turns = true;   // ... nor does the frame's end, whatever was left
            CityEndFrame();
            CHECK(s.owner.load() == std::this_thread::get_id());
            s.turns = false;
            // a window's or a panel's call: at once, from a paint too
            const PaintScope paint(true);
            bool asked = false, answered = false;
            native::AskCity([&] { asked = true; });
            ToolEventQueue().Return([&] { answered = true; });
            CHECK(asked && answered && ToolEventQueue().Empty());
        }
        CityHideWorker(false);
        CHECK(CityWorkerExists() && !CityWorkerHidden() && CitySimThreadMode() == SimThreadMode::Normal && OwnsCityLock());
        const double limit = Now() + 5000;
        {   // the first release wakes it
            CityReleaseWindow window;
            while (tutorial.ticks == 0 && Now() < limit) Sleep(0.5);
        }
        CHECK(tutorial.ticks > 0);
        done = true;
        other.join();
        // CityExclusive across a switch: the city stays with the main thread, and what the scope saved of the turns is dropped
        for (const bool again : {false, true}) {   // hidden in the scope; hidden and shown again in it
            {
                const NestScope frame;
                while (!CityBeginFrame(true, true)) Sleep(0.5);
                CityEndFrame();
            }
            CHECK(s.turns && !OwnsCityLock());   // between two frames that go by turns
            {
                const CityExclusive whole("load");
                CityHideWorker(true);
                if (again) CityHideWorker(false);
            }
            CHECK(s.owner.load() == std::this_thread::get_id() && !s.turns && !s.stepsAlone);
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
    { CityReleaseWindow window; CHECK(!window.Open()); }   // lockstep has no release windows
    {
        NestScope frame;   // the hand-off runs inside Frame()
        { CityFreePart part(true); CHECK(!part.Open()); }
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
