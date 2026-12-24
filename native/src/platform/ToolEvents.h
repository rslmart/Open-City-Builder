// What the main thread sends to the city view's tools (built-in mod "simthread", port), and what it may know of them without the city. The
// simulation thread hands the events on between two ticks, also while the simulation is paused; a turn does it first, so that nothing the
// turn handles overtakes them. Each event is handed on, none merged: the city situations' tool tells two moves from one (the first leaves
// an indicator, the second takes the next).
// Today: moves with no button down. Presses, keys and changes of the tool stack will be kinds of their own in the same queue (a stack change
// brings its tool as a counted member), with the same order.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

#include "platform/CityLock.h"

namespace platform {

enum class ToolEventKind : std::uint8_t { Move };

struct ToolEvent {
    ToolEventKind kind = ToolEventKind::Move;
    int x = 0, y = 0;         // of the view
    std::uint32_t mods = 0;   // Shift 1, Control 2, Alt 4, the left, right and middle button 0x10, 0x20, 0x40
    double at = 0;            // when it was sent
};

struct ToolState {
    std::uint32_t top = 0;        // the top tool's id, 0: none
    std::uint8_t depth = 0;       // of the stack
    bool hover = false;           // all that hear a move take it from the simulation thread (cSC4ViewInputControl::HoverOnSimThread)
    bool selfScrolling = false;   // the top tool scrolls the view itself
    bool router = false;          // a tutorial filters the mouse
    bool operator==(const ToolState&) const = default;
};

class ToolEvents {
public:
    struct Waits { double longestMs = 0; std::uint32_t count = 0; };

    // The main thread, which does not have the city.
    void Push(ToolEvent event) {
        event.at = PerfNowMs();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            waiting_.push_back(event);
            if (WaitsForTurn()) return;   // behind one that does
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        citylock::Wake(CityLockData());
    }
    // The city's owner. Each event leaves the queue before it is handled, and may be handled by a call that drains in turn. One that `takes`
    // refuses stays, with all behind it, for the main thread's next turn.
    template <class Takes, class Handle>
    void Drain(Takes&& takes, Handle&& handle) {
        for (;;) {
            ToolEvent event;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                CityLockData().toolEvents.store(false, std::memory_order_relaxed);
                turn_.store(false, std::memory_order_relaxed);
                if (waiting_.empty()) return;
                event = waiting_.front();
            }
            const bool taken = takes(std::as_const(event));
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (!taken) {
                    turn_.store(true, std::memory_order_relaxed);
                    CityLockData().toolEvents.store(false, std::memory_order_relaxed);   // one may have come meanwhile
                    return;
                }
                waiting_.pop_front();
                CityLockData().toolEvents.store(!waiting_.empty(), std::memory_order_relaxed);
                waits_.longestMs = std::max(waits_.longestMs, PerfNowMs() - event.at);
                ++waits_.count;
            }
            AssertCityOwner("the tools' events");
            handle(std::as_const(event));
        }
    }
    bool WaitsForTurn() const { return turn_.load(std::memory_order_relaxed); }   // the simulation thread did not take one
    void Drop() {   // the city view goes (with the city)
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.clear();
        turn_.store(false, std::memory_order_relaxed);
        CityLockData().toolEvents.store(false, std::memory_order_relaxed);
        Publish({});
    }
    Waits TakeWaits() {   // since the last call
        const std::lock_guard<std::mutex> lock(mutex_);
        return std::exchange(waits_, {});
    }

    // One word, so what is read is of one moment. Published by the city's owner before it lets the city go.
    void Publish(const ToolState& s) {
        state_.store(std::uint64_t{s.top} | std::uint64_t{s.depth} << 32 | std::uint64_t{s.hover} << 40 | std::uint64_t{s.selfScrolling} << 41 |
                         std::uint64_t{s.router} << 42, std::memory_order_relaxed);
    }
    ToolState State() const {
        const std::uint64_t word = state_.load(std::memory_order_relaxed);
        return {static_cast<std::uint32_t>(word), static_cast<std::uint8_t>(word >> 32), (word >> 40 & 1) != 0, (word >> 41 & 1) != 0, (word >> 42 & 1) != 0};
    }

private:
    std::mutex mutex_;   // the queue and its waits; the last of the lock order
    std::deque<ToolEvent> waiting_;
    Waits waits_;
    std::atomic<bool> turn_{false};   // changed under mutex_
    std::atomic<std::uint64_t> state_{0};
};

inline ToolEvents& ToolEventQueue() {
    static ToolEvents events;
    return events;
}

}  // namespace platform
