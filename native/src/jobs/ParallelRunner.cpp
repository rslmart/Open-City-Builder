#include "jobs/ParallelRunner.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <utility>

#include "jobs/InOrder.h"

namespace jobs {
namespace {

JobSystem* g_pool = nullptr;

struct ParallelCall {
    void (*run)(void*, std::size_t) = nullptr;
    void* context = nullptr;
    std::size_t chunks = 0;
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};
    std::mutex mutex;
    std::condition_variable finished;
    void Work() {
        const bool before = InParallelChunk();
        InParallelChunk() = true;
        for (;;) {
            const std::size_t chunk = next.fetch_add(1, std::memory_order_relaxed);
            if (chunk >= chunks) break;
            run(context, chunk);
            if (done.fetch_add(1, std::memory_order_acq_rel) + 1 == chunks) {
                std::lock_guard<std::mutex> lock(mutex);
                finished.notify_all();
            }
        }
        InParallelChunk() = before;
    }
};

void RunParallel(std::size_t chunks, void (*run)(void*, std::size_t), void* context) {
    JobSystem* pool = g_pool;
    if (!pool) {
        for (std::size_t chunk = 0; chunk < chunks; ++chunk) run(context, chunk);
        return;
    }
    auto call = std::make_shared<ParallelCall>();   // shared: a worker may reach its job after the caller has returned
    call->run = run;
    call->context = context;
    call->chunks = chunks;
    const std::size_t helpers = std::min(pool->ThreadCount(), chunks - 1);
    for (std::size_t i = 0; i < helpers; ++i) pool->PushJob([call] { call->Work(); });
    call->Work();
    std::unique_lock<std::mutex> lock(call->mutex);
    call->finished.wait(lock, [&] { return call->done.load(std::memory_order_acquire) == chunks; });
}

}  // namespace

void SetParallelPool(JobSystem* pool) {
    g_pool = pool;
    ParallelWidth() = pool ? pool->ThreadCount() : 0;
    SetParallelRunner(pool ? &RunParallel : nullptr);
    JobPusherSlot() = pool ? +[](std::function<void()> job) { return g_pool->PushJob(std::move(job)); } : nullptr;
}

}  // namespace jobs
