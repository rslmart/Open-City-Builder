// cSC4LimitTimer and the limit test of the simulators' sliced passes.
//
// cSC4LimitTimer (Windows 0x0068bf50, its test 0x0068bf80): a deadline some milliseconds ahead on the simulation's
// clock. A pass that works in slices takes the timer of its caller, stops when the time is up and goes on from where
// it stood at the next call.
//
// The sliced loops do not read the clock on every turn. Each loop keeps a step of its own (1024 at first) that is added
// to a counter per turn, and the clock is read when the counter's low ten bits are 0: every turn with a step of 1024,
// every second turn with 512, and so on. When the loop leaves (its time is up, or it is done) the step adapts
// (0x0068b960) to the number of clock reads the slice took: fewer than 5 reads, four times more often than the
// opposite, doubles the step (up to 1024); more than 20 reads, sixteen times more often, halves it (down to 1).
#pragma once
#include <chrono>
#include <cstdint>

#include "platform/SimClock.h"

namespace sc4 {

class cSC4LimitTimer {
public:
    explicit cSC4LimitTimer(std::uint32_t milliseconds)
        : deadline_(platform::ClockNow() + std::chrono::milliseconds(milliseconds)) {}
    // A timer that never runs out: a pass run whole.
    static cSC4LimitTimer Unlimited() { return cSC4LimitTimer(); }

    bool Expired() const { return !unlimited_ && platform::ClockNow() > deadline_; }
    // The whole milliseconds left, at least 1 (GOG 0x0070e2b0: what a sliced path search may still take).
    std::uint32_t RemainingMilliseconds() const {
        if (unlimited_) return 0;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - platform::ClockNow()).count();
        return left < 2 ? 1u : static_cast<std::uint32_t>(left);
    }

private:
    cSC4LimitTimer() : unlimited_(true) {}
    std::chrono::steady_clock::time_point deadline_{};
    bool unlimited_ = false;
};

// One loop's step and the balance of its short and long slices (a function-local static in the original).
struct LimitCheckSite {
    std::uint32_t step = 0x400;
    std::int32_t trend = 0;
};

class cSC4LimitCheck {
public:
    cSC4LimitCheck(const cSC4LimitTimer& timer, LimitCheckSite& site) : timer_(timer), site_(site), step_(site.step) {}
    cSC4LimitCheck(const cSC4LimitCheck&) = delete;
    cSC4LimitCheck& operator=(const cSC4LimitCheck&) = delete;
    ~cSC4LimitCheck() {
        const std::uint32_t reads = count_ >> 10;
        if (reads == 0) return;
        if (reads < 0x15) {
            if (reads < 5 && --site_.trend < -3) {
                site_.trend = 0;
                if (site_.step < 0x400) site_.step *= 2;
            }
        } else if (++site_.trend > 0xf) {
            site_.trend = 0;
            if (site_.step > 1) site_.step >>= 1;
        }
    }

    // One turn of the loop: true when the clock was read and the time is up.
    bool Expired() {
        count_ += step_;
        return (count_ & 0x3ff) == 0 && timer_.Expired();
    }

private:
    const cSC4LimitTimer& timer_;
    LimitCheckSite& site_;
    std::uint32_t step_;
    std::uint32_t count_ = 0;
};

}  // namespace sc4
