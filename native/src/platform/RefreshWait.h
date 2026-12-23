// A frame's wait for the display's next refresh, never longer than a limit: the refresh source (macOS: a CVDisplayLink) can stop
// for good, and the game must go on without it.
#pragma once
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace platform {

class RefreshWait {
public:
    // The display refreshed (any thread).
    void Tick() {
        { std::lock_guard<std::mutex> lock(mutex_); ticked_ = true; }
        cond_.notify_one();
    }
    // Returns at once when a refresh passed since the last call (the frame is late), else at the next one. False: none came in time.
    bool Next(std::chrono::milliseconds limit) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool came = cond_.wait_for(lock, limit, [this] { return ticked_; });
        ticked_ = false;
        return came;
    }

private:
    std::mutex mutex_;
    std::condition_variable cond_;
    bool ticked_ = false;
};

}  // namespace platform
