// Built-in mod "simthread" (OCB-P5 slice X1): waits are counted, not inferred, and the two stall tests have their stops.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

#include "platform/MainThread.h"
#include "platform/PerfLog.h"

namespace platform {

// What is waited for. City: the other side's hold of the city, by no name. The four behind it are accepted (platform/CityLock.h): the main
// thread has the city by a name (CityExclusive), the game's end, lockstep, a test script's wait for a day. Then the small locks. A new one: an entry at the end
// and its name below, the mutex declared as CountedMutex<std::mutex, CountedLockId::X> and taken with `std::lock_guard lock(mutex)`.
enum class CountedLockId { City, Exclusive, Quit, Lockstep, Script, Mail, Messages, Tools, Timers, Wake, Replies, Posts, General, Textures, TextureKeys, Effects, Count };
inline constexpr const char* kCountedLockNames[] = {"city", "excl", "quit", "lockstep", "script", "mail", "msg", "tools", "timers", "wake",
                                                  "replies", "posts", "general", "textures", "texkeys", "effects"};
static_assert(std::size(kCountedLockNames) == static_cast<std::size_t>(CountedLockId::Count));

struct LockWait {
    std::uint64_t count = 0;
    double longestMs = 0;
};
// The waits of one side (the main thread; any other) for one of those: how many, how many go on, when the oldest of these began and the
// longest that is over, all under the tally's own lock. That lock is the innermost one, held for a few instructions and never while its
// thread blocks; it is taken only with SC4_PERFLOG, when a wait begins or ends and when a line is written. A wait counts from before it
// blocks: one that goes on is in every line until it is over, with its time so far. Several at once: the time so far is the oldest one's
// and stays that until none waits, so a wait that goes on is never shown shorter than it is (longer it may be).
class LockTally {
public:
    double Begin(double now = PerfNowMs()) {
        const std::lock_guard lock(mutex_);
        ++count_;
        oldest_ = waiting_++ == 0 ? now : std::min(oldest_, now);   // one that began earlier may come here later
        return now;
    }
    void End(double began, double now = PerfNowMs()) {
        const std::lock_guard lock(mutex_);
        --waiting_;
        longestMs_ = std::max(longestMs_, now - began);
    }
    template <class Clock = double (*)()>
    LockWait Take(const Clock& clock = PerfNowMs) {   // since the last call
        const std::lock_guard lock(mutex_);
        const double now = clock();   // in here: no wait that is counted began after it
        const LockWait was{count_, std::max(longestMs_, waiting_ ? now - oldest_ : 0.0)};
        count_ = waiting_;   // those that wait now are in the next line too
        longestMs_ = 0;
        return was;
    }

private:
    std::mutex mutex_;
    std::uint64_t count_ = 0, waiting_ = 0;
    double oldest_ = 0, longestMs_ = 0;
};
inline LockTally& LockTallyOf(CountedLockId id, bool mainSide) {
    static LockTally tallies[static_cast<int>(CountedLockId::Count)][2];
    return tallies[static_cast<int>(id)][mainSide ? 0 : 1];
}
inline LockWait TakeLockWait(CountedLockId id, bool mainSide) { return LockTallyOf(id, mainSide).Take(); }

// One wait of this thread, from where it begins to the end of the scope; none: nothing is counted. Begin: for what is no mutex, when the
// condition is not true yet. Lock: a mutex that is not free at the first try. Counted with SC4_PERFLOG only: without it, a test or two of the
// cached log pointer and the plain lock.
class CountedWait {
public:
    CountedWait() = default;
    explicit CountedWait(CountedLockId id) { Begin(id); }
    ~CountedWait() { if (tally_) tally_->End(began_); }
    CountedWait(const CountedWait&) = delete;
    CountedWait& operator=(const CountedWait&) = delete;
    void Begin(CountedLockId id) {
        if (tally_ || !PerfLogOn()) return;
        tally_ = &LockTallyOf(id, OnMainThread());
        began_ = tally_->Begin();
    }
    template <class Mutex, class Which>
    void Lock(Mutex& mutex, Which&& which) {   // which(): the id, asked once it is not free
        if (PerfLogOn()) {
            if (mutex.try_lock()) return;
            Begin(which());
        }
        mutex.lock();
    }

private:
    LockTally* tally_ = nullptr;
    double began_ = 0;
};

// A condition variable on one is a std::condition_variable_any on the CountedMutex itself: taking it again after the sleep counts as any
// other take, the sleep does not.
template <class Mutex, CountedLockId Id>
class CountedMutex {
public:
    void lock() { CountedWait().Lock(mutex_, [] { return Id; }); }
    void unlock() { mutex_.unlock(); }
    bool try_lock() { return mutex_.try_lock(); }

private:
    Mutex mutex_;
};

struct CountedLocksTest;   // holds one of them (scripts/tests/platform_countedlocks_test.cpp)

// The frame line's fields: " mainwait=N/MS simwait=N/MS waitnamed=excl.main:N/MS,... contend=mail.main:N/MS,msg.sim:N/MS": the city by side,
// the accepted waits and the small locks by side ("-": none). MS to a tenth of a microsecond, rounded up: never less than it was.
inline std::string TakeLockWaitFields() {
    const auto text = [](const LockWait& wait) {
        char chars[64];
        std::snprintf(chars, sizeof chars, "%llu/%.4f", static_cast<unsigned long long>(wait.count), std::ceil(wait.longestMs * 1e4) / 1e4);
        return std::string(chars);
    };
    std::string out = " mainwait=" + text(TakeLockWait(CountedLockId::City, true)) + " simwait=" + text(TakeLockWait(CountedLockId::City, false));
    const auto list = [&](const char* label, CountedLockId from, CountedLockId to) {
        std::string all;
        for (int id = static_cast<int>(from); id < static_cast<int>(to); ++id)
            for (const bool mainSide : {true, false})
                if (const LockWait wait = TakeLockWait(static_cast<CountedLockId>(id), mainSide); wait.count)
                    all += (all.empty() ? "" : ",") + std::string(kCountedLockNames[id]) + (mainSide ? ".main:" : ".sim:") + text(wait);
        out += label + (all.empty() ? "-" : all);
    };
    list(" waitnamed=", CountedLockId::Exclusive, CountedLockId::Mail);
    list(" contend=", CountedLockId::Mail, CountedLockId::Count);
    return out;
}

// The stall tests' stops. An armed one runs its body once, on the thread that gets there. Sim: in the next step, with the city. Draw: in the
// next picture that takes a step's, before the drawing confirms that it has it. Armed by the tests and by the thread-check build's script
// verb `stall`; not while one is armed or runs.
enum class StallAt { Sim, Draw };
#if defined(OCB_THREADCHECK)
struct Stall {
    std::function<void()> body;
    std::atomic<bool> armed{false};
};
inline Stall& StallOf(StallAt at) {
    static Stall stalls[2];
    return stalls[static_cast<int>(at)];
}
inline void StallArm(StallAt at, std::function<void()> body) {
    StallOf(at).body = std::move(body);
    StallOf(at).armed.store(true, std::memory_order_release);
}
inline void StallDisarm(StallAt at) { StallOf(at).armed.store(false, std::memory_order_relaxed); }   // it did not get there, and must not any more
inline void StallPoint(StallAt at) {
    if (!StallOf(at).armed.exchange(false, std::memory_order_acquire)) return;
    const char* const name = at == StallAt::Sim ? "sim" : "draw";
    PerfNote("stall %s begins", name);
    StallOf(at).body();
    PerfNote("stall %s ends", name);
}
#else
inline void StallPoint(StallAt) {}
#endif

}  // namespace platform
