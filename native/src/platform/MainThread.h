// The main thread: the one that owns the simulation's live objects. Worker threads of a parallel pass (jobs/ParallelFor.h)
// must not reach them. AssertMainThread at an entry point of live state stops a thread-check build (OCB_THREADCHECK: the
// debug game and the unit tests) the moment a worker gets there, with the entry point's name.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace platform {

inline std::thread::id& MainThreadId() {
    static std::thread::id id = std::this_thread::get_id();   // the first caller: the application calls MarkMainThread at start-up
    return id;
}
inline void MarkMainThread() { MainThreadId() = std::this_thread::get_id(); }
inline bool OnMainThread() { return std::this_thread::get_id() == MainThreadId(); }
// Ahead of a save this thread makes the city's calls that wait (platform::FinishCityCalls): the windows and dialogs that they open come in the
// main thread's next turn, as those that the simulation thread opens.
inline thread_local bool tAheadOfSave = false;

#if defined(OCB_THREADCHECK)
inline void AssertMainThread(const char* what) {
    if (OnMainThread()) return;
    std::fprintf(stderr, "thread check: %s reached from a worker thread\n", what);
    std::abort();
}
#else
inline void AssertMainThread(const char*) {}
#endif

}  // namespace platform
