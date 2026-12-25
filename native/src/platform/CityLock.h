// The city lock (built-in mod "simthread", OCB-P5 slice 1): the simulator ticks on its own thread, and one lock guards the
// city's live state.
//  - Rule M: the main thread owns the lock by default. It gives it up only inside a release window (CityReleaseWindow: the
//    swap and its pacing, the nap, the frame-cap wait, simdays' day wait), and only at nesting depth 0: not inside Frame(),
//    an event handler, a modal loop or a park scope. One window opens inside Frame(), at depth 1: its free part (CityFreePart),
//    between the last thing that changes the city's picture and the drawing.
//  - Turns (CityLoop, normal mode, a city view up): in the ordinary loop rule M is turned round. The main thread owns nothing; it
//    asks for a turn (CityAskTurn) and tries for it at the start of a frame (CityBeginFrame), and a frame without one draws what the
//    drawing side has. A turn ends inside the frame, in the picture's free part or at the latest at the frame's end, and is not taken
//    back. Only CityNeed waits: a picture that cannot be drawn without the city, counted by reason. A dialog, a load, a save and a
//    close run inside a turn and keep it until they end.
//  - nocity (start-up, the region screen; SetCityUp): the main thread keeps the city: no release window, no turns, no steps for the
//    thread. A load hands the city over at the end of the loop's top-level frame (CityHandOver), and until then nothing else lets it
//    go; when a city goes the main thread keeps it.
//  - Rule H: the simulation thread holds the lock for one whole tick (cSC4Simulator::OnTick). While the main thread waits for
//    the lock or has asked for a turn, CityLockWanted() is true and the tick ends at its next budget check, through its ordinary exit.
//  - Fairness: a turnstile, so the waiting main thread gets the lock at the very next tick end. After a tick that ended because a turn
//    was asked for, the simulation thread leaves the lock alone until the turn is over, at most kTurnHoldMs. An ask that nobody came
//    for in that time has expired: the ticks run at their full length again until the next one. A try that fails asks at once, so the
//    turn comes at the next frame, unless the turn is a patient one (CityBeginFrame): the tick then runs on until shortly before the
//    next frame asks again, instead of leaving the city to nobody for the rest of a picture. Nothing promises a tick between two
//    turns (the main thread's try may come before the simulation thread wakes); in practice the display's pace leaves room for one.
//  - Steps: the city's animation and its message pump go with the simulation. A turn asks for one (CityHandStep), and between
//    turns the simulation thread makes them at its own pace (CityPace), also while the simulation is paused; the order stays tick,
//    animation, messages. A step ends with the next picture's data, so an ordinary picture needs no turn (platform/TurnCause.h).
//    What a step sends to windows waits for the next turn (gz/cGZMessageServer2.h).
//  - Park (city load, close, region switch, quit): a park scope raises the park depth while the main thread owns the lock; the
//    worker reads it each time it gets the lock and does not tick. What needs the whole city with the simulation stopped goes
//    one named way, CityExclusive: the blocking take and a park.
//  - Quit: CityShutdownRelease (once, never reacquires) and the test-only lockstep hand-off CityLockstepTick are the only other
//    ways the main thread lets go of the lock.
//  - A tutorial city (CityHideWorker): the worker is hidden while the main thread keeps the lock, and all runs as with the mod off.
// With the thread off (the mod off, the Vulkan renderer, SC4_FIXEDSTEP without SC4_SIMTHREAD_LOCKSTEP) no worker exists, the lock
// is never touched, the release windows do nothing and the owner checks are the main-thread checks of platform/MainThread.h.
// Lock order: the city lock, then any other (texture table, sndsys, job pool, message queue, perflog). Timing reads the
// machine's clock (PerfNowMs), never the counted one.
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

#include "platform/DetTrace.h"
#include "platform/MainThread.h"
#include "platform/Painting.h"
#include "platform/PerfLog.h"
#include "platform/SimClock.h"
#include "platform/WaitProbe.h"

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
    virtual void Step() {}                                 // the city's animation pass, its messages and its effects (CityHandStep)
    virtual bool HasWork() { return false; }               // work that a step left over in pieces (the model loader's slice) ...
    virtual void Work() {}                                 // ... one piece of it
    virtual double MsUntilWork() { return -1.0; }          // ... and when the clock alone brings more: the longest sleep; negative: never
    virtual bool HoldsSteps() { return false; }            // ... and no step of its own is wanted until it is done
    virtual void EndTurn() {}                              // once after each Tick, Step and Work, before the lock goes
};

// Why a frame of the ordinary loop waited for the city. Store: the city view has no picture that it can draw again. Frame: the frame
// cannot go by turns any more (CityBeginFrame).
enum class CityNeedReason { Store, Frame, Count };
constexpr double kTurnHoldMs = 50.0;   // the longest the simulation waits for the main thread to come for its turn
constexpr int kPatientTries = 3;        // so many frames in a row a patient turn may fail to get the city; the last one asks at once
constexpr double kStepMs = 1000.0 / 30.0;   // from one step's start to the next: the shortest, and what it is while the simulation keeps up
constexpr double kStepMaxMs = 100.0;   // ... and the longest
constexpr double kStepShare = 0.3;     // of the time, for the steps and the turns, while the simulation is behind its speed

