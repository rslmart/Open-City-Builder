// The view windows as the dispatch view's simulation side finds them (app/NativeDispatchVehicleView.cpp): the main thread writes down what it
// sees, the simulation thread reads it for its next picture's arrows.
#pragma once
#include <memory>
#include <utility>
#include <vector>

#include "platform/HandOver.h"
#include "sc4/DispatchVehicleView.h"

namespace native {

class DispatchShownWindows {
public:
    // The main thread's, in every picture. `windows` is taken over; what is in it then is to be filled again.
    void Publish(bool shown, const cRZRect& area, std::vector<sc4::DispatchViewChildWindow>& windows) {
        if (!next_) next_ = std::make_unique<Shown>();
        next_->shown = shown;
        next_->area = area;
        next_->windows.swap(windows);
        newest_.Put(next_);
    }
    // The simulation thread's.
    bool Area(cRZRect& out) {
        Look();
        out = seen_->area;
        return seen_->shown;
    }
    void Windows(std::vector<sc4::DispatchViewChildWindow>& out) {
        Look();
        out = seen_->windows;
    }

private:
    struct Shown {
        bool shown = false;
        cRZRect area{};
        std::vector<sc4::DispatchViewChildWindow> windows;
    };
    void Look() {
        if (auto newer = newest_.Take()) seen_ = std::move(newer);
    }
    platform::Newest<Shown> newest_;
    std::unique_ptr<Shown> next_;                              // the main thread's
    std::unique_ptr<Shown> seen_ = std::make_unique<Shown>();   // the simulation thread's
};

}  // namespace native
