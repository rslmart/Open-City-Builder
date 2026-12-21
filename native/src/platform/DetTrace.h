// SC4_DETTRACE=<file>: a trace for finding where two runs of the same save part ways (fixed-step runs, platform/SimClock.h).
// The simulation notes its events here (every random draw, every agent message, every frame); each note is one line
// "NUMBER TAG VALUE". Two runs' files are compared line by line; SC4_DETTRACE_AT=NUMBER then makes a run print the call stack
// at that note (addresses for addr2line) so the code that made it can be read. Off (one cached getenv) when not set.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#if defined(__GLIBC__)
#include "platform/Backtrace.h"
#endif
#include <atomic>
#include <thread>

namespace platform {

struct DetTraceState {
    std::FILE* file = nullptr;
    std::uint64_t count = 0, stopAt = 0;
    std::atomic<std::thread::id> owner{};   // the main thread; the lockstep tick hands it over (platform/CityLock.h)
    DetTraceState() {
        const char* path = std::getenv("SC4_DETTRACE");
        if (!path || !*path) return;
        file = std::fopen(path, "w");
        if (file) std::setvbuf(file, nullptr, _IOFBF, 1 << 20);
        if (const char* at = std::getenv("SC4_DETTRACE_AT")) stopAt = std::strtoull(at, nullptr, 10);
        owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    }
};

inline DetTraceState& DetTraceData() {
    static DetTraceState state;
    return state;
}

inline bool DetTraceOn() { return DetTraceData().file != nullptr; }
inline void SetDetTraceOwner(std::thread::id owner) { DetTraceData().owner.store(owner, std::memory_order_relaxed); }

inline void DetTrace(const char* tag, std::uint64_t value) {
    DetTraceState& state = DetTraceData();
    if (!state.file) return;
    if (std::this_thread::get_id() != state.owner.load(std::memory_order_relaxed)) {   // a note from another thread has no place in the order: it is named instead
        std::fprintf(state.file, "- %s (other thread)\n", tag);
        return;
    }
    const std::uint64_t number = ++state.count;
    std::fprintf(state.file, "%llu %s %llx\n", static_cast<unsigned long long>(number), tag, static_cast<unsigned long long>(value));
    if (number == state.stopAt) {
        std::fflush(state.file);
        std::fprintf(stderr, "dettrace: note %llu (%s %llx) made from:\n", static_cast<unsigned long long>(number), tag, static_cast<unsigned long long>(value));
#if defined(__GLIBC__)
        void* frames[48];
        const int n = backtrace(frames, 48);
        backtrace_symbols_fd(frames, n, 2);
#endif
    }
}

inline void DetTraceFlush() {
    if (DetTraceData().file) std::fflush(DetTraceData().file);
}

}  // namespace platform
