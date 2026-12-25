// Built-in mod "simthread" (OCB-P5 slice X1): waits are counted, not inferred, and the two stall tests have their stops.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "platform/MainThread.h"
#include "platform/PerfLog.h"

namespace platform {

// The locks whose waits are counted. A new one: an entry here and its name below, the mutex declared as
// CountedMutex<std::mutex, CountedLockId::X> and taken with `std::lock_guard lock(mutex)` (no template argument).
enum class CountedLockId { City, Mail, Messages, Tools, Timers, Count };
inline constexpr const char* kCountedLockNames[] = {"city", "mail", "msg", "tools", "timers"};

// The contended takes of one lock by one side (the main thread; any other) since they were last taken for a frame line.
struct LockTally {
    std::atomic<std::uint32_t> count{0}, longestUs{0};
};
inline LockTally& LockTallyOf(CountedLockId id, bool mainSide) {
    static LockTally tallies[static_cast<int>(CountedLockId::Count)][2];
    return tallies[static_cast<int>(id)][mainSide ? 0 : 1];
}

// Takes the mutexes in order (the city's turnstile is two). If one is not free at the first try this is a contended take, counted once and
// timed. Counted with SC4_PERFLOG only: without it, one test of the cached log pointer and the plain lock.
template <class... Mutex>
void CountedTake(CountedLockId id, Mutex&... mutexes) {
    if (!PerfLogOn()) {
        (mutexes.lock(), ...);
        return;
    }
    double began = -1;
    const auto take = [&began](auto& mutex) {
        if (mutex.try_lock()) return;
        if (began < 0) began = PerfNowMs();
        mutex.lock();
    };
    (take(mutexes), ...);
    if (began < 0) return;
    const auto us = static_cast<std::uint32_t>((PerfNowMs() - began) * 1000);
    LockTally& tally = LockTallyOf(id, OnMainThread());
    tally.count.fetch_add(1, std::memory_order_relaxed);
    std::uint32_t longest = tally.longestUs.load(std::memory_order_relaxed);
    while (us > longest && !tally.longestUs.compare_exchange_weak(longest, us, std::memory_order_relaxed)) {}
}

template <class Mutex, CountedLockId Id>
class CountedMutex {
public:
    void lock() { CountedTake(Id, mutex_); }
    void unlock() { mutex_.unlock(); }
    bool try_lock() { return mutex_.try_lock(); }

private:
    Mutex mutex_;
};

struct LockWait {
    std::uint32_t count = 0;
    double longestMs = 0;
};
inline LockWait TakeLockWait(CountedLockId id, bool mainSide) {   // since the last call
    LockTally& tally = LockTallyOf(id, mainSide);
    return {tally.count.exchange(0, std::memory_order_relaxed), tally.longestUs.exchange(0, std::memory_order_relaxed) / 1000.0};
}
// The frame line's fields: " mainwait=N/MS simwait=N/MS contend=mail.main:N/MS,msg.sim:N/MS" (the city by side, then each small lock and side
// that waited; "contend=-": none).
inline std::string TakeLockWaitFields() {
    const LockWait main = TakeLockWait(CountedLockId::City, true), sim = TakeLockWait(CountedLockId::City, false);
    char text[96];
    std::snprintf(text, sizeof text, " mainwait=%u/%.2f simwait=%u/%.2f contend=", main.count, main.longestMs, sim.count, sim.longestMs);
    std::string out = text;
    const std::size_t none = out.size();
    for (int id = static_cast<int>(CountedLockId::City) + 1; id < static_cast<int>(CountedLockId::Count); ++id)
        for (const bool mainSide : {true, false}) {
            const LockWait wait = TakeLockWait(static_cast<CountedLockId>(id), mainSide);
            if (!wait.count) continue;
            std::snprintf(text, sizeof text, "%s%s.%s:%u/%.2f", out.size() > none ? "," : "", kCountedLockNames[id], mainSide ? "main" : "sim",
                          wait.count, wait.longestMs);
            out += text;
        }
    if (out.size() == none) out += '-';
    return out;
}

// The stall tests' stops, armed by the thread-check build's script verb `stall sim|draw MS` and by the tests; each arming fires once.
// Sim: inside the next step, with the city. Draw: in the next picture that takes a step's, before the drawing confirms that it has it.
enum class StallAt { Sim, Draw };
#if defined(OCB_THREADCHECK)
inline std::atomic<int>& StallArmed(StallAt at) {   // the milliseconds; 0: not armed, or it has begun
    static std::atomic<int> armed[2];
    return armed[static_cast<int>(at)];
}
inline void StallPoint(StallAt at) {
    const int ms = StallArmed(at).exchange(0, std::memory_order_acq_rel);
    if (ms <= 0) return;
    const char* const name = at == StallAt::Sim ? "sim" : "draw";
    PerfNote("stall %s begins, %d ms", name, ms);
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    PerfNote("stall %s ends", name);
}
#else
inline void StallPoint(StallAt) {}
#endif

}  // namespace platform
