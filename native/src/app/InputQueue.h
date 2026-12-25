// The input queue of a city view (built-in mod "simthread", port): each window system event is copied whole when it arrives, with
// the modifier keys and mouse buttons it had, and handled later, in the same order. Main thread only.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "platform/InputKeys.h"

namespace native {

template <class Event>
class InputQueue {
public:
    struct Held {
        Event event;
        std::string text;   // a text event's own copy: the window system frees its text at the next pump
        platform::InputKeys keys = {};
        std::uint64_t number = 0;   // of its coming
    };

    void Hold(const Event& event, platform::InputKeys keys, const char* text = nullptr) { held_.push_back({event, text ? text : "", keys, ++count_}); }
    // What Take took goes back: to its place among the others, or behind them.
    void Return(Held&& held, bool toItsPlace) {
        held_.insert(toItsPlace ? std::find_if(held_.begin(), held_.end(), [&](const Held& other) { return other.number > held.number; }) : held_.end(), std::move(held));
    }
    // Hands the oldest events to `handle` while they `may` go. What `may` runs can take the event it is asked for out of the line (a flush, a dialog's
    // loop, the end of the city view): it is in the line until it is sent, and gone it is not sent. Each leaves the queue before it is handled: a
    // handler that releases in turn (a modal dialog's loop) goes on with the events behind its own, as it does with the window system's queue.
    template <class May, class Handle>
    void Release(May&& may, Handle&& handle) {
        while (!held_.empty()) {
            const std::uint64_t number = held_.front().number;
            const bool goes = may(std::as_const(held_.front().event));   // no longer valid once `may` has run others
            if (held_.empty() || held_.front().number != number) continue;
            if (!goes) return;
            Held held = std::move(held_.front());
            held_.pop_front();
            const platform::InputScope keys(&held.keys);
            handle(held);
        }
    }
    bool Empty() const { return held_.empty(); }
    // The latest that matches; null: none.
    template <class Match>
    const Event* Latest(Match&& match) const {
        const auto held = std::find_if(held_.rbegin(), held_.rend(), [&](const Held& one) { return match(one.event); });
        return held == held_.rend() ? nullptr : &held->event;
    }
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
    std::uint64_t count_ = 0;
};

}  // namespace native