// How the time is shared between the simulation's ticks and what is seen of the city: its steps (the animation) and the turns. While the
// simulation is behind, the next step comes when the last one and the turns before it are kStepShare of the time since it began, but
// never sooner than kStepMs nor later than kStepMaxMs. What a player sees: where a step and its turns cost 10 ms or less (a small or
// middle city, at any speed) the cars move 30 times a second, as smoothly as with time to spare. In a huge city at top speed, where they
// cost 30 ms and more, the cars move 10 times a second and the days get the rest; scrolling and the windows are drawn at the display's
// rate all the same. As soon as the simulation has caught up (a slower speed, a pause) it is 30 times a second again.
// A turn that only the interval asks for (platform/TurnCause.h) keeps away for as long as the turn before and a step after it took, and
// as long again. A click, a drag, the scrolling do not wait for any of this.
// Changed with the city lock held; the main thread reads `until` without it.
struct CityPace {
    std::atomic<double> until{0};   // for the turns
    bool behind = false;
    double stepAt = 0, every = kStepMs;   // the last step's start as planned; from there to the next while behind
    double step = 0, turns = 0;     // what the last step took; the turns since
    void TurnOver(double now, double ms) {
        turns += ms;
        if (behind) until.store(now + std::min(ms + 2 * step, kStepMaxMs), std::memory_order_relaxed);
    }
    void StepOver(double start, double now, bool isBehind) {
        const double late = start - Next();   // a tick ran when it was due: the next one makes up for it
        step = now - start;
        every = std::clamp((turns + step) / kStepShare, kStepMs, kStepMaxMs);
        turns = 0;
        stepAt = late > 0 && late < kStepMaxMs / 2 ? start - late : start;
        SetBehind(isBehind);
    }
    void SetBehind(bool now) {
        behind = now;
        if (!now) until.store(0.0, std::memory_order_relaxed);
    }
    double Left(double now) const { return until.load(std::memory_order_relaxed) - now; }
    double Next() const { return stepAt + (behind ? every : kStepMs); }
    bool StepDue(double now) const { return !behind || now >= Next() - 5.0; }   // for a turn: the step that is about to come follows it
};

