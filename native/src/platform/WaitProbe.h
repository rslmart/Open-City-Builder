// Built-in mod "simthread" (OCB-P5 slice X1): waits are counted, not inferred, and the two stall tests have their stops.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

#include "platform/MainThread.h"
#include "platform/PerfLog.h"

namespace platform {

// What is waited for. City: the other side's hold of the city, by no name. The three behind it are accepted (platform/CityLock.h): the main
// thread has the city by a name (CityExclusive), lockstep, a test script's wait for a day. Then the small locks. A new one: an entry at the end
// and its name below, the mutex declared as CountedMutex<std::mutex, CountedLockId::X> and taken with `std::lock_guard lock(mutex)`.
enum class CountedLockId { City, Exclusive, Lockstep, Script, Mail, Messages, Tools, Timers, Wake, Count };
inline constexpr const char* kCountedLockNames[] = {"city", "excl", "lockstep", "script", "mail", "msg", "tools", "timers", "wake"};
static_assert(std::size(kCountedLockNames) == static_cast<std::size_t>(CountedLockId::Count));

struct LockWait {
    std::uint32_t count = 0;
    double longestMs = 0;
};
// The waits of one side (the main thread; any other) for one of those. One word, so that a line has the number, the longest and what still
// goes on of one moment. A wait counts from before it blocks: one that goes on is in every line until it is over, with its time so far.
class LockTally {
public:
    double Begin() {
        const double now = PerfNowMs();
        Change([&](Word& word) {
            if (word.waiting++ == 0) since_.store(now, std::memory_order_relaxed);   // several wait: the first one's
            word.count += word.count != 0xffff;
        });
        return now;
    }
    void End(double began) {
        const auto us = static_cast<std::uint32_t>((PerfNowMs() - began) * 1000);
        Change([&](Word& word) {
            --word.waiting;
            word.longestUs = std::max(word.longestUs, us);
        });
    }
    LockWait Take() {   // since the last call
        const Word was = Change([](Word& word) { word = {0, word.waiting, word.waiting}; });
        const double going = was.waiting ? PerfNowMs() - since_.load(std::memory_order_relaxed) : 0;
        return {was.count, std::max(was.longestUs / 1000.0, going)};
    }

private:
    struct Word { std::uint32_t longestUs; std::uint16_t count, waiting; };   // count: those that wait now too
    template <class To>
    Word Change(To&& to) {
        Word was = word_.load(), next;
        do to(next = was); while (!word_.compare_exchange_weak(was, next));
        return was;
    }
    std::atomic<Word> word_{};
    std::atomic<double> since_{0};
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

template <class Mutex, CountedLockId Id>
class CountedMutex {
public:
    void lock() { CountedWait().Lock(mutex_, [] { return Id; }); }
    void unlock() { mutex_.unlock(); }
    bool try_lock() { return mutex_.try_lock(); }
    std::unique_lock<Mutex> Hold() {   // for a condition variable (its sleep's end takes the mutex uncounted)
        lock();
        return std::unique_lock<Mutex>(mutex_, std::adopt_lock);
    }

private:
    Mutex mutex_;
};

// The frame line's fields: " mainwait=N/MS simwait=N/MS waitnamed=excl.main:N/MS,... contend=mail.main:N/MS,msg.sim:N/MS": the city by side,
// the accepted waits and the small locks by side ("-": none).
inline std::string TakeLockWaitFields() {
    const auto text = [](const LockWait& wait) {
        char chars[48];
        std::snprintf(chars, sizeof chars, "%u/%.3f", wait.count, wait.longestMs);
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
