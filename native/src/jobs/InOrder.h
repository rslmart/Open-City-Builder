// InOrder: results that one thread, the owner, takes in the order in which it asked for them, while helpers of the worker pool
// (jobs/ParallelFor.h) work ahead. Whatever the number of helpers, and without a pool, the owner gets the same: when it wants a result
// that nobody has begun, it makes it itself, so it never waits for a pool that is busy elsewhere.
// The work runs on another thread by the rules of ParallelFor. What it uses must live until its result is taken or the InOrder goes:
// ~InOrder drops what has not begun and waits for the rest. The pool must outlast every InOrder. Push may throw (out of memory); after that
// only ~InOrder may follow.
#pragma once
#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "jobs/ParallelFor.h"

namespace jobs {

// One job for a worker of the pool, beside its caller. False: there is no pool, or it is ending. SetParallelPool installs it.
using JobPusher = bool (*)(std::function<void()> job);
inline JobPusher& JobPusherSlot() {
    static JobPusher pusher = nullptr;
    return pusher;
}
// How many helpers to ask for: `most`, or the pool's workers if they are fewer; none without a pool or a second core.
inline std::size_t Helpers(std::size_t most) { return std::thread::hardware_concurrency() == 1 ? 0 : std::min(ParallelWidth(), most); }

template <class Result>
class InOrder {
public:
    explicit InOrder(std::size_t helpers) : helpers_(helpers) {}   // at most so many threads beside the owner's; 0: the owner alone
    ~InOrder() {
        std::unique_lock lock(shared_->mutex);
        shared_->waiting.clear();
        shared_->finished.wait(lock, [this] { return shared_->busy == 0; });
    }
    InOrder(const InOrder&) = delete;
    InOrder& operator=(const InOrder&) = delete;

    std::size_t Size() const { return items_.size(); }   // asked for and not taken
    void Push(std::function<Result()> work) {
        items_.push_back({std::move(work), std::nullopt, false});
        const std::lock_guard lock(shared_->mutex);
        shared_->waiting.push_back(&items_.back());
        if (shared_->helpers < helpers_ && JobPusherSlot() && JobPusherSlot()([shared = shared_] { shared->Help(); })) ++shared_->helpers;
    }
    // The oldest. Nothing: its work threw (out of memory). Not when Size() is 0.
    std::optional<Result> Take() {
        Item& item = items_.front();
        {
            std::unique_lock lock(shared_->mutex);
            if (!shared_->waiting.empty() && shared_->waiting.front() == &item) {
                shared_->waiting.pop_front();
                lock.unlock();
                item.Run();
            } else {
                shared_->finished.wait(lock, [&item] { return item.done; });
            }
        }
        std::optional<Result> result = std::move(item.result);
        items_.pop_front();
        return result;
    }

private:
    struct Item {
        std::function<Result()> work;
        std::optional<Result> result;
        bool done;   // by a helper
        void Run() {
            try {
                result = work();
            } catch (...) {   // there is no result
            }
            work = nullptr;   // and what it held goes
        }
    };
    struct Shared {   // a helper may come when the InOrder has gone: it finds nothing to do
        std::mutex mutex;   // guards all here, and the items' `done`
        std::condition_variable finished;
        std::deque<Item*> waiting;
        std::size_t helpers = 0, busy = 0;
        void Help() {
            std::unique_lock lock(mutex);
            while (!waiting.empty()) {
                Item& item = *waiting.front();
                waiting.pop_front();
                ++busy;
                lock.unlock();
                item.Run();
                lock.lock();
                --busy;
                item.done = true;
                finished.notify_all();
            }
            --helpers;
        }
    };
    const std::size_t helpers_;
    std::deque<Item> items_;
    const std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
};

}  // namespace jobs
