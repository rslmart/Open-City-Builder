// The view windows as the dispatch view's simulation side finds them (app/NativeDispatchVehicleView.cpp): the main thread writes down what it
// sees, the simulation thread reads it for its next picture's arrows.
#pragma once
#include <mutex>
#include <vector>

#include "platform/PerfLog.h"
#include "sc4/DispatchVehicleView.h"

namespace native {

class DispatchShownWindows {
public:
    // The main thread's, in every picture: where the simulation's just looks, the next picture tells of them. `windows` is taken over; what was
    // there comes back in it, to be filled again.
    void Publish(bool shown, const cRZRect& area, std::vector<sc4::DispatchViewChildWindow>& windows) {
        const std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock) return;
        shown_ = shown;
        area_ = area;
        windows_.swap(windows);
    }
    bool Area(cRZRect& out) {
        const std::lock_guard lock(mutex_);
        out = area_;
        return shown_;
    }
    void Windows(std::vector<sc4::DispatchViewChildWindow>& out) {
        const std::lock_guard lock(mutex_);
        out = windows_;
    }

private:
    friend struct platform::CountedLocksTest;
    platform::CountedMutex<std::mutex, platform::CountedLockId::Shown> mutex_;
    bool shown_ = false;
    cRZRect area_{};
    std::vector<sc4::DispatchViewChildWindow> windows_;
};

}  // namespace native
