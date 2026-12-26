// SC4_PERFLOG (port): where a long picture's time went, from its start to the next one's: the frame line's laps and what lies between them
// (the wait for the display, the window system's events, the input). Each part with the time in which the main thread ran: a part that took
// long and did not run stood. Main thread only.
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "platform/PerfLog.h"

namespace native {

class PictureParts {
public:
    static constexpr double kLong = 50.0;   // ms: a picture that took less has no line
    struct Clocks {   // ms: the time, that in which this thread ran, that of all the game's threads together, that in which this one wrote the log
        double wall = 0, own = 0, all = 0, log = 0;
        static Clocks Now() {
            const auto ran = [](clockid_t clock) {
                timespec t{};
                clock_gettime(clock, &t);
                return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
            };
            return {platform::PerfNowMs(), ran(CLOCK_THREAD_CPUTIME_ID), ran(CLOCK_PROCESS_CPUTIME_ID), platform::PerfLogMs()};
        }
    };
    // What came since the last call was `name`'s.
    void Part(const char* name, const Clocks& now = Clocks::Now()) {
        auto part = std::find_if(parts_.begin(), parts_.end(), [&](const One& one) { return std::strcmp(one.name, name) == 0; });
        if (part == parts_.end()) part = parts_.insert(part, {name});
        part->ms += now.wall - last_.wall;
        part->ran += now.own - last_.own;
        last_ = now;
    }
    // One is shown. A second one before the next Start: a dialog's or a load's own loop shows them, and the time is not one picture's: no line.
    void Presented() {
        if (shown_) started_ = false;
        shown_ = true;
    }
    // A picture starts: the line of the one before if that was long, else nothing. Longest part first, each as ms/ran; none under half a ms.
    std::string Start(const Clocks& now = Clocks::Now()) {
        Part("between", now);
        std::string line;
        if (started_ && now.wall - first_.wall >= kLong) {
            char text[160];
            std::snprintf(text, sizeof text, "long picture %.1f ms (ran %.1f, all threads %.1f, wrote the log %.1f):", now.wall - first_.wall,
                          now.own - first_.own, now.all - first_.all, now.log - first_.log);
            line = text;
            std::stable_sort(parts_.begin(), parts_.end(), [](const One& a, const One& b) { return a.ms > b.ms; });
            for (const One& part : parts_) {
                if (part.ms < 0.5) break;
                std::snprintf(text, sizeof text, " %s %.1f/%.1f", part.name, part.ms, part.ran);
                line += text;
            }
        }
        parts_.clear();
        first_ = now;
        started_ = true;
        shown_ = false;
        return line;
    }

private:
    struct One {
        const char* name;
        double ms = 0, ran = 0;
    };
    std::vector<One> parts_;
    Clocks first_, last_;
    bool started_ = false, shown_ = false;
};

}  // namespace native
