// ParallelFor: one pass split into fixed chunks that run on the worker pool and on the calling thread, which returns when
// every chunk is done (fork-join: nothing outlives the call). The chunks depend only on the count and the chunk size, never
// on the machine, so a pass that writes each chunk's output to its own place gives the same result with any number of
// threads, and with none.
//
// Rules for the function a pass hands in (it runs on worker threads):
//  - it reads data nothing changes during the pass and writes only its own chunk's output;
//  - it draws no random numbers and reads no clock (platform/SimClock.h counts reads on the main thread only);
//  - it touches no live game object, not even to AddRef it (sc4/StepCopy.h and the route batches of sc4/TrafficCycle.cpp read them:
//    their callers have the city stand still).
//
// The pool is installed by the application (app/NativeJobs.cpp). Without one (unit tests, SC4_THREADS=0) the chunks run in
// order on the calling thread.
#pragma once
#include <cstddef>

namespace jobs {

// Runs run(context, chunk) for every chunk 0..chunks-1 and returns when all are done.
using ParallelRunner = void (*)(std::size_t chunks, void (*run)(void* context, std::size_t chunk), void* context);

inline ParallelRunner& ParallelRunnerSlot() {
    static ParallelRunner runner = nullptr;
    return runner;
}
inline void SetParallelRunner(ParallelRunner runner) { ParallelRunnerSlot() = runner; }
// The workers that share a pass with its caller; 0 without a pool.
inline std::size_t& ParallelWidth() {
    static std::size_t width = 0;
    return width;
}
inline bool ParallelOn() { return ParallelRunnerSlot() != nullptr; }

// True on a thread that is running a chunk for a runner (the calling thread included while it helps).
inline bool& InParallelChunk() {
    static thread_local bool inside = false;
    return inside;
}

// fn(begin, end, chunk): items [begin, end) of [0, count), `chunkSize` items per chunk (the last one may be shorter).
template <typename Function>
void ParallelFor(std::size_t count, std::size_t chunkSize, Function&& fn) {
    if (count == 0) return;
    if (chunkSize == 0) chunkSize = 1;
    const std::size_t chunks = (count + chunkSize - 1) / chunkSize;
    struct Context {
        Function* fn;
        std::size_t count, chunkSize;
    } context{&fn, count, chunkSize};
    const auto run = [](void* raw, std::size_t chunk) {
        auto* c = static_cast<Context*>(raw);
        const std::size_t begin = chunk * c->chunkSize;
        const std::size_t end = begin + c->chunkSize < c->count ? begin + c->chunkSize : c->count;
        (*c->fn)(begin, end, chunk);
    };
    const ParallelRunner runner = ParallelRunnerSlot();
    if (!runner || chunks < 2 || InParallelChunk()) {   // no pool, one chunk, or already inside a chunk: in order, here
        for (std::size_t chunk = 0; chunk < chunks; ++chunk) run(&context, chunk);
        return;
    }
    runner(chunks, run, &context);
}

}  // namespace jobs
