// Where the automata are drawn between two steps (built-in mod "simthread", port). Not connected yet: only the motion log (sc4/MotionLog.h)
// runs it, to time it, and scripts/tests/render_movingplaces_test.cpp replays packet times against it.
//
// A step's packet has a row per automaton (MovingRow.h). Each goes from where it is drawn when the packet is taken to its new place, all by one
// fraction of one time (MovingTime). Nothing is carried further than its newest place, so nothing runs back by itself.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "render/scene/MovingRow.h"

namespace scene {

// How long the way of a step is drawn. More than one, until the packet times of real cities have decided (render_movingplaces_test.cpp).
struct MovingRule {
    enum class By : std::uint8_t {
        Mean,      // `share` of the mean of the last four times between two packets, from when it is taken
        Longest,   // the same of the longest of the four
        Stamp,     // it is there `ms` after its step's time stamp
        Wait,      // the same, but with what was needed lately: the longest of the last four waits from a stamp to the next packet, and `ms` more
    };
    By by = By::Wait;
    float share = 1.0f;
    float ms = 10.0f;
};

class MovingTime {
public:
    static constexpr double kShortest = 33.0, kLongest = 250.0;   // ms
    static constexpr double kAnew = 500.0;                        // a longer gap (a pause, a load) says nothing about the next one

    explicit MovingTime(MovingRule rule = {}) : rule_(rule) {}
    void Clear() { *this = MovingTime(rule_); }

    // The packet of another step is taken; stamp: when that step moved things, by the same clock.
    void Step(double now, double stamp) {
        if (any_ && now - taken_ <= kAnew) last_[count_++ % 4] = {now - taken_, now - stamp_};
        const std::size_t kept = std::min<std::size_t>(count_, 4);
        double sum = 0.0, longest = 0.0, wait = 0.0;
        for (std::size_t i = 0; i < kept; ++i) {
            sum += last_[i].between;
            longest = std::max(longest, last_[i].between);
            wait = std::max(wait, last_[i].wait);
        }
        if (kept == 0) sum = longest = 100.0, wait = 100.0 + now - stamp;   // the first one
        const double mean = sum / static_cast<double>(std::max<std::size_t>(kept, 1));
        switch (rule_.by) {
            case MovingRule::By::Mean: end_ = now + std::clamp(rule_.share * mean, kShortest, kLongest); break;
            case MovingRule::By::Longest: end_ = now + std::clamp(rule_.share * longest, kShortest, kLongest); break;
            case MovingRule::By::Stamp: end_ = std::max(stamp + rule_.ms, now + kShortest); break;
            case MovingRule::By::Wait:   // it grows at once and falls slowly: then nothing drives much faster than it does. After a long gap the
                // things are far from where they were: they get the longest time to come there
                delay_ = any_ && now - taken_ > kAnew ? kLongest
                                                      : std::clamp(rule_.share * wait + rule_.ms, any_ ? delay_ - 0.1 * (now - taken_) : 0.0, kLongest);
                end_ = std::max(stamp + delay_, now + kShortest);
                break;
        }
        start_ = taken_ = now;
        stamp_ = stamp;
        any_ = true;
    }
    float Fraction(double now) const { return now >= end_ ? 1.0f : now <= start_ ? 0.0f : static_cast<float>((now - start_) / (end_ - start_)); }

private:
    struct Gap { double between = 0.0, wait = 0.0; };
    MovingRule rule_;
    Gap last_[4];
    std::size_t count_ = 0;
    bool any_ = false;
    double taken_ = 0.0, stamp_ = 0.0, start_ = 0.0, end_ = 0.0, delay_ = 0.0;
};

// What is drawn elsewhere than its packet says: a move, and a turn about the automaton's place. One for all its models, so they keep together.
struct MovingShift {
    float pivot[3] = {}, to[3] = {};
    float axis[3] = {}, cosine = 1.0f;   // the shortest turn from the newest heading to the drawn one: the axis has the sine's length
    void Apply(const float (&p)[3], float (&out)[3]) const {
        const float r[3] = {p[0] - pivot[0], p[1] - pivot[1], p[2] - pivot[2]};
        const float along = (axis[0] * r[0] + axis[1] * r[1] + axis[2] * r[2]) / (1.0f + cosine);
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3, k = (i + 2) % 3;
            out[i] = to[i] + cosine * r[i] + axis[j] * r[k] - axis[k] * r[j] + axis[i] * along;
        }
    }
};

class MovingPlaces {
public:
    static constexpr float kJump = 64.0f;   // metres (four cells): a longer way in one step was not driven