struct CityLockState {
    std::mutex city, turn;                     // the lock and its turnstile
    std::atomic<bool> wanted{false};           // the main thread is waiting for the lock
    std::atomic<std::uint64_t> asked{0};       // ... or has asked for a turn and does not wait: that ask's number (0: none)
    std::atomic<bool> toolEvents{false};       // ... or has sent something to the city's tools (platform/ToolEvents.h): no turn, only a gap between two ticks
    std::uint64_t asks = 0;                    // main thread only: the last one's
    int patientTries = 0;                      // main thread only: a patient turn's that failed, in a row
    double standsSince = 0;                    // with the lock held: the simulation left the city for a turn (0: it did not) ...
    std::atomic<std::uint32_t> stoodUs{0};     // ... and how long nobody had it then, since the last frame line
    bool loop = false, turns = false;          // main thread only: inside a CityLoop; this frame, and up to the next, goes by turns
    std::uint64_t pictures = 0, turnsTaken = 0, turnsRefused = 0;       // frames that go by turns, those with one, and tries that failed
    std::uint64_t waits = 0, needs[static_cast<int>(CityNeedReason::Count)] = {};   // blocking takes while frames go by turns, and why
    std::atomic<bool> worker{false};           // a simulation thread exists (from its start to the join at quit) and is not hidden
    std::atomic<std::thread::id> owner{};      // who holds the city lock (empty while nobody does)
    std::atomic<SimThreadMode> mode{SimThreadMode::Off};   // changed by the lock's owner (start, CityHideWorker); any thread reads it
    SimThreadMode hidden = SimThreadMode::Off; // the mode of a hidden worker (CityHideWorker); Off: none is
    std::uint32_t switches = 0;                // main thread only: how often the worker was hidden or shown again
    int nest = 0;                              // the main thread's nesting depth (main thread only)
    int parkDepth = 0;                         // park scopes; read and written with the lock held
    // A tool has asked for a dialog and has no answer yet (platform/ToolEvents.h): no tick, no step. Written with the lock held; the main thread
    // reads it without too, before it takes the city for a save.
    std::atomic<bool> asking{false};
    bool quit = false;                         // persistent once set; with the lock held
    bool stepsAlone = false;                   // with the lock held: ... and come without a turn too (the frames go by turns)
    bool stepsHere = false, stepAsked = false; // with the lock held: the steps are the simulation thread's; one is due (CityHandStep)
    bool cityUp = false, handOver = false;     // the main thread's: a city is up (else nocity; CityStartWorker); its load has yet to give the city back
    std::uint64_t lockstepAsked = 0;           // lockstep requests (with the lock held) ...
    std::uint32_t lockstepTick = 0;            // ... and the tick number each carries
    // the worker's sleep, and what the main thread waits for while it is released (under wakeMutex, which is counted after a sleep too)
    CountedMutex<std::mutex, CountedLockId::Wake> wakeMutex;
    std::condition_variable_any wake, progress;
    bool woken = false;
    std::uint64_t days = 0, lockstepDone = 0;
    std::thread thread;
    std::thread::id mainId, workerId;
    CityWorkerHooks* hooks = nullptr;
    void (*reacquireHook)() = nullptr;         // run each time the main thread gets the lock back (what is left of the upload queue)
    void (*beforeHook)() = nullptr;            // run each time before it goes for the lock, the city still free (the upload queue)
    // perflog: the main thread's wait, release time and the start of its current hold; the worker's last wait and acquisition
    double mainWaitMs = 0, mainReleasedMs = 0, mainHoldSince = 0, workerWaitMs = 0, workerAcquiredAt = 0;
    // ... and all its holds since the last frame line: the finished parts' sum and count, the start of the part that runs now
    double mainHeldMs = 0, mainPartSince = 0;
    std::uint32_t mainHeldParts = 0;
    CityPace pace;
    std::uint64_t acquisitions = 0;            // a sequence number per acquisition (the turnstile's order)
    std::atomic<std::uint32_t> ticksDone{0};   // worker ticks since the last frame line
    bool turnsAround = false;                  // with the lock held: the frames around the CityExclusive that took it go by turns
    int exclusive = 0;                         // CityExclusive scopes alive (the main thread's; lockstep: of the thread that has the city)
    bool ends = false;                         // main thread only: the game ends (CityGameEnds)
    std::atomic<CountedLockId> label{CountedLockId::City};   // what a wait for the main thread's hold, or the one it goes for, counts as (MainGoes, CityNamedScope)
    std::uint64_t mainTakes = 0, unnamedTakes = 0, unnamedFrames = 0;   // main thread only: its takes, those by no name; CityFrameCheck's count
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
// The tick's early end (rule H): an inline relaxed load of a flag that is only ever set while a worker exists.
inline bool CityLockWanted() {
    const CityLockState& s = CityLockData();
    return s.wanted.load(std::memory_order_relaxed) || s.asked.load(std::memory_order_relaxed) != 0 || s.toolEvents.load(std::memory_order_relaxed);
}
// The caller owns the city's live state: it holds the lock, or no worker exists and it is the main thread.
inline bool OwnsCityLock() {
    CityLockState& s = CityLockData();
    if (!s.worker.load(std::memory_order_acquire)) return OnMainThread();
    return s.owner.load(std::memory_order_relaxed) == std::this_thread::get_id();
}
// Whether the simulation has its own thread: only then is a picture drawn between two steps, from rows (render/scene/MovingRow.h).
inline bool CitySimBeside() { return CitySimThreadMode() == SimThreadMode::Normal; }
// Whether there is a simulation thread that makes the city's steps (app/NativeSimThread.cpp).
inline bool CityHasSteps() { return CityWorkerExists() && CitySimThreadMode() == SimThreadMode::Normal; }
// Whether a window's tick does its work on the city itself: in a step, and where none comes (the mod off, lockstep, a tutorial city, a
// dialog); not in a turn, whose steps do it.
inline bool TickHasCity() { return OwnsCityLock() && !(CityLockData().stepsHere && OnMainThread()); }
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
// overlays, the lighting, the effects, the city's components. Only the preparation of a picture may not, nor a paint without a turn.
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

// The named states in which the main thread may have the city (OCB-P5 slice 8, section 4): a named scope, nocity, a load that the loop has
// yet to hand over, and the end of the game.
inline CountedLockId CityStateLabel(const CityLockState& s) {
    if (s.ends) return CountedLockId::Quit;
    return s.mode == SimThreadMode::Lockstep || s.exclusive > 0 || !s.cityUp || s.handOver ? CountedLockId::Exclusive : CountedLockId::City;
}
// Which wait for the city it is that begins now, on either side: the main thread has it, or goes for it, by a name or by none.
inline CountedLockId CityWaitId(const CityLockState& s) {
    return s.mode == SimThreadMode::Lockstep ? CountedLockId::Lockstep : s.label.load(std::memory_order_relaxed);
}

namespace citylock {
// The city has an owner again after the simulation left it for a turn.
inline void EndStand(CityLockState& s) {
    if (s.standsSince > 0) s.stoodUs.fetch_add(static_cast<std::uint32_t>((PerfNowMs() - s.standsSince) * 1000), std::memory_order_relaxed);
    s.standsSince = 0;
}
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
    if (s.label == CountedLockId::City) ++s.unnamedTakes;
    s.mainHoldSince = s.mainPartSince = PerfNowMs();
}
inline void MainHasIt(CityLockState& s) {
    s.wanted.store(false, std::memory_order_relaxed);
    s.asked.store(0, std::memory_order_relaxed);
    s.patientTries = 0;
    EndStand(s);
    MainCame(s);
    if (s.reacquireHook) s.reacquireHook();
}
inline void AcquireMain(CityLockState& s) {
    if (s.beforeHook) s.beforeHook();
    const double asked = PerfNowMs();
    if (s.turns) ++s.waits;
    s.wanted.store(true, std::memory_order_relaxed);
    MainGoes(s);
    Take(s);
    s.mainWaitMs += PerfNowMs() - asked;
    MainHasIt(s);
}
inline bool TryMain(CityLockState& s) {
    if (s.beforeHook) s.beforeHook();
    MainGoes(s);
    if (!s.city.try_lock()) return false;
    s.owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    ++s.acquisitions;
    MainHasIt(s);
    return true;
}
inline double EndMainPart(CityLockState& s) {   // the main thread is about to let the lock go: the time now
    const double now = PerfNowMs();
    s.mainHeldMs += now - s.mainPartSince;
    if (s.stepsHere) s.pace.TurnOver(now, now - s.mainPartSince);
    ++s.mainHeldParts;
    return now;
}
inline void Wake(CityLockState& s) {
    {
        std::lock_guard lock(s.wakeMutex);
        s.woken = true;
    }
    s.wake.notify_all();
}
inline void GiveMain(CityLockState& s) {   // a turn is over: nobody takes the lock back
    s.handOver = false;   // given: a load owes it no longer
    EndMainPart(s);
    Give(s);
    Wake(s);
}
// The simulation thread, after a tick: a turn was asked for, so the lock stays free until the turn is over (its end wakes this).
// Nobody came: that ask expires, but not one made since.
inline void HoldForTurn(CityLockState& s) {
    std::uint64_t ask = s.asked.load(std::memory_order_relaxed);
    if (ask == 0) return;
    std::unique_lock lock(s.wakeMutex);
    const auto over = [&] { return s.asked.load(std::memory_order_relaxed) == 0; };
    if (over()) return;
    const CountedWait wait(CountedLockId::City);   // for the main thread, which does not have it
    if (!s.wake.wait_for(lock, std::chrono::duration<double, std::milli>(kTurnHoldMs), over))
        s.asked.compare_exchange_strong(ask, 0, std::memory_order_relaxed);
}
inline void HandClock(std::thread::id to) {   // lockstep: the counted clock and the trace follow the tick
    SetClockOwner(to);
    SetDetTraceOwner(to);
}

inline void MakeStep(CityLockState& s) {
    s.stepAsked = false;
    StallPoint(StallAt::Sim);
    s.hooks->Step();
    s.hooks->EndTurn();
    s.pace.StepOver(s.workerAcquiredAt, PerfNowMs(), s.hooks->Behind());
}

// The simulation thread's loop. Normal mode: it ticks when the gates are open and the cadence rule says so, else sleeps until a
// deadline or a wake. Lockstep: exactly one tick per request. Quit ends it.
inline void RunWorker() {
    CityLockState& s = CityLockData();
    std::uint32_t number = 0;
    std::uint64_t lockstepSeen = 0;
    for (;;) {
        {
            std::lock_guard lock(s.wakeMutex);
            s.woken = false;   // a wake from here on is seen by the sleep below
        }
        const double asked = PerfNowMs();
        Take(s);
        s.workerAcquiredAt = PerfNowMs();
        s.workerWaitMs = s.workerAcquiredAt - asked;
        EndStand(s);
        if (s.quit) {
            Give(s);
            return;
        }
        if (s.mode == SimThreadMode::Normal && s.parkDepth == 0 && s.toolEvents.load(std::memory_order_relaxed)) s.hooks->HandleToolEvents();   // also while paused
        double sleepMs = -1.0;   // no deadline: until woken
        const bool stands = s.parkDepth != 0 || s.asking;
        if (s.mode == SimThreadMode::Lockstep) {
            if (s.lockstepAsked > lockstepSeen) {
                lockstepSeen = s.lockstepAsked;
                s.hooks->Tick(s.lockstepTick);
                s.hooks->EndTurn();
                HandClock(s.mainId);
                Give(s);
                {
                    std::lock_guard lock(s.wakeMutex);
                    s.lockstepDone = lockstepSeen;
                }
                s.progress.notify_all();
                continue;
            }
        } else if (!stands && s.stepAsked) {   // also while the simulation is paused. Then a tick, not a turn: no HoldForTurn
            MakeStep(s);
            Give(s);
            continue;
        } else if (!stands && s.stepsAlone && PerfNowMs() >= s.pace.Next() && !s.hooks->HoldsSteps()) {
            if (s.asked.load(std::memory_order_relaxed) == 0) MakeStep(s);   // else the turn comes first: it does not wait for a whole step
            if (s.asked.load(std::memory_order_relaxed) != 0) s.standsSince = PerfNowMs();
            Give(s);
            HoldForTurn(s);
            continue;
        } else if (!stands && s.hooks->HasWork()) {   // ahead of the ticks, as when it was one piece; a turn gets in between two
            s.hooks->Work();
            s.hooks->EndTurn();
            if (s.asked.load(std::memory_order_relaxed) != 0) s.standsSince = PerfNowMs();
            Give(s);
            HoldForTurn(s);
            continue;
        } else if (!stands && s.hooks->CanTick()) {
            const double wait = s.hooks->MsUntilTick();
            if (wait <= 0.0) {
                const std::uint32_t days = s.hooks->Tick(++number);
                s.hooks->EndTurn();
                s.ticksDone.fetch_add(1, std::memory_order_relaxed);
                s.pace.SetBehind(s.hooks->Behind());
                if (days) {   // counted before the lock goes: a later window's day wait must not see this day as its own
                    std::lock_guard lock(s.wakeMutex);
                    s.days += days;
                }
                if (s.asked.load(std::memory_order_relaxed) != 0) s.standsSince = PerfNowMs();
                Give(s);
                if (days) s.progress.notify_all();
                HoldForTurn(s);
                continue;
            }
            sleepMs = wait;
        }
        if (s.stepsAlone && !stands) {
            const double step = std::max(s.pace.Next() - PerfNowMs(), 0.1);
            if (sleepMs < 0.0 || step < sleepMs) sleepMs = step;
        }
        if (s.mode == SimThreadMode::Normal && !stands) {   // work that comes due by the clock wakes nobody
            if (const double due = s.hooks->MsUntilWork(); due >= 0.0 && (sleepMs < 0.0 || due < sleepMs)) sleepMs = std::max(due, 0.1);
        }
        Give(s);
        std::unique_lock lock(s.wakeMutex);
        if (sleepMs < 0.0) s.wake.wait(lock, [&] { return s.woken; });
        else s.wake.wait_for(lock, std::chrono::duration<double, std::milli>(sleepMs), [&] { return s.woken; });
    }
}
}  // namespace citylock

