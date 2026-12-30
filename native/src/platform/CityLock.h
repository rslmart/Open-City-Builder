// Who may touch the city (built-in mod "simthread", port; OCB-P5): one lock guards all of its live state.
//  - Normal mode: while a city is up it belongs to the simulation thread. That one makes the ticks, the steps (animation, messages, the player's clicks,
//    keys and calls: platform/ToolEvents.h) and at the end of each step the copies that the next picture is drawn from (render/scene/, sc4/Render3D.h).
//    A frame of the main thread draws the newest copies and never waits for the city, nor does the simulation wait for the drawing.
//  - Named takes: what cannot be done beside the simulation takes the whole city with the simulation stopped, by a name of platform/CityNames.h
//    (CityExclusive: the wait for the tick under way, which ends at its next budget check, and a park). There is no other way: a thread-check build
//    stops at a take by no name and at an ordinary frame that begins or ends with the city (CityFrameCheck). A turnstile gives the main
//    thread the lock at the very next end of a tick, step or piece of work.
//  - No city (start-up, the region screen; SetCityUp): the main thread keeps the lock and the simulation thread sleeps. A load ends with the hand-over
//    at the next frame's start (CityHandOver); when a city goes the main thread keeps it.
//  - A tutorial city (CityHideWorker): its windows and tasks touch the city on nearly every event, so the thread is hidden, the main thread keeps
//    the lock, and all runs as with the mod off.
//  - Lockstep (tests, SC4_SIMTHREAD_LOCKSTEP=1 under SC4_FIXEDSTEP): the main thread has the city and hands it over for exactly one tick a frame, so
//    the pictures and saves can be compared with the mod off.
//  - Off (the mod off, the Vulkan renderer, a fixed step without lockstep): no thread exists, the lock is never touched, every question here is one
//    load, and the owner checks are the main-thread checks of platform/MainThread.h.
//  - Quit: CityShutdownRelease, once. The lock goes for good and the thread is joined.
// Lock order: the city lock, then any other (the queues', the textures' ...). Nobody waits for the city, or for the other thread, with one of those
// in hand; no file is read, no record unpacked and no glyph drawn with one that both sides take. Timing reads the machine's clock (PerfNowMs),
// never the counted one.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "platform/CityNames.h"
#include "platform/DetTrace.h"
#include "platform/MainThread.h"
#include "platform/Painting.h"
#include "platform/PerfLog.h"
#include "platform/SimClock.h"
#include "platform/WaitProbe.h"
#include "platform/WakeUp.h"

