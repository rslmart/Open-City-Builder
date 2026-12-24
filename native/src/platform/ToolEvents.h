// What the main thread sends to the city view's tools (built-in mod "simthread", port), and what it may know of them without the city. The
// simulation thread hands the events on between two ticks, also while the simulation is paused; a turn does it first, so that nothing the
// turn handles overtakes them. Each event is handed on, none merged: the city situations' tool tells two moves from one (the first leaves
// an indicator, the second takes the next).
// Today: moves, the left button's press and release, the mouse that leaves the view (Exit), and calls for the city that a window or a sound
// makes without a turn (Call: the speed, a pause), in the same order. Keys and changes of the tool stack will be kinds of their own in the same queue (a stack
// change brings its tool as a counted member), with the same order; until then a change of the stack hands on first what waits here.
// The tools' answers for the windows (texts at the pointer, the cost, the cursor, the capture) go the other way through ToolReplies.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <utility>

#include "platform/CityLock.h"

namespace platform {

enum class ToolEventKind : std::uint8_t { Move, DownL, UpL, Exit, Call };

struct ToolEvent {
    ToolEventKind kind = ToolEventKind::Move;
    int x = 0, y = 0;         // of the view
    std::uint32_t mods = 0;   // Shift 1, Control 2, Alt 4, the left, right and middle button 0x10, 0x20, 0x40
    std::uint32_t press = 0;  // DownL: its number (ToolEvents::NextPress)
    double at = 0;            // when it was sent
    std::function<void()> call = {};   // Call: made with the city, by whoever has it next
    bool Pressed() const { return kind == ToolEventKind::DownL || kind == ToolEventKind::UpL || (kind == ToolEventKind::Move && (mods & 0x10) != 0); }   // a part of a drag or a click
};

struct ToolState {
    std::uint32_t top = 0;        // the top tool's id, 0: none
    std::uint8_t depth = 0;       // of the stack
    bool hover = false;           // all that hear a move take it from the simulation thread (cSC4ViewInputControl::HoverOnSimThread)
    bool press = false;           // ... and the left button's press, the moves with it held and its release (PressOnSimThread)
    bool captures = false;        // one of them captures the mouse at a press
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
            waiting_.push_back(std::move(event));
            if (WaitsForTurn()) return;   // behind one that does
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        citylock::Wake(CityLockData());
    }
    // The city's owner. Each event leaves the queue before it is handled, and may be handled by a call that drains in turn. One that `takes`
    // refuses stays, with all behind it, for the main thread's next turn.
    template <class Takes, class Handle>
    void Drain(Takes&& takes, Handle&& handle) {
        struct Scope {
            int& depth;
            ~Scope() { --depth; }
        } const scope{++handling_};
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
    bool Empty() {   // tests
        const std::lock_guard<std::mutex> lock(mutex_);
        return waiting_.empty();
    }
    bool Handling() const { return handling_ != 0; }   // the city's owner: inside Drain
    // The mouse's capture. The window manager has it, on the main thread, which takes it at a press if the tools will and gives it back at the
    // release: the moves between must not go to the window under the mouse meanwhile. The tool's own calls are noted here (the city's owner).
    void SetCaptured(bool on) { captured_ = on; }
    bool Captured() const { return captured_; }
    std::uint32_t NextPress() { return ++press_; }   // main thread only
    std::uint32_t LastPress() const { return press_; }
    bool WaitsForTurn() const { return turn_.load(std::memory_order_relaxed); }   // the simulation thread did not take one
    bool HurriesTurn() {   // ... and a click waits for it, no move only
        if (!WaitsForTurn()) return false;
        const std::lock_guard<std::mutex> lock(mutex_);
        return std::any_of(waiting_.begin(), waiting_.end(), [](const ToolEvent& e) { return e.kind != ToolEventKind::Move; });
    }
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
                         std::uint64_t{s.router} << 42 | std::uint64_t{s.press} << 43 | std::uint64_t{s.captures} << 44, std::memory_order_relaxed);
    }
    ToolState State() const {
        const std::uint64_t word = state_.load(std::memory_order_relaxed);
        const auto bit = [word](int at) { return (word >> at & 1) != 0; };
        return {.top = static_cast<std::uint32_t>(word), .depth = static_cast<std::uint8_t>(word >> 32), .hover = bit(40), .press = bit(43), .captures = bit(44),
                .selfScrolling = bit(41), .router = bit(42)};
    }

private:
    std::mutex mutex_;   // the queue and its waits; the last of the lock order
    std::deque<ToolEvent> waiting_;
    Waits waits_;
    std::atomic<bool> turn_{false};   // changed under mutex_
    std::atomic<std::uint64_t> state_{0};
    int handling_ = 0;         // with the city lock
    bool captured_ = false;    // the same
    std::uint32_t press_ = 0;  // main thread only
};

inline ToolEvents& ToolEventQueue() {
    static ToolEvents events;
    return events;
}

inline bool OnSimThread() { return CityWorkerExists() && CitySimThreadMode() == SimThreadMode::Normal && !OnMainThread(); }

// What a tool on the simulation thread wants of the windows. The main thread makes these calls in its next frame, in order, without the city
// and without a turn for them; a turn makes them before anything else, so what it does itself comes after them.
class ToolReplies {
public:
    template <class Call>
    void Make(Call&& call) {   // at once where this is not the simulation thread
        if (!OnSimThread()) return call();
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.push_back(std::forward<Call>(call));
    }
    void Run() {   // main thread
        std::deque<std::function<void()>> calls;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            calls.swap(waiting_);
        }
        for (const auto& call : calls) call();
    }
    void Drop() {   // the city view goes
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.clear();
    }

private:
    std::mutex mutex_;   // as the events'
    std::deque<std::function<void()>> waiting_;
};

inline ToolReplies& ToolReplyQueue() {
    static ToolReplies replies;
    return replies;
}

}  // namespace platform