// The main thread starts the simulation thread once, after the renderer is chosen; it takes the city lock first and keeps it.
// cityUp false: it starts in nocity, as the game does on its start-up screens (SetCityUp).
inline void CityStartWorker(SimThreadMode mode, CityWorkerHooks* hooks, bool cityUp = true) {
    CityLockState& s = CityLockData();
    if (mode == SimThreadMode::Off || s.worker.load() || !hooks) return;
    s.cityUp = cityUp;
    s.handOver = false;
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

// The main thread's nesting depth: Frame(), an event handler, a modal loop. A release window opens only at depth 0.
struct NestScope {
    NestScope() { ++CityLockData().nest; }
    ~NestScope() { --CityLockData().nest; }
    NestScope(const NestScope&) = delete;
    NestScope& operator=(const NestScope&) = delete;
};

// A lifecycle site (city load, close, obliteration, the screen going): the worker does not tick until it ends. It raises the
// nesting depth too, so nothing inside it (the loading screen's presents) opens a release window.
struct ParkScope {
    ParkScope() {
        ++CityLockData().nest;
        ++CityLockData().parkDepth;
    }
    ~ParkScope() {
        --CityLockData().parkDepth;
        --CityLockData().nest;
    }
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

// The one way for the main thread to have the whole city with the simulation stopped, for what cannot be done beside it: a save,
// a load, leaving the city, quit, obliterate, a dialog, a typed cheat, a tool on the whole terrain, a test script's city verb, a
// running Lua script's tick (app/ScriptTick.h). It is the blocking take (the tick under way ends at its next budget check) and a park
// scope, nothing else. It lasts for the scope, however that is left, and gives back what it took; inside another one, or where this
// thread has the city already, it only parks. SC4_PERFLOG: excl=name with its duration, once a use. Main thread (lockstep: a dialog of
// a tick runs on the worker, which has the city then).
// draws: a dialog's loop (WinMgr::RunModalLoop, the one place), which draws the city. If the frames around the outermost scope go by turns,
// its pictures are kept as a turn's are, whatever scope it is in, and the first frame after it draws the last one again: it does not wait
// for the city.
class CityExclusive {
public:
    explicit CityExclusive(const char* name, bool draws = false) : name_(name) {
        CityLockState& s = CityLockData();
        const bool threaded = s.worker.load(std::memory_order_acquire);
        took_ = threaded && !OwnsCityLock();
        if (took_) {   // it is this thread's as outside the loop: no picture waits for it (waits=)
            const bool turns = std::exchange(s.turns, false);   // the main thread's own
            citylock::AcquireMain(s);
            s.turnsAround = turns;
            alone_ = std::exchange(s.stepsAlone, false);   // the simulation thread reads it while it has the city
            switches_ = s.switches;
        }
        raises_ = draws && s.turnsAround && !s.turns;
        if (raises_) s.turns = true;
        park_.emplace();
        if (threaded && PerfLogOn()) began_ = PerfNowMs();
    }
    ~CityExclusive() {
        if (began_ > 0) PerfNote("excl=%s ms=%.2f", name_, PerfNowMs() - began_);
        park_.reset();
        CityLockState& s = CityLockData();
        if (raises_) s.turns = false;
        const bool turns = took_ && std::exchange(s.turnsAround, false);
        // Quit inside it: the lock is gone for good. The worker hidden inside it (CityHideWorker), shown again or not: the city stays with
        // this thread, and what was saved is of the city before.
        if (!took_ || !s.worker.load(std::memory_order_acquire) || s.switches != switches_) return;
        // nocity (a leave, a load that failed), and a load that the frame has yet to hand over: this thread keeps the lock.
        if (!s.cityUp || s.handOver) return;
        s.turns = turns;
        s.stepsAlone = alone_;
        citylock::GiveMain(s);
    }
    CityExclusive(const CityExclusive&) = delete;
    CityExclusive& operator=(const CityExclusive&) = delete;

private:
    const char* name_;
    bool took_ = false, raises_ = false, alone_ = false;
    std::uint32_t switches_ = 0;
    double began_ = 0;
    std::optional<ParkScope> park_;
    CityNamedScope named_;
};

// The app says when a city comes (a load that succeeded) and when it goes (sc4/AppCity.cpp), inside its CityExclusive scope. In
// nocity, the state on the start-up screens and the region screen, the main thread keeps the lock. Main thread.
inline bool NoCity() { return !CityLockData().cityUp; }
// A load that the loop has yet to hand over: until then the main thread keeps the city, with no window and no step for the simulation thread.
inline bool HandOverDue() { return CityLockData().handOver && CityLockData().loop; }
inline void SetCityUp(bool up) {
    CityLockState& s = CityLockData();
    s.cityUp = s.handOver = up;
    if (up) return;
    s.turns = s.turnsAround = s.stepsAlone = s.stepsHere = s.stepAsked = false;   // nothing of the city that went is left to draw or to step
    s.pace.SetBehind(false);
}

// A release window (R1 to R3): the main thread gives up the city lock for the scope, in normal mode, at depth 0, before quit;
// otherwise it does nothing. Leaving it the main thread takes the lock back (the turnstile) and runs the reacquire hook.
class CityReleaseWindow {
public:
    explicit CityReleaseWindow(int depth = 0) {   // depth 1: CityFreePart
        CityLockState& s = CityLockData();
        open_ = OwnsCityLock() && s.worker.load(std::memory_order_acquire) && s.cityUp && s.mode == SimThreadMode::Normal && s.nest == depth && !s.quit && !HandOverDue() &&
                (depth == 0 || s.parkDepth == 0) && std::this_thread::get_id() == s.mainId;
        if (!open_) return;
        {   // the day wait's baseline, before the worker can run: a day it passes right after the release counts
            std::lock_guard lock(s.wakeMutex);
            days_ = s.days;
        }
        released_ = citylock::EndMainPart(s);
        citylock::Give(s);
        citylock::Wake(s);
    }
    ~CityReleaseWindow() {
        if (!open_) return;
        CityLockState& s = CityLockData();
        if (s.turns && s.nest == 1) return;   // the picture's free part ends the turn
        s.mainReleasedMs += PerfNowMs() - released_;
        citylock::AcquireMain(s);
    }
    bool Open() const { return open_; }
    // simdays' day wait (R3): released until the simulation thread has passed a day since the window opened, or `ms` passed
    void WaitForDay(double ms) {
        if (!open_) return;
        CityLockState& s = CityLockData();
        std::unique_lock lock(s.wakeMutex);
        if (s.days != days_) return;
        const CountedWait wait(CountedLockId::Script);
        s.progress.wait_for(lock, std::chrono::duration<double, std::milli>(ms), [&] { return s.days != days_; });
    }
    CityReleaseWindow(const CityReleaseWindow&) = delete;
    CityReleaseWindow& operator=(const CityReleaseWindow&) = delete;

private:
    bool open_ = false;
    double released_ = 0;
    std::uint64_t days_ = 0;   // the days passed when the window opened (under wakeMutex)
};

// The free part of a frame: the next picture is prepared from copies (render/scene/) while the simulation thread may tick. It opens
// only from Frame() itself: in an event handler, a modal loop, a park scope and lockstep, or with mayOpen false, the same work runs
// with the lock held.
class CityFreePart {
public:
    explicit CityFreePart(bool mayOpen) : window_(mayOpen ? 1 : -1) { tPreparingPicture = true; }
    ~CityFreePart() { tPreparingPicture = false; }   // before the window closes and runs the reacquire hook
    bool Open() const { return window_.Open(); }
    CityFreePart(const CityFreePart&) = delete;
    CityFreePart& operator=(const CityFreePart&) = delete;

private:
    CityReleaseWindow window_;
};

// The ordinary loop (the game's own, and a test script's waits and scrolling): its frames go by turns while a city view is up. The main thread
// has the city again when the scope ends.
class CityLoop {
public:
    CityLoop() {
        CityLockState& s = CityLockData();
        open_ = s.worker.load(std::memory_order_acquire) && s.mode == SimThreadMode::Normal && OwnsCityLock() && s.nest == 0 && s.parkDepth == 0 && !s.loop;
        if (open_) s.loop = true;
    }
    bool Open() const { return open_; }
    ~CityLoop() {
        if (!open_) return;
        CityLockState& s = CityLockData();
        s.loop = s.turns = false;
        if (!OwnsCityLock()) citylock::AcquireMain(s);
        s.stepsAlone = false;
    }
    CityLoop(const CityLoop&) = delete;
    CityLoop& operator=(const CityLoop&) = delete;

private:
    bool open_ = false;
};
// How long a turn that only the interval asks for keeps away (CityPace).
inline double CityShareLeftMs() { return CityLockData().pace.Left(PerfNowMs()); }
inline void CityAskTurn() {
    CityLockState& s = CityLockData();
    s.asked.store(++s.asks, std::memory_order_relaxed);
}
// This picture cannot be drawn without the city: it waits for it, unless it has it. The one wait of the ordinary loop while its
// frames go by turns.
inline void CityNeed(CityNeedReason reason) {
    CityLockState& s = CityLockData();
    if (!s.turns || OwnsCityLock()) return;
    ++s.needs[static_cast<int>(reason)];
    citylock::AcquireMain(s);
}
// The start of a frame. byTurns: a city view is up whose picture can be drawn without the city; else the frame has the city as before.
// True: the city is this thread's. False: no turn was wanted, or the simulation has the city and has been asked. patient: nobody waits for
// what this turn does, so its ask is taken back and the next frame's stands instead, kPatientTries - 1 times in a row.
inline bool CityBeginFrame(bool byTurns, bool wantsTurn, bool patient = false) {
    CityLockState& s = CityLockData();
    // Not with a hidden worker (CityHideWorker) or in nocity, though byTurns may have been decided before the switch; nor before a
    // load's hand-over.
    const bool turns = s.loop && byTurns && s.nest == 1 && s.parkDepth == 0 && s.worker.load(std::memory_order_acquire) && s.cityUp && !s.handOver;
    if (!turns) CityNeed(CityNeedReason::Frame);
    s.turns = turns;
    if (!turns) {
        s.stepsAlone = false;
        return true;
    }
    ++s.pictures;
    if (OwnsCityLock() || (wantsTurn && citylock::TryMain(s))) {
        ++s.turnsTaken;
        return true;
    }
    if (wantsTurn) {
        ++s.turnsRefused;
        if (patient && ++s.patientTries < kPatientTries) {
            s.asked.store(0, std::memory_order_relaxed);
            citylock::Wake(s);   // a tick that has just ended for it
        } else {
            CityAskTurn();
        }
    }
    return false;
}
// The step of the city that a frame's turn owes (its animation pass, then its messages): the simulation thread makes it once the turn is
// over, before it ticks again; none while the simulation has its share (CityPace), where its ticks see to the messages. False (no city view, a frame inside
// something else, the mod off, lockstep): this thread makes it now.
inline bool CityHandStep(bool cityView) {
    CityLockState& s = CityLockData();
    s.stepsHere = cityView && CityWorkerExists() && s.cityUp && !HandOverDue() && s.mode == SimThreadMode::Normal && s.nest == 1 && s.parkDepth == 0;
    s.stepAsked = s.stepsHere && (s.stepAsked || s.pace.StepDue(PerfNowMs()));
    s.stepsAlone = s.stepsHere && s.turns;
    if (!s.stepsHere) s.pace.SetBehind(false);
    return s.stepsHere;
}
inline void CityEndFrame() {
    CityLockState& s = CityLockData();
    if (s.turns && s.nest == 1 && s.worker.load(std::memory_order_acquire) && OwnsCityLock()) citylock::GiveMain(s);
}
// A tutorial city runs the old way, for its windows and tasks touch the city on nearly every event: while hidden, every question here
// answers as with the mod off (no worker, mode Off), and the thread stays as it is, out of the lock that the main thread keeps: it has
// no way to it until a release. Undone by another city, the region screen and quit. The main thread, with the city; what the turns
// left behind goes at both switches. No turn is made or ended while hidden. Without a thread, or a second time, nothing.
inline void CityHideWorker(bool hide) {
    CityLockState& s = CityLockData();
    if (hide == CityWorkerHidden() || (hide && !CityWorkerExists())) return;
    // Both ways: the lock itself is the main thread's. Hidden, the owner checks no longer look at it.
    if (std::this_thread::get_id() != s.mainId || s.owner.load(std::memory_order_relaxed) != std::this_thread::get_id())
        ThreadCheckFail("CityHideWorker without the city");
    ++s.switches;
    s.turns = s.turnsAround = s.stepsAlone = s.stepsHere = s.stepAsked = false;   // turns left set would let the city go at the frame's end
    s.patientTries = 0;
    s.asked.store(0, std::memory_order_relaxed);   // an ask or an event left over would cut every tick short
    s.toolEvents.store(false, std::memory_order_relaxed);
    s.pace.SetBehind(false);
    s.mainHoldSince = s.mainPartSince = PerfNowMs();   // the perf log's: no hold of a whole tutorial
    s.hidden = s.mode.exchange(s.hidden, std::memory_order_relaxed);
    s.worker.store(!hide, std::memory_order_release);
}
// One frame. `ordinary`, its caller says it: one of the game's own loop, not a dialog's or a script verb's. It is counted (counted now, a
// failure once the turns are deleted) if with a city up, and handed over, the main thread had the city in it, by whatever name: when it
// began (the loop's first frame too), by a take at any time, or still at its end.
class CityFrameCheck {
public:
    explicit CityFrameCheck(bool ordinary) {
        CityLockState& s = CityLockData();
        ++s.frames;
        counts_ = ordinary && s.cityUp && !s.handOver && CityWorkerExists() && s.mode == SimThreadMode::Normal;
        had_ = OwnsCityLock();
        takes_ = s.mainTakes;
    }
    ~CityFrameCheck() { --CityLockData().frames; }
    void Ends() const {
        CityLockState& s = CityLockData();
        if (counts_ && s.cityUp && !s.handOver && (had_ || s.mainTakes != takes_ || OwnsCityLock())) ++s.unnamedFrames;
    }
    CityFrameCheck(const CityFrameCheck&) = delete;
    CityFrameCheck& operator=(const CityFrameCheck&) = delete;

private:
    bool counts_ = false, had_ = false;
    std::uint64_t takes_ = 0;
};
// The frame line's last fields: the waits, and " unnamed=FRAMES/TAKES" so far. None in a frame inside another: they stay the outer one's.
inline std::string CityAllWaitFields() {
    const CityLockState& s = CityLockData();
    return TakeLockWaitFields() + " unnamed=" + std::to_string(s.unnamedFrames) + '/' + std::to_string(s.unnamedTakes);
}
inline std::string CityWaitFields() { return CityWorkerExists() && CityLockData().frames <= 1 ? CityAllWaitFields() : std::string(); }

// The game's loop is over: what either side waits for the city from here on is the shutdown's (quit).
inline void CityGameEnds() {
    CityLockData().ends = true;
    if (OwnsCityLock()) citylock::MainGoes(CityLockData());
}

// Whether the picture that is drawn now may be drawn again without the city: in a frame that goes by turns, and in a frame of the
// loop whose hand-over is due, which makes the first such picture while it has the city. (handOver first: it is set only while the
// main thread has the city, and the ones after it are the main thread's.)
inline bool CityPictureStays() {
    const CityLockState& s = CityLockData();
    return s.turns || (s.handOver && s.loop && s.nest == 1 && s.worker.load(std::memory_order_acquire));
}
// The hand-over after a load, at the end of a frame of the ordinary loop, where nothing of the main thread's is left in the city: it
// gives the city back, and the frames go by turns from here on. Outside the loop (and in lockstep) it keeps it, as ever.
// pictureStands false: there is no picture yet that those frames could start from, and a later frame hands over.
inline void CityHandOver(bool pictureStands = true) {
    CityLockState& s = CityLockData();
    // loop: a worker, normal mode. A hidden worker (CityHideWorker) is given nothing: a tutorial city keeps the city with the main thread.
    if (!pictureStands || !s.handOver || !s.loop || !s.worker.load(std::memory_order_acquire) || s.nest != 1 || s.parkDepth != 0 || !OwnsCityLock()) return;
    s.turns = s.stepsHere = s.stepsAlone = true;   // the steps come without a turn: a paused city gets its picture too
    citylock::GiveMain(s);
}
// Quit (R4): once, from the main thread while it owns the lock. Quit and a permanent park are set, the lock is let go for good,
// the worker is woken and joined; afterwards no worker exists (the owner checks take the main-thread path) and the reacquire
// hook runs once on the main thread (the GL context is still alive). A second call does nothing.
inline void CityShutdownRelease() {
    CityLockState& s = CityLockData();
    CityHideWorker(false);   // first: a hidden thread is joined too
    if (!s.worker.load(std::memory_order_acquire)) return;
    const double began = PerfNowMs();
    CityGameEnds();
    s.quit = true;
    s.parkDepth += 1 << 20;
    s.loop = s.turns = false;
    s.asked.store(0, std::memory_order_relaxed);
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
    const std::uint64_t request = ++s.lockstepAsked;
    citylock::HandClock(s.workerId);
    citylock::EndMainPart(s);
    citylock::Give(s);
    citylock::Wake(s);
    {
        std::unique_lock lock(s.wakeMutex);
        CountedWait wait;
        if (s.lockstepDone < request) wait.Begin(CountedLockId::Lockstep);
        s.progress.wait(lock, [&] { return s.lockstepDone >= request; });
    }
    citylock::AcquireMain(s);
    return true;
}

// The frame line's fields (main thread): the wait for the lock, the time released, the current hold, the worker's ticks. heldMs is
// every hold since the last line, heldParts how many (two in an ordinary frame: up to the release at its swap, and after it); stoodMs
// the time the simulation left the city for a turn and the turn had not begun.
struct CityFrameStats {
    double waitMs = 0, holdMs = 0, releasedMs = 0, heldMs = 0, stoodMs = 0;
    std::uint32_t ticks = 0, heldParts = 0;
};
inline CityFrameStats TakeCityFrameStats() {
    CityLockState& s = CityLockData();
    CityFrameStats stats;
    stats.waitMs = s.mainWaitMs;
    stats.releasedMs = s.mainReleasedMs;
    const bool held = OwnsCityLock();   // then it stays held: its next part starts here
    const double now = held ? citylock::EndMainPart(s) : s.mainHoldSince;
    stats.holdMs = now - s.mainHoldSince;
    stats.heldMs = s.mainHeldMs;
    stats.heldParts = s.mainHeldParts;
    s.mainPartSince = now;
    s.mainHeldMs = 0;
    s.mainHeldParts = 0;
    stats.ticks = s.ticksDone.exchange(0, std::memory_order_relaxed);
    stats.stoodMs = s.stoodUs.exchange(0, std::memory_order_relaxed) / 1000.0;
    s.mainWaitMs = s.mainReleasedMs = 0;
    return stats;
}

}  // namespace platform
