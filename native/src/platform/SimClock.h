// The clock and the calendar time the game's simulation reads. Normally the machine's. With SC4_FIXEDSTEP set (test runs) both
// are counted instead, so that a run's state depends on its save and its frames and not on how fast the machine was:
//  - every read of the clock on the main thread moves it on by a fixed step, so work that runs "until N ms have passed" (the
//    simulator's tick budget, the traffic cycle's deadline, the developers' limit timers) does a fixed number of steps;
//  - every frame moves it on by a fixed frame time;
//  - the calendar time starts at a fixed second and follows the counted clock;
//  - cRZVersion::GetSystemMemory reports a fixed amount (the model loader's reach follows the free memory).
// SC4_FIXEDSTEP=1 uses 20 microseconds per read and 16 ms per frame; SC4_FIXEDSTEP=READ_US,FRAME_MS sets both.
// Timing that only goes to a log (PerfLog.h, the debug traces) keeps reading the machine's clock.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>

namespace platform {

struct FixedStepClock {
    bool on = false;
    std::uint64_t readStepNs = 20'000;
    std::uint64_t frameStepNs = 16'000'000;
    std::atomic<std::uint64_t> ns{3'600'000'000'000ull};   // the counted clock starts at one hour
    std::atomic<std::thread::id> owner{};                  // the thread whose reads count (the main thread; the lockstep tick hands it over)
    FixedStepClock() {
        const char* text = std::getenv("SC4_FIXEDSTEP");
        if (!text || !*text || (text[0] == '0' && !text[1])) return;
        on = true;
        unsigned readUs = 0, frameMs = 0;
        if (std::sscanf(text, "%u,%u", &readUs, &frameMs) == 2 && readUs > 0 && frameMs > 0) {
            readStepNs = std::uint64_t(readUs) * 1000;
            frameStepNs = std::uint64_t(frameMs) * 1'000'000;
        }
        owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    }
};

inline FixedStepClock& FixedStepState() {
    static FixedStepClock clock;
    return clock;
}

inline bool FixedStep() { return FixedStepState().on; }
// The lockstep hand-off (platform/CityLock.h): the simulation thread's reads count while it ticks for the waiting frame.
inline void SetClockOwner(std::thread::id owner) { FixedStepState().owner.store(owner, std::memory_order_relaxed); }

// The clock. Fixed-step: a read on the owning thread moves it on by the read step; other threads see it without moving it.
inline std::chrono::steady_clock::time_point ClockNow() {
    FixedStepClock& clock = FixedStepState();
    if (!clock.on) return std::chrono::steady_clock::now();
    std::uint64_t ns = clock.ns.load(std::memory_order_relaxed);
    if (std::this_thread::get_id() == clock.owner.load(std::memory_order_relaxed)) {
        ns += clock.readStepNs;
        clock.ns.store(ns, std::memory_order_relaxed);
    }
    return std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(ns)));
}

// The clock without moving it (what a test script's own waits read).
inline double ClockPeekMs() {
    FixedStepClock& clock = FixedStepState();
    if (!clock.on) return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    return double(clock.ns.load(std::memory_order_relaxed)) / 1.0e6;
}

inline std::uint64_t ClockMicroseconds() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(ClockNow().time_since_epoch()).count());
}

inline std::uint32_t ClockMilliseconds() {
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(ClockNow().time_since_epoch()).count());
}

// Whether a loop that runs "until N ms have passed" reads the clock at this step: the first and then every 16th, so a slice can
// run up to 15 steps over. Fixed-step: every step, as those runs count the reads.
class SliceSteps {
public:
    bool ReadClock() { return (step_++ & 15u) == 0 || FixedStep(); }

private:
    unsigned step_ = 0;
};

// The frame loop, once per frame: the counted clock moves on by the frame time.
inline void FixedStepFrame() {
    FixedStepClock& clock = FixedStepState();
    if (clock.on) clock.ns.fetch_add(clock.frameStepNs, std::memory_order_relaxed);
}

// A wait on the clock (the id generator waits for the next second). Fixed-step: the counted clock moves on instead.
inline void ClockSleep(std::chrono::nanoseconds time) {
    FixedStepClock& clock = FixedStepState();
    if (!clock.on) std::this_thread::sleep_for(time);
    else clock.ns.fetch_add(static_cast<std::uint64_t>(time.count()), std::memory_order_relaxed);
}

// The calendar time (seeds, file stamps, generated ids). Fixed-step: 2001-09-09 01:46:40 UTC plus the counted clock.
inline std::time_t CalendarNow() {
    FixedStepClock& clock = FixedStepState();
    if (!clock.on) return std::time(nullptr);
    return static_cast<std::time_t>(1'000'000'000ull + clock.ns.load(std::memory_order_relaxed) / 1'000'000'000ull);
}

}  // namespace platform
