// The input queue of a city view (built-in mod "simthread", port): each window system event is copied whole when it arrives, with
// the modifier keys and mouse buttons of that moment, and handled later, in the same order. Main thread only.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace native {

template <class Event>
class InputQueue {
public:
    struct Held {
        Event event;
        std::string text;   // a text event's own copy: the window system frees its text at the next pump
        std::uint32_t mods = 0, buttons = 0;
    };

    void Hold(const Event& event, std::uint32_t mods, std::uint32_t buttons, const char* text = nullptr) {
        held_.push_back({event, text ? text : "", mods, buttons});
    }
    void Hold(Held&& held) { held_.push_back(std::move(held)); }
    // Each held event leaves the queue before it is handled. A handler that drains in turn (a modal dialog's loop) goes on with
    // the events behind its own, as it does with the window system's queue.
    template <class Handle>
    void Drain(Handle&& handle) {
        Release([&](Held& held) { return handle(held), true; });
    }
    // ... until `handle` returns false: that event is the oldest again.
    template <class Handle>
    void Release(Handle&& handle) {
        while (!held_.empty()) {
            Held held = std::move(held_.front());
            held_.pop_front();
            const Handling scope(*this, &held);
            if (!handle(held)) return held_.push_front(std::move(held));
        }
    }
    bool Empty() const { return held_.empty(); }
    // The oldest waits for the picture of a view that was asked for (cSC4View3DWin::PressWaits). That comes without the city: no turn is wanted.
    bool forPicture = false;
    bool WantsCity() const { return !held_.empty() && !forPicture; }
    template <class Match>
    void DropForPicture(Match&& match) {   // the view goes: that one, and those behind it that match, are for nobody
        if (std::exchange(forPicture, false)) Take(held_.size(), match);
    }
    template <class Match>
    bool Any(Match&& match) const { return std::any_of(held_.begin(), held_.end(), [&](const Held& held) { return match(held.event); }); }
    // The event being handled; null: none, the keyboard and mouse are asked as they are now.
    const Held* Current() const { return current_; }
    // Sets Current() for a scope: null for the frames of a dialog that an event's handler opened.
    class Handling {
    public:
        explicit Handling(InputQueue& queue, const Held* held = nullptr) : queue_(queue), outer_(std::exchange(queue.current_, held)) {}
        ~Handling() { queue_.current_ = outer_; }
        Handling(const Handling&) = delete;
        Handling& operator=(const Handling&) = delete;

    private:
        InputQueue& queue_;
        const Held* outer_;
    };
    // Takes the waiting events that match out of the queue, in order, the oldest `most` of them (FlushInputMessageQueue).
    template <class Match>
    std::vector<Held> Take(std::size_t most, Match&& match) {
        std::vector<Held> taken;
        std::deque<Held> rest;
        for (Held& held : held_) (taken.size() < most && match(held.event) ? taken.emplace_back() : rest.emplace_back()) = std::move(held);
        held_ = std::move(rest);
        return taken;
    }

private:
    std::deque<Held> held_;
    const Held* current_ = nullptr;
};

}  // namespace native
