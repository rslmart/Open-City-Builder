// SC4_PERFLOG=<file>: a timing log for chasing stalls on a player's machine. The frame loop writes one line per frame; anything
// else can add a note with PerfNote (stamped with the same clock). Off (one cached getenv) when the variable is not set. Here too: the locks
// whose waits are counted for that log (built-in mod "simthread").
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "platform/HandOver.h"
#include "platform/MainThread.h"

namespace platform {

// Who notes a line hands it over and goes on: a small thread of the log's own writes them, in the order they came, so no picture and no step writes to the
// file or waits for who does. Never destroyed: notes come while the process exits too, and are written at once then.
class PerfLog {
public:
    explicit PerfLog(std::FILE* file) : file_(file) {
        std::thread([this] {
            for (;; std::this_thread::sleep_for(std::chrono::milliseconds(20))) Write();
        }).detach();
    }
    void Add(std::string line) {
        lines_.Push(std::move(line));
        if (ends_) Write();
    }
    // What there is, by this thread. The other one that writes is waited for, at most 2 s; then these lines are left to it: a crash on a slow disk, or in
    // the writing itself, loses the last of the log and nothing else.
    void Write(bool crash = false) {
        for (int i = 0; writing_.exchange(true); ++i) {
            if (i == 2000) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        lines_.Each([this](const std::string& line) { std::fwrite(line.data(), 1, line.size(), file_); }, crash);
        std::fflush(file_);
        writing_ = false;
    }
    void End() {
        ends_ = true;
        Write();
    }

private:
    friend struct CountedLocksTest;
    std::FILE* const file_;
    HandOver<std::string> lines_;
    std::atomic<bool> writing_{false}, ends_{false};
};
inline std::atomic<PerfLog*> perfLogOpen{nullptr};   // for a crash, which opens none

inline PerfLog* TheLog() {
    static PerfLog* const log = [] {
        const char* path = std::getenv("SC4_PERFLOG");
        std::FILE* f = path && *path ? std::fopen(path, "w") : nullptr;
        if (!f) return static_cast<PerfLog*>(nullptr);
        std::setvbuf(f, nullptr, _IOLBF, 1 << 16);
        perfLogOpen = new PerfLog(f);
        std::atexit([] { perfLogOpen.load()->End(); });
        return perfLogOpen.load();
    }();
    return log;
}

inline bool PerfLogOn() { return TheLog() != nullptr; }
// Every line noted so far is in the file when it comes back. crash: called by the handler of a fatal signal (platform/CrashLog.h).
inline void PerfLogWrite(bool crash = false) {
    if (PerfLog* const log = perfLogOpen) log->Write(crash);
}

// Milliseconds since the first call.
inline double PerfNowMs() {
    using namespace std::chrono;
    static const steady_clock::time_point start = steady_clock::now();
    return duration<double, std::milli>(steady_clock::now() - start).count();
}

// Main-thread timings for the moving view's ground arrays and their later submission.
struct GroundFrameStats {
    double build = 0, search = 0, upload = 0;
    std::size_t shadows = 0, decals = 0;
};
inline GroundFrameStats groundFrameStats;
inline bool timingGroundBuild = false;

struct GroundTimer {
    double* result;
    double begin = result ? PerfNowMs() : 0;
    ~GroundTimer() { if (result) *result += PerfNowMs() - begin; }
};

// What is waited for. City: the other side's hold of the city, by no name. The four behind it are accepted (platform/CityLock.h): the main
// thread has the city by a name (CityExclusive), the game's end, lockstep, a test script's wait for a day. Then the small locks. A new one: an entry at the end
// and its name below, the mutex declared as CountedMutex<std::mutex, CountedLockId::X> and taken with `std::lock_guard lock(mutex)`.
enum class CountedLockId { City, Exclusive, Quit, Lockstep, Script, Messages, Progress, Posts, General,
                          TextureCounts, Fonts, Services, Com, Sounds, Resources, Listeners, Images, Count };
inline constexpr const char* kCountedLockNames[] = {"city", "excl", "quit", "lockstep", "script", "msg", "progress",
                                                  "posts", "general",
                                                  "texcount", "fonts", "services", "com", "sounds", "resources", "listeners", "images"};
static_assert(std::size(kCountedLockNames) == static_cast<std::size_t>(CountedLockId::Count));

struct CountedLocksTest;   // holds one of them (scripts/tests/platform_countedlocks_test.cpp, platform_waitprobe_test.cpp)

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
    friend struct CountedLocksTest;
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

// Set in an ordinary picture without the city and in a step (platform/CityLock.h): neither may wait for the other side there. A thread-check build
// stops at the take of a small lock that is not one of these. A new one is not: hand over (HandOver.h).
//   TextureCounts   with SC4_PERFLOG only
//   Resources       the city's cache, which the main thread asks only for what no file has; packages open for writing; who changes the list of files
//   Fonts           the main thread's: the simulation's fonts are a library of their own
//   Images          the main thread's: the pictures of its windows
//   Com, Sounds     the simulation's: the number of a new lot; its sounds. The main thread looks up without them
//   Listeners       the simulation's: the sign tool comes and goes. Who sends takes none
inline thread_local bool tWaitsForNone = false;
inline void CheckSmallLock([[maybe_unused]] CountedLockId id) {
#if defined(OCB_THREADCHECK)
    using enum CountedLockId;
    if (!tWaitsForNone) return;
    for (const CountedLockId may : {TextureCounts, Resources}) if (id == may) return;
    if (OnMainThread() ? id == Fonts || id == Images : id == Com || id == Sounds || id == Listeners) return;
    std::fprintf(stderr, "thread check: an ordinary picture or step takes the lock \"%s\"\n", kCountedLockNames[static_cast<int>(id)]);
    std::abort();
#endif
}

// A condition variable on one is a std::condition_variable_any on the CountedMutex itself: taking it again after the sleep counts as any
// other take, the sleep does not.
template <class Mutex, CountedLockId Id>
class CountedMutex {
public:
    void lock() {
        CheckSmallLock(Id);
        CountedWait().Lock(mutex_, [] { return Id; });
    }
    void unlock() { mutex_.unlock(); }
    bool try_lock() { return mutex_.try_lock(); }

private:
    Mutex mutex_;
};

// The time this thread has spent on handing lines to the log.
inline double& PerfLogMs() {
    static thread_local double ms = 0;
    return ms;
}

// Both threads write notes: each record is made whole first and handed over, so none is split by another.
inline void PerfNote(const char* format, ...) {
    PerfLog* const log = TheLog();
    if (!log) return;
    char stamp[32];
    const int head = std::snprintf(stamp, sizeof stamp, "%10.1f  ", PerfNowMs());
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int body = std::max(0, std::vsnprintf(nullptr, 0, format, args));
    std::string record(stamp, static_cast<std::size_t>(head));
    record.resize(static_cast<std::size_t>(head + body) + 1);
    std::vsnprintf(record.data() + head, static_cast<std::size_t>(body) + 1, format, again);
    record.back() = '\n';   // over the terminating zero
    va_end(again);
    va_end(args);
    const double begin = PerfNowMs();
    log->Add(std::move(record));
    PerfLogMs() += PerfNowMs() - begin;
}

// Notes "<name> took N ms" at its end when the log is on and the scope lasted at least `threshold` ms.
class PerfScope {
public:
    explicit PerfScope(const char* name, double threshold = 0.0) : name_(name), threshold_(threshold), start_(PerfLogOn() ? PerfNowMs() : 0.0) {}
    ~PerfScope() {
        if (!PerfLogOn()) return;
        const double ms = PerfNowMs() - start_;
        if (ms >= threshold_) PerfNote("%s took %.1f ms", name_, ms);
    }

private:
    const char* name_;
    double threshold_, start_;
};

// The parts of one long job, for a line of their own: made where the job is; what it calls adds to the one that is open. Lap: the time
// since it was made, or the last Skip or Lap, was that part's. Without the log none is open and no clock is read. Of one kind (Part,
// which ends with Count) one at a time: those there are run with the city.
template <class Part>
struct PerfParts {
    static inline PerfParts* open = nullptr;
    double began = 0, at = 0, ms[static_cast<int>(Part::Count)] = {};
    std::size_t count[2] = {};   // the job's own two numbers
    PerfParts() {
        if (!PerfLogOn()) return;
        open = this;
        began = at = PerfNowMs();
    }
    ~PerfParts() {
        if (open == this) open = nullptr;
    }
    static void Skip() {
        if (open) open->at = PerfNowMs();
    }
    static void Lap(Part part) {
        if (!open) return;
        const double now = PerfNowMs();
        open->ms[static_cast<int>(part)] += now - open->at;
        open->at = now;
    }
    double Rest(double total) const {   // of the total, what is in no part
        for (const double part : ms) total -= part;
        return total;
    }
};

}  // namespace platform