    explicit MovingPlaces(MovingRule rule = {}) : time_(rule) {}
    void Clear() {   // another city: the numbers go on, but nothing of it is near
        time_.Clear();
        things_.clear();
        table_.clear();
        any_ = false;
    }

    // A packet is taken. `ticks` is its count of animation ticks (MovingTicks): one with the count of the packet before is the same step seen by
    // another view, so everything goes on as it was.
    void Take(const std::vector<MovingPlace>& rows, double now, double stamp, std::uint32_t ticks) {
        const bool step = !any_ || ticks != ticks_;
        const float fraction = time_.Fraction(now);   // the way so far
        any_ = true;
        ticks_ = ticks;
        before_.swap(things_);
        things_.clear();
        for (const MovingPlace& row : rows) {
            Thing thing;
            thing.number = row.number;
            thing.relocations = row.relocations;
            std::copy(row.place, row.place + 3, thing.to.place);
            std::copy(row.heading, row.heading + 3, thing.to.heading);
            Unit(thing.to.heading);
            thing.from = thing.to;
            const Thing* was = (row.flags & MovingPlace::kNow) != 0 ? nullptr : Find(before_, row.number);
            if (was && was->relocations == row.relocations) {
                if (!step) {
                    if (std::equal(was->to.place, was->to.place + 3, row.place)) thing.from = was->from;
                } else if (const Pose drawn = Between(*was, fraction); Near(drawn.place, row.place)) {
                    thing.from = drawn;
                }
            }
            things_.push_back(thing);
        }
        std::size_t size = 16;
        while (size < 2 * things_.size()) size *= 2;
        table_.assign(size, 0);
        for (std::size_t i = 0; i < things_.size(); ++i) {
            std::size_t at = Slot(things_[i].number);
            while (table_[at] != 0) at = (at + 1) & (size - 1);
            table_[at] = static_cast<std::uint32_t>(i) + 1;
        }
        if (step) time_.Step(now, stamp);
    }

    struct Pose { float place[3] = {}, heading[3] = {}; };
    float Fraction(double now) const { return time_.Fraction(now); }   // one for the whole picture
    Pose At(std::size_t row, float fraction) const { return Between(things_[row], fraction); }
    MovingShift Shift(std::size_t row, float fraction) const {
        const Thing& thing = things_[row];
        const Pose drawn = Between(thing, fraction);
        MovingShift shift;
        std::copy(thing.to.place, thing.to.place + 3, shift.pivot);
        std::copy(drawn.place, drawn.place + 3, shift.to);
        const float *a = thing.to.heading, *b = drawn.heading;
        if (const float cosine = Dot(a, b); cosine > 0.0f) {   // no heading: no turn
            shift.cosine = std::min(cosine, 1.0f);
            for (int i = 0; i < 3; ++i) shift.axis[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
        }
        return shift;
    }
    std::size_t Bytes() const { return (things_.capacity() + before_.capacity()) * sizeof(Thing) + table_.capacity() * sizeof(std::uint32_t); }

private:
    struct Thing {
        std::uint32_t number = 0;
        std::uint8_t relocations = 0;
        Pose from, to;
    };
    static float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
    static void Unit(float (&v)[3]) {
        const float length = std::sqrt(Dot(v, v));
        for (float& x : v) x = length > 1e-6f ? x / length : 0.0f;
    }
    static bool Near(const float* a, const float* b) {
        const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
        return Dot(d, d) <= kJump * kJump;
    }
    static Pose Between(const Thing& thing, float f) {
        if (f >= 1.0f) return thing.to;
        Pose out = thing.to;
        for (int i = 0; i < 3; ++i) out.place[i] = thing.from.place[i] + (thing.to.place[i] - thing.from.place[i]) * f;
        if (Dot(thing.from.heading, thing.to.heading) > 0.0f) {   // over a right angle the new one counts at once
            for (int i = 0; i < 3; ++i) out.heading[i] = thing.from.heading[i] + (thing.to.heading[i] - thing.from.heading[i]) * f;
            Unit(out.heading);
        }
        return out;
    }
    std::size_t Slot(std::uint32_t number) const { return (number * 2654435769u >> 8) & (table_.size() - 1); }
    const Thing* Find(const std::vector<Thing>& things, std::uint32_t number) const {   // table_ is still that of `things`
        if (table_.empty()) return nullptr;
        for (std::size_t at = Slot(number); table_[at] != 0; at = (at + 1) & (table_.size() - 1))
            if (things[table_[at] - 1].number == number) return &things[table_[at] - 1];
        return nullptr;
    }

    MovingTime time_;
    std::vector<Thing> things_, before_;
    std::vector<std::uint32_t> table_;   // by number: 1 + the place in things_
    std::uint32_t ticks_ = 0;
    bool any_ = false;
};

}  // namespace scene
