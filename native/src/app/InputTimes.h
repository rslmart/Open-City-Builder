// SC4_PERFLOG with the built-in mod "simthread" (port): how long clicks and keys take, from an event's arrival to the moment it is finished as
// the line of input has it (platform/ToolEvents.h): handled, and what it did published. Main thread only.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "platform/ToolEvents.h"

namespace native {

class InputTimes {
public:
    enum Kind { Click, Key, Wheel, Drag, kKinds };
    // The line keeps its oldest event, for `why` (the frame line's moveheld= names).
    void Kept(const std::string& why, double now) {
        why_ = why;
        keptAt_ = now;
    }
    // An event leaves the line to be handled.
    void Taken(Kind kind, std::string name, double arrived, double now) {
        open_.push_back({kind, std::move(name), arrived, now, keptAt_ >= arrived ? why_ : "-"});
    }
    // What is finished by now gets its time: when it was published, else now. `dialog`: a window is up that a handler opened, which is all
    // the player waits for. Returns the lines to log, of those that took longer than `frame` ms.
    std::vector<std::string> Look(const platform::ToolEvents& tools, bool dialog, double now, double frame) {
        std::vector<std::string> lines;
        if (!dialog && tools.Unfinished()) {
            if (tools.WaitsForTurn())
                for (Event& e : open_) e.why = tools.RefusedBy();
            return lines;
        }
        const double published = tools.FinishedAt();
        for (const Event& e : open_) {
            const double ms = (!dialog && published > e.taken ? published : now) - e.arrived;
            ms_[e.kind].push_back(ms);
            if (ms <= frame) continue;
            char text[200];
            std::snprintf(text, sizeof text, "input %s %s ms=%.1f line=%.1f for=%s", kNames[e.kind], e.name.c_str(), ms, e.taken - e.arrived, e.why.c_str());
            lines.emplace_back(text);
        }
        open_.clear();
        return lines;
    }
    // At the end: per kind how many, the median, the 90th and 99th percentile (nearest rank) and the longest, in ms. Nothing timed: no lines.
    std::vector<std::string> Summary() const {
        std::vector<std::string> lines;
        if (std::all_of(ms_, ms_ + kKinds, [](const std::vector<double>& ms) { return ms.empty(); })) return lines;
        for (int kind = 0; kind < kKinds; ++kind) {
            std::vector<double> ms = ms_[kind];
            std::sort(ms.begin(), ms.end());
            const auto rank = [&ms](std::size_t percent) { return ms.empty() ? 0.0 : ms[(ms.size() * percent + 99) / 100 - 1]; };
            char text[160];
            std::snprintf(text, sizeof text, "input summary %s n=%zu median=%.1f p90=%.1f p99=%.1f max=%.1f", kNames[kind], ms.size(), rank(50), rank(90), rank(99),
                          rank(100));
            lines.emplace_back(text);
        }
        return lines;
    }

private:
    static constexpr const char* kNames[kKinds] = {"click", "key", "wheel", "drag"};
    struct Event {
        Kind kind;
        std::string name;
        double arrived, taken;
        std::string why;
    };
    std::vector<Event> open_;   // taken, not finished
    std::vector<double> ms_[kKinds];
    std::string why_;
    double keptAt_ = -1;
};

}  // namespace native