namespace platform {

enum class SimThreadMode { Off, Normal, Lockstep };

// The eligibility predicate, the one place it is decided: the mod on and the OpenGL driver (the Vulkan driver's textures are
// outside the GL driver's upload queue); normal mode without fixed step, lockstep (tests) with fixed step and
// SC4_SIMTHREAD_LOCKSTEP=1; otherwise off.
inline SimThreadMode SimThreadModeFor(bool modOn, bool fixedStep, bool lockstepEnv, bool rendererIsGL) {
    if (!modOn || !rendererIsGL) return SimThreadMode::Off;
    if (!fixedStep) return SimThreadMode::Normal;
    return lockstepEnv ? SimThreadMode::Lockstep : SimThreadMode::Off;
}

// What the simulation thread does with the lock, supplied by the host (app/NativeSimThread.cpp; a fake in the unit test). Every
// call is made with the lock held.
struct CityWorkerHooks {
    virtual ~CityWorkerHooks() = default;
    virtual bool CanTick() = 0;                            // a simulator is registered and not hidden-paused
    virtual double MsUntilTick() = 0;                      // normal mode, the cadence rule: 0 = tick now, else how long to sleep
    virtual std::uint32_t Tick(std::uint32_t number) = 0;  // one framework tick of the simulator services; the days it passed
    virtual bool Behind() { return false; }                // the simulation has work left that is due
    virtual void HandleToolEvents() {}                     // what waits in platform/ToolEvents.h
    virtual void Step() {}                                 // the city's animation pass, its messages and its effects
    virtual bool HasWork() { return false; }               // work that a step left over in pieces (the model loader's slice) ...
    virtual void Work() {}                                 // ... one piece of it
    virtual double MsUntilWork() { return -1.0; }          // ... and when the clock alone brings more: the longest sleep; negative: never
    virtual bool HoldsSteps() { return false; }            // ... and no step of its own is wanted until it is done
    virtual void EndPart() {}                              // once after each Tick, Step and Work, before the lock goes
};

constexpr double kStepMs = 1000.0 / 30.0;   // from one step's start to the next: the shortest, and what it is while the simulation keeps up
constexpr double kStepMaxMs = 100.0;   // ... and the longest, but for a step that costs more than half of it
constexpr double kAskAgainMs = 250.0;  // from a dialog that could not come to the next try
constexpr double kStepShare = 0.3;     // of the time, for the steps, while the simulation is behind its speed
constexpr double kLentMs = 15.0;       // of waiting work in place of a tick, to the end of its piece: a tick's budget, so the steps come hardly later for it ...
constexpr int kLentMost = 3;           // ... and so many times one after the other

// How the time is shared between the simulation's ticks and what is seen of the city, its steps (the animation). While the simulation is
// behind, the next step comes when the last one is kStepShare of the time since it began, but never sooner than kStepMs nor later than
// kStepMaxMs. What a player sees: where a step costs 10 ms or less (a small or middle city, at any speed) the cars move 30 times a second, as
// smoothly as with time to spare. In a huge city at top speed, where it costs 30 to 50 ms, the cars move 10 times a second and the days get
// the rest; scrolling and the windows are drawn at the display's rate all the same. Where it costs more than half of kStepMaxMs, the next one
// comes twice its cost after its start: the days get half of the time, else they would all but stop. As soon as the simulation has caught up
// (a slower speed, a pause) it is 30 times a second again. A drag or a held key asks for every step at the shortest, a zoom or a turn for one at
// once. A tick that is due goes ahead of that one, and of any after a step that took longer than the shortest, if none has been since the last.
// After a step that took a new view and could not show it (HoldsSteps) the next comes as soon as it can, ahead of a due tick, to show it. Only one
// does: if that one took another view, or another is asked for by then, the pace and the due tick come first, as after any slow step.
// A step's cost is its own: what was made of the tools' events right ahead of it (a click, a call, a whole auto save) only counts as time that the
// ticks did not have, so that a due one goes first (MakeStep).
// While the simulation keeps up (a pause, a slower speed) and a step costs more than kStepMs, the steps follow each other with one tick between,
// and work that waits (the model loader's) would have no time but the steps' own. Such a tick has only idle rounds to fill its budget with, so
// the work takes its place three times of four (CityPace::lends). A tick with work of its own, a press and a step that is asked for lend nothing.
// Read and changed with the city lock held.
struct CityPace {
    bool behind = false;
    bool pressed = false;                 // a press or a key is to be seen: the next step comes at the shortest, whatever holds the others (HoldsSteps)
    bool slow = false, ticked = false;    // the last step took longer than kStepMs (a drag's next is due at once), showed nothing or was followed by work; a tick has been since
    bool served = false;                  // the last step made what was asked for (stepAsked): the next that is asked for waits for its time (StepAtOnce)
    bool left = false;                    // this step could not make it (AskCityStep's caller): it still may come at once
    bool holds = false;                   // the last step's view is not shown yet: the next step comes at the shortest and ahead of a tick
    bool lends = false;                   // the work that is asked for now would take a tick's place: it need not let a due one go first
    int lent = 0;                         // ticks that it has taken one after the other
    double lentMs = 0;                    // ... and its time since the last step
    double stepAt = 0, every = kStepMs;   // the last step's start as planned; from there to the next while behind
    void StepOver(double start, double now, bool isBehind, bool held = false) {
        const bool early = std::exchange(holds, false);           // it came for the view of the one before
        const double late = start - Next(), cost = now - start;   // late: a tick ran when it was due: the next one makes up for it
        const bool dear = cost > kStepMaxMs / 2;                  // ... but not here, where the ticks are to get as long as it took
        every = dear ? 2 * cost : std::clamp(cost / kStepShare, kStepMs, kStepMaxMs);
        stepAt = !dear && late > 0 && late < kStepMaxMs / 2 ? start - late : start;
        behind = isBehind;
        holds = held && !early;
        slow = cost > kStepMs || held;
        ticked = pressed = false;
        lentMs = 0;
    }
    void Lent(double ms, bool due) {   // a piece of work was made in a tick's place; due: the simulation has work by now, its tick goes ahead of the step
        lentMs += ms;
        if (lentMs >= kLentMs && !due) ticked = true, ++lent;
    }
    double Next() const { return stepAt + (behind && !pressed && !holds ? every : kStepMs); }
};

struct CityLockState {
    std::mutex city, turn;                     // the lock and its turnstile
    std::atomic<bool> wanted{false};           // the main thread is waiting for the lock
    std::atomic<bool> toolEvents{false};       // ... or has sent something to the city's tools (platform/ToolEvents.h): only a gap between two ticks
    std::atomic<bool> stepAsked{false};        // a zoom or a turn waits for a step, and one could make it now (AskCityStep)
    std::atomic<bool> worker{false};           // a simulation thread exists (from its start to the join at quit) and is not hidden
    std::atomic<std::thread::id> owner{};      // who holds the city lock (empty while nobody does)
    std::atomic<SimThreadMode> mode{SimThreadMode::Off};   // changed by the lock's owner (start, CityHideWorker); any thread reads it
    SimThreadMode hidden = SimThreadMode::Off; // the mode of a hidden worker (CityHideWorker); Off: none is
    std::uint32_t switches = 0;                // main thread only: how often the city came or went, or the worker was hidden or shown again
    int parkDepth = 0;                         // park scopes; read and written with the lock held
    // A tool has asked for a dialog and has no answer yet (platform/ToolEvents.h): no tick, no step. Written with the lock held; the main thread
    // reads it without too, before it takes the city for a save.
    std::atomic<bool> asking{false};
    bool quit = false;                         // persistent once set; with the lock held
    bool cityUp = false;                       // a city is up, else nocity: the main thread's, written with the lock held
    std::uint64_t lockstepRequests = 0;           // lockstep requests (with the lock held) ...
    std::uint32_t lockstepTick = 0;            // ... and the tick number each carries
    WakeUp wake;                               // the worker's sleep
    // what a test script and the lockstep hand-off wait for (under progressMutex, which is counted after a sleep too)
    CountedMutex<std::mutex, CountedLockId::Progress> progressMutex;
    std::condition_variable_any progress;
    std::uint64_t days = 0, lockstepDone = 0;
    std::thread thread;
    std::thread::id mainId, workerId;
    CityWorkerHooks* hooks = nullptr;
    void (*reacquireHook)() = nullptr;         // run each time the main thread gets the lock back (what is left of the upload queue)
    void (*beforeHook)() = nullptr;            // run each time before it goes for the lock, the city still free (the upload queue)
    // perflog: the main thread's wait and the start of its current hold; the worker's last wait and acquisition
    double mainWaitMs = 0, mainHoldSince = 0, workerWaitMs = 0, workerAcquiredAt = 0;
    double mainWaitAllMs = 0;                  // ... and the main thread's waits since the start
    // ... and all its holds since the last frame line: the finished parts' sum and count, the start of the part that runs now
    double mainHeldMs = 0, mainPartSince = 0;
    std::uint32_t mainHeldParts = 0;
    CityPace pace;
    std::uint64_t acquisitions = 0;            // a sequence number per acquisition (the turnstile's order)
    std::atomic<std::uint32_t> ticksDone{0};   // worker ticks since the last frame line
    int exclusive = 0;                         // CityExclusive scopes alive (the main thread's; lockstep: of the thread that has the city)
    bool ends = false;                         // main thread only: the game ends (CityGameEnds)
    std::atomic<CountedLockId> label{CountedLockId::City};   // what a wait for the main thread's hold, or the one it goes for, counts as (MainGoes, CityNamedScope)
    std::uint64_t mainTakes = 0, unnamedTakes = 0, unnamedFrames = 0;   // main thread only: its takes, those by no name; CityFrameCheck's count
    std::uint64_t pictures = 0;                // ... and those that a picture needed ("picture")
    int frames = 0;                            // main thread only: frames under way, one in the other
};

inline CityLockState& CityLockData() {
    static CityLockState state;
    return state;
}

inline bool CityWorkerExists() { return CityLockData().worker.load(std::memory_order_acquire); }
inline bool CityWorkerHidden() { return CityLockData().hidden != SimThreadMode::Off; }
inline SimThreadMode CitySimThreadMode() { return CityLockData().mode.load(std::memory_order_relaxed); }
inline bool SimThreadActive() { return CitySimThreadMode() != SimThreadMode::Off; }
// The step that is asked for comes now, whatever the pace and the loader say. Only one does: while each step finds another asked for (a turning wheel,
// a held key) they come at the pace, and the ticks keep their share. With the city.
inline bool StepAtOnce(const CityLockState& s) { return s.stepAsked.load(std::memory_order_relaxed) && !s.pace.served; }
// The tick's early end (rule H): inline relaxed loads of flags that are only ever set while a worker exists. Asked by who has the city (StepAtOnce).
inline bool CityLockWanted() {
    const CityLockState& s = CityLockData();
    return s.wanted.load(std::memory_order_relaxed) || s.toolEvents.load(std::memory_order_relaxed) || StepAtOnce(s);
}
// The caller owns the city's live state: it holds the lock, or no worker exists and it is the main thread.
inline bool OwnsCityLock() {
    CityLockState& s = CityLockData();
    if (!s.worker.load(std::memory_order_acquire)) return OnMainThread();
    return s.owner.load(std::memory_order_relaxed) == std::this_thread::get_id();
}
// Whether the simulation has its own thread: only then is a picture drawn between two steps, from rows (render/scene/MovingRow.h).
inline bool CitySimBeside() { return CitySimThreadMode() == SimThreadMode::Normal; }
// Whether there is a simulation thread that makes the city's steps (app/NativeSimThread.cpp), and whether it has a city to make them of. That one
// also inside a named scope, while it stands.
inline bool CityHasSteps() { return CityWorkerExists() && CitySimThreadMode() == SimThreadMode::Normal; }
inline bool CityRunsAlone() { return CityHasSteps() && CityLockData().cityUp; }
// ... and makes them now. (Main thread, or the city's owner.)
inline bool CityStepsNow() { return CityRunsAlone() && CityLockData().parkDepth == 0; }
// Whether a window's tick does its work on the city itself: in a step, and where none comes (the mod off, lockstep, a tutorial city).
inline bool TickHasCity() { return OwnsCityLock() && !(CityRunsAlone() && OnMainThread()); }
inline void SetCityReacquireHook(void (*hook)(), void (*before)() = nullptr) {
    CityLockData().reacquireHook = hook;
    CityLockData().beforeHook = before;
}

// This thread prepares a picture from copies (CityFreePart): it must not reach the city, whoever holds the lock.
inline thread_local bool tPreparingPicture = false;

#if defined(OCB_THREADCHECK)
inline void ThreadCheckFail(const char* what) {
    std::fprintf(stderr, "thread check: %s\n", what);
    std::abort();
}
// SC4_PAINTCHECK=1: such an entry point reached from a paint is listed (platform/Painting.h). Normal mode only: in lockstep the city's
// listeners run inside the paint, as with the mod off.
inline bool NoteCityInPaint(const char* what) {   // true: a paint without the city, only listed
    if (!tPainting || CitySimThreadMode() != SimThreadMode::Normal) return false;
    NotePaintRead(what);
    return PaintReadsListed();
}
// An entry point of live city state (the agents' messages, the occupant and network managers): the caller owns the city lock.
inline void AssertCityOwner(const char* what) {
    const bool listed = NoteCityInPaint(what);
    if (tPreparingPicture) std::fprintf(stderr, "thread check: %s reached while a picture is prepared\n", what);
    else if (OwnsCityLock() || listed) return;
    else std::fprintf(stderr, "thread check: %s reached without the city lock\n", what);
    std::abort();
}
// A read or change of the city that needs no lock of its own (a job's thread may make it for the lock's owner): the terrain, the
// overlays, the lighting, the effects, the city's components. Only the preparation of a picture may not, nor a paint without the city.
// The mark is the thread's own, so jobs that a preparation starts are not covered.
inline void AssertNotPreparing(const char* what) {
    if (tPreparingPicture || (tPainting && CitySimThreadMode() == SimThreadMode::Normal)) AssertCityOwner(what);
}
// The windows, their procedures and the view's tools: the main thread's. (Lockstep: a tick's messages reach them on its thread, as with
// the mod off.)
inline void AssertMainSide(const char* what) {
    if (CitySimThreadMode() != SimThreadMode::Normal || !CityWorkerExists() || OnMainThread()) return;
    std::fprintf(stderr, "thread check: %s reached from the simulation thread\n", what);
    std::abort();
}
// A lifecycle site (city load and close, simulator Init and Shutdown): the lock is owned and the worker is parked.
inline void AssertCityParked(const char* what) {
    CityLockState& s = CityLockData();
    if (!s.worker.load(std::memory_order_acquire)) return;
    if (OwnsCityLock() && s.parkDepth >= 1) return;
    std::fprintf(stderr, "thread check: %s reached with the simulation thread not parked\n", what);
    std::abort();
}
#else
inline void ThreadCheckFail(const char*) {}
inline void AssertCityOwner(const char*) {}
inline void AssertNotPreparing(const char*) {}
inline void AssertMainSide(const char*) {}
inline void AssertCityParked(const char*) {}
#endif

// The named states in which the main thread may have the city: a named scope, nocity, a load that no frame has
// handed over yet (it has the city still), and the end of the game.
inline CountedLockId CityStateLabel(const CityLockState& s) {
    if (s.ends) return CountedLockId::Quit;
    return s.mode == SimThreadMode::Lockstep || s.exclusive > 0 || !s.cityUp || OwnsCityLock() ? CountedLockId::Exclusive : CountedLockId::City;
}
// Which wait for the city it is that begins now, on either side: the main thread has it, or goes for it, by a name or by none.
inline CountedLockId CityWaitId(const CityLockState& s) {
    return s.mode == SimThreadMode::Lockstep ? CountedLockId::Lockstep : s.label.load(std::memory_order_relaxed);
}

namespace citylock {
inline void Take(CityLockState& s) {   // the turnstile: turn, then the lock, then turn goes
    CountedWait wait;   // both are one
    const auto which = [&s] { return CityWaitId(s); };
    wait.Lock(s.turn, which);
    const std::lock_guard<std::mutex> turn(s.turn, std::adopt_lock);
    wait.Lock(s.city, which);
    s.owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    ++s.acquisitions;
}
inline void Give(CityLockState& s) {
    s.owner.store(std::thread::id(), std::memory_order_relaxed);
    s.city.unlock();
}
// Every way by which the main thread becomes owner: MainGoes before its take, MainCame after it.
inline void MainGoes(CityLockState& s) { s.label.store(CityStateLabel(s), std::memory_order_relaxed); }
inline void MainCame(CityLockState& s) {
    ++s.mainTakes;
    tWaitsForNone = false;   // no ordinary picture any more
    if (s.label == CountedLockId::City) ++s.unnamedTakes, ThreadCheckFail("the main thread took the city by no name (platform/CityNames.h)");
    s.mainHoldSince = s.mainPartSince = PerfNowMs();
}
inline void MainHasIt(CityLockState& s) {
    s.wanted.store(false, std::memory_order_relaxed);
    MainCame(s);
    if (s.reacquireHook) s.reacquireHook();
}
inline void AcquireMain(CityLockState& s) {
    if (s.beforeHook) s.beforeHook();
    const double asked = PerfNowMs();
    s.wanted.store(true, std::memory_order_relaxed);
    MainGoes(s);
    Take(s);
    const double waited = PerfNowMs() - asked;
    s.mainWaitMs += waited;
    s.mainWaitAllMs += waited;
    MainHasIt(s);
}
inline double EndMainPart(CityLockState& s) {   // the main thread is about to let the lock go: the time now
    const double now = PerfNowMs();
    s.mainHeldMs += now - s.mainPartSince;
    ++s.mainHeldParts;
    return now;
}
inline void Wake(CityLockState& s) { s.wake.Wake(); }
inline void GiveMain(CityLockState& s) {   // nobody takes the lock back
    EndMainPart(s);
    Give(s);
    Wake(s);
}
inline void HandClock(std::thread::id to) {   // lockstep: the counted clock and the trace follow the tick
    SetClockOwner(to);
    SetDetTraceOwner(to);
}

inline void MakeStep(CityLockState& s) {
    const double start = PerfNowMs();   // not workerAcquiredAt: a save of two seconds in between (HandleToolEvents) would put the next step off by four
    StallPoint(StallAt::Sim);
    const bool asked = s.stepAsked.exchange(false, std::memory_order_relaxed);   // before the step looks for it: what is asked from here on sets it again
    tWaitsForNone = true;
    s.hooks->Step();
    tWaitsForNone = false;
    s.hooks->EndPart();
    const double now = PerfNowMs();
    s.pace.StepOver(start, now, s.hooks->Behind(), s.hooks->HoldsSteps());
    if (now - s.workerAcquiredAt > kStepMs) s.pace.slow = true;
    if (!std::exchange(s.pace.left, false)) s.pace.served = asked;
}

// The simulation thread's loop. Normal mode: it ticks when the gates are open and the cadence rule says so, else sleeps until a
// deadline or a wake. Lockstep: exactly one tick per request. Quit ends it.
inline void RunWorker() {
    CityLockState& s = CityLockData();
    std::uint32_t number = 0;
    std::uint64_t lockstepSeen = 0;
    for (;;) {
        s.wake.Forget();   // a wake from here on ends the sleep below
        const double asked = PerfNowMs();
        Take(s);
        s.workerAcquiredAt = PerfNowMs();
        s.workerWaitMs = s.workerAcquiredAt - asked;
        if (s.quit) {
            Give(s);
            return;
        }
        if (s.mode == SimThreadMode::Normal && s.parkDepth == 0 && s.toolEvents.load(std::memory_order_relaxed)) s.hooks->HandleToolEvents();   // also while paused
        double sleepMs = -1.0;   // no deadline: until woken
        const bool stands = s.parkDepth != 0 || s.asking;
        if (s.stepAsked.load(std::memory_order_relaxed)) s.pace.holds = false;   // the next step takes another view: it would not show this one
        const bool stepDue = s.mode == SimThreadMode::Normal && !stands && s.cityUp &&   // also while the simulation is paused
                             (StepAtOnce(s) || (PerfNowMs() >= s.pace.Next() && (s.pace.pressed || !s.hooks->HoldsSteps())));
        const bool tickFirst = stepDue && !s.pace.ticked && !s.pace.holds && (s.pace.slow || StepAtOnce(s)) && s.hooks->CanTick() && s.hooks->MsUntilTick() <= 0.0;
        s.pace.lends = tickFirst && !s.pace.pressed && !StepAtOnce(s) && s.pace.lent < kLentMost && !s.hooks->Behind();
        if (s.mode == SimThreadMode::Lockstep) {
            if (s.lockstepRequests > lockstepSeen) {
                lockstepSeen = s.lockstepRequests;
                s.hooks->Tick(s.lockstepTick);
                s.hooks->EndPart();
                HandClock(s.mainId);
                Give(s);
                {
                    std::lock_guard lock(s.progressMutex);
                    s.lockstepDone = lockstepSeen;
                }
                s.progress.notify_all();
                continue;
            }
        } else if (stepDue && !tickFirst) {
            MakeStep(s);
            Give(s);
            continue;
        } else if (!stands && (!tickFirst || s.pace.lends) && s.hooks->HasWork()) {   // ahead of the ticks, as when it was one piece; the main thread gets in between two
            s.hooks->Work();
            s.hooks->EndPart();
            if (s.pace.lends) s.pace.Lent(PerfNowMs() - s.workerAcquiredAt, s.hooks->Behind());
            if (s.pace.pressed) s.pace.slow = true;   // it took a drag's time between two steps, which was the tick's
            Give(s);
            continue;
        } else if (!stands && s.hooks->CanTick()) {
            const double wait = s.hooks->MsUntilTick();
            if (wait <= 0.0) {
                const std::uint32_t days = s.hooks->Tick(++number);
                s.hooks->EndPart();
                s.ticksDone.fetch_add(1, std::memory_order_relaxed);
                s.pace.behind = s.hooks->Behind();
                s.pace.ticked = true;
                s.pace.lent = 0;
                if (days) {   // counted before the lock goes: a later day wait must not see this day as its own
                    std::lock_guard lock(s.progressMutex);
                    s.days += days;
                }
                Give(s);
                if (days) s.progress.notify_all();
                continue;
            }
            sleepMs = wait;
        }
        if (s.mode == SimThreadMode::Normal && s.cityUp && !stands) {
            const double step = std::max(s.pace.Next() - PerfNowMs(), 0.1);
            if (sleepMs < 0.0 || step < sleepMs) sleepMs = step;
        }
        if (s.mode == SimThreadMode::Normal && !stands) {   // work that comes due by the clock wakes nobody
            if (const double due = s.hooks->MsUntilWork(); due >= 0.0 && (sleepMs < 0.0 || due < sleepMs)) sleepMs = std::max(due, 0.1);
        }
        Give(s);
        s.wake.Sleep(sleepMs);
    }
}
}  // namespace citylock

// A zoom or a turn waits that a step could make now, or none does (sc4/Render3D.cpp). Any thread, by which what is asked changes. Nothing where no
// step comes: the mod off, lockstep, a tutorial city, no city.
inline void AskCityStep(bool asked) {
    if (!CityRunsAlone()) return;
    CityLockData().stepAsked.store(asked, std::memory_order_relaxed);
    if (asked) citylock::Wake(CityLockData());
}

// The main thread starts the simulation thread once, after the renderer is chosen; it takes the city lock first and keeps it.
// cityUp false: it starts in nocity, as the game does on its start-up screens (SetCityUp).
inline void CityStartWorker(SimThreadMode mode, CityWorkerHooks* hooks, bool cityUp = true) {
    CityLockState& s = CityLockData();
    if (mode == SimThreadMode::Off || s.worker.load() || !hooks) return;
    s.cityUp = cityUp;
    s.mode = mode;
    s.hooks = hooks;
    s.mainId = std::this_thread::get_id();
    citylock::MainGoes(s);
    citylock::Take(s);
    citylock::MainCame(s);
    s.worker.store(true, std::memory_order_release);
    s.thread = std::thread(citylock::RunWorker);
    s.workerId = s.thread.get_id();
}

// A lifecycle site (city load, close, obliteration, the screen going): the worker does not tick until it ends.
struct ParkScope {
    ParkScope() { ++CityLockData().parkDepth; }
    ~ParkScope() { --CityLockData().parkDepth; }
    ParkScope(const ParkScope&) = delete;
    ParkScope& operator=(const ParkScope&) = delete;
};

// A named scope is alive (CityStateLabel): from before its take to after its release. The hold's label goes with it, also where this
// thread has the city already: whoever comes for the city in that time waits for a named hold, and afterwards for what the state says (a
// load's or a leave's hold goes on, by that name).
struct CityNamedScope {
    CityNamedScope() {
        ++CityLockData().exclusive;
        CityLockData().label.store(CountedLockId::Exclusive, std::memory_order_relaxed);
    }
    ~CityNamedScope() {
        --CityLockData().exclusive;
        citylock::MainGoes(CityLockData());
    }
    CityNamedScope(const CityNamedScope&) = delete;
    CityNamedScope& operator=(const CityNamedScope&) = delete;
};

// The one way for the main thread to have the whole city with the simulation stopped, for what cannot be done beside it: the names are those of
// platform/CityNames.h. It is the blocking take (the tick under way ends at its next budget check) and a park
// scope, nothing else. It lasts for the scope, however that is left, and gives back what it took; inside another one, or where this
// thread has the city already, it only parks. SC4_PERFLOG: excl=name, how long it waited for the city and how long it had it (ms=), once a use,
// of one inside another only the outer. Main thread (lockstep: a dialog of a tick runs on the worker, which has the city then).
// Inside it the picture is kept as ever, so that the first frame after it draws the last one again.
class CityExclusive {
public:
    explicit CityExclusive(CityName name) : name_(name) {
        if (!name) ThreadCheckFail("a named take of the city without a name (platform/CityNames.h)");
        CityLockState& s = CityLockData();
        const bool threaded = s.worker.load(std::memory_order_acquire), timed = threaded && s.exclusive == 1 && PerfLogOn();   // 1: named_ alone
        if (timed) goes_ = PerfNowMs();
        took_ = threaded && !OwnsCityLock();
        if (took_) citylock::AcquireMain(s);
        if (took_ && name == "picture") ++s.pictures;
        switches_ = s.switches;
        park_.emplace();
        if (timed) began_ = PerfNowMs();
    }
    ~CityExclusive() {
        if (began_ > 0) PerfNote("excl=%s wait=%.2f ms=%.2f", name_.Text(), began_ - goes_, PerfNowMs() - began_);
        park_.reset();
        if (Gives()) citylock::GiveMain(CityLockData());
    }
    // Whether its end gives the city back. Not after quit inside it: the lock is gone for good. Nor if the city went or another came (nocity, or a
    // load that a frame has yet to hand over), or the worker was hidden inside it (CityHideWorker), shown again or not: then this thread keeps it.
    bool Gives() const { return took_ && CityWorkerExists() && CityLockData().switches == switches_; }
    CityExclusive(const CityExclusive&) = delete;
    CityExclusive& operator=(const CityExclusive&) = delete;

private:
    CityName name_;
    bool took_ = false;
    std::uint32_t switches_ = 0;
    double goes_ = 0, began_ = 0;
    std::optional<ParkScope> park_;
    CityNamedScope named_;
};

// The app says when a city comes (a load that succeeded) and when it goes (sc4/AppCity.cpp), inside its CityExclusive scope. In
// nocity, the state on the start-up screens and the region screen, the main thread keeps the lock. Main thread.
inline bool NoCity() { return !CityLockData().cityUp; }
inline void SetCityUp(bool up) {
    CityLockState& s = CityLockData();
    s.cityUp = up;
    s.stepAsked.store(false, std::memory_order_relaxed);
    ++s.switches;
    if (!up) s.pace.behind = s.pace.holds = false;
}

// A test script's day wait (simdays), without the city: the days that the simulation thread has passed so far, and the wait until there are
// more than `seen`, or `ms` passed.
inline std::uint64_t CityDays() {
    CityLockState& s = CityLockData();
    const std::lock_guard lock(s.progressMutex);
    return s.days;
}
inline void CityWaitForDay(std::uint64_t seen, double ms) {
    CityLockState& s = CityLockData();
    std::unique_lock lock(s.progressMutex);
    if (s.days != seen) return;
    const CountedWait wait(CountedLockId::Script);
    s.progress.wait_for(lock, std::chrono::duration<double, std::milli>(ms), [&] { return s.days != seen; });
}

// The part of a picture that is prepared or drawn from copies (render/scene/) alone: it must not reach the city, whoever has it.
struct CityFreePart {
    CityFreePart() { tPreparingPicture = true; }
    ~CityFreePart() { tPreparingPicture = false; }
    CityFreePart(const CityFreePart&) = delete;
    CityFreePart& operator=(const CityFreePart&) = delete;
};

// A tutorial city runs the old way, for its windows and tasks touch the city on nearly every event: while hidden, every question here
// answers as with the mod off (no worker, mode Off), and the thread stays as it is, out of the lock that the main thread keeps: it has
// no way to it until it is given. Undone by another city, the region screen and quit. The main thread, with the city. Without a thread, or a
// second time, nothing.
inline void CityHideWorker(bool hide) {
    CityLockState& s = CityLockData();
    if (hide == CityWorkerHidden() || (hide && !CityWorkerExists())) return;
    // Both ways: the lock itself is the main thread's. Hidden, the owner checks no longer look at it.
    if (std::this_thread::get_id() != s.mainId || s.owner.load(std::memory_order_relaxed) != std::this_thread::get_id())
        ThreadCheckFail("CityHideWorker without the city");
    ++s.switches;
    s.toolEvents.store(false, std::memory_order_relaxed);   // an event left over would cut every tick short
    s.stepAsked.store(false, std::memory_order_relaxed);
    s.pace.behind = false;
    s.mainHoldSince = s.mainPartSince = PerfNowMs();   // the perf log's: no hold of a whole tutorial
    s.hidden = s.mode.exchange(s.hidden, std::memory_order_relaxed);
    s.worker.store(!hide, std::memory_order_release);
}
// One frame. `ordinary`, its caller says it: one of the game's own loop, not a dialog's or a script verb's. With a city up it begins
// and ends without the city, unless one came or went in it, and takes it only by a name: else it is counted (unnamed=), and a thread-check build stops.
class CityFrameCheck {
public:
    explicit CityFrameCheck(bool ordinary) {
        CityLockState& s = CityLockData();
        ++s.frames;
        counts_ = ordinary && s.cityUp && CityWorkerExists() && s.mode == SimThreadMode::Normal;
        had_ = OwnsCityLock();
        takes_ = s.unnamedTakes;
        switches_ = s.switches;
        waits_ = std::exchange(tWaitsForNone, counts_ && !had_);
    }
    ~CityFrameCheck() { --CityLockData().frames, tWaitsForNone = waits_; }
    void Ends() const {
        CityLockState& s = CityLockData();
        if (!counts_ || !s.cityUp) return;
        const bool had = (had_ || OwnsCityLock()) && s.switches == switches_;
        if (had || s.unnamedTakes != takes_) ++s.unnamedFrames, ThreadCheckFail("an ordinary frame had the city outside of a named take");
    }
    CityFrameCheck(const CityFrameCheck&) = delete;
    CityFrameCheck& operator=(const CityFrameCheck&) = delete;

private:
    bool counts_ = false, had_ = false, waits_ = false;
    std::uint64_t takes_ = 0;
    std::uint32_t switches_ = 0;
};
// The frame line's last fields: the waits, " unnamed=FRAMES/TAKES" so far (0/0: it cannot be otherwise), and " pictures=TAKES", those for a picture.
// None in a frame inside another: they stay the outer one's.
inline std::string CityAllWaitFields() {
    const CityLockState& s = CityLockData();
    return TakeLockWaitFields() + " unnamed=" + std::to_string(s.unnamedFrames) + '/' + std::to_string(s.unnamedTakes) + " pictures=" + std::to_string(s.pictures);
}
inline std::string CityWaitFields() { return CityWorkerExists() && CityLockData().frames <= 1 ? CityAllWaitFields() : std::string(); }

// The game's loop is over: what either side waits for the city from here on is the shutdown's (quit).
inline void CityGameEnds() {
    CityLockData().ends = true;
    if (OwnsCityLock()) citylock::MainGoes(CityLockData());
}

// The hand-over after a load, in a frame, where nothing of the main thread's is left in the city: it gives the city to the simulation thread.
// Inside a named scope (and in lockstep, nocity, or with a hidden worker) it keeps it, as ever. ready: the last that is done with the city, only
// if it goes. True: it went.
template <class Ready>
bool CityHandOver(const Ready& ready) {
    CityLockState& s = CityLockData();
    if (!CityStepsNow() || s.exclusive > 0 || !OwnsCityLock()) return false;
    ready();
    citylock::GiveMain(s);
    return true;
}
// Quit (R4): once, from the main thread, which takes the lock if it has not got it. Quit and a permanent park are set, the lock is let go for good,
// the worker is woken and joined; afterwards no worker exists (the owner checks take the main-thread path) and the reacquire
// hook runs once on the main thread (the GL context is still alive). A second call does nothing.
inline void CityShutdownRelease() {
    CityLockState& s = CityLockData();
    CityHideWorker(false);   // first: a hidden thread is joined too
    if (!s.worker.load(std::memory_order_acquire)) return;
    const double began = PerfNowMs();
    CityGameEnds();
    if (!OwnsCityLock()) citylock::AcquireMain(s);
    s.quit = true;
    s.parkDepth += 1 << 20;
    citylock::Give(s);
    citylock::Wake(s);
    {
        const CountedWait wait(CountedLockId::Quit);
        s.thread.join();
    }
    s.worker.store(false, std::memory_order_release);
    if (PerfLogOn()) {
        PerfNote("excl=quit ms=%.2f", PerfNowMs() - began);   // the exclusive use that never ends
        PerfNote("end%s", CityAllWaitFields().c_str());       // what was waited for since the last frame's line
    }
    if (s.reacquireHook) s.reacquireHook();
}

// The lockstep hand-off (tests: SC4_SIMTHREAD_LOCKSTEP=1 under SC4_FIXEDSTEP), in place of the frame's tick: one request, the
// counted clock handed to the worker, the lock let go; the frame waits for that tick, then takes the lock back. Refused (false)
// outside lockstep mode, off the main thread, parked or after quit; with no simulator registered it does nothing (true), as the
// serial tick would tick nothing.
inline bool CityLockstepTick(std::uint32_t number, bool simulatorRegistered) {
    CityLockState& s = CityLockData();
    if (!s.worker.load(std::memory_order_acquire) || s.mode != SimThreadMode::Lockstep || std::this_thread::get_id() != s.mainId ||
        s.parkDepth != 0 || s.quit)
        return false;
    if (!simulatorRegistered) return true;
    s.lockstepTick = number;
    const std::uint64_t request = ++s.lockstepRequests;
    citylock::HandClock(s.workerId);
    citylock::EndMainPart(s);
    citylock::Give(s);
    citylock::Wake(s);
    {
        std::unique_lock lock(s.progressMutex);
        CountedWait wait;
        if (s.lockstepDone < request) wait.Begin(CountedLockId::Lockstep);
        s.progress.wait(lock, [&] { return s.lockstepDone >= request; });
    }
    citylock::AcquireMain(s);
    return true;
}

// The frame line's fields (main thread): the wait for the lock, the current hold, the worker's ticks. heldMs is every hold
// since the last line, heldParts how many.
struct CityFrameStats {
    double waitMs = 0, holdMs = 0, heldMs = 0;
    std::uint32_t ticks = 0, heldParts = 0;
};
inline CityFrameStats TakeCityFrameStats() {
    CityLockState& s = CityLockData();
    CityFrameStats stats;
    stats.waitMs = s.mainWaitMs;
    const bool held = OwnsCityLock();   // then it stays held: its next part starts here
    const double now = held ? citylock::EndMainPart(s) : s.mainHoldSince;
    stats.holdMs = now - s.mainHoldSince;
    stats.heldMs = s.mainHeldMs;
    stats.heldParts = s.mainHeldParts;
    s.mainPartSince = now;
    s.mainHeldMs = 0;
    s.mainHeldParts = 0;
    stats.ticks = s.ticksDone.exchange(0, std::memory_order_relaxed);
    s.mainWaitMs = 0;
    return stats;
}

}  // namespace platform
