// Where the automata are drawn between two steps (built-in mod "simthread", port). The main thread's: MoverDrawing asks where it takes a packet
// and once for each picture. scripts/tests/render_movingplaces_test.cpp compares the timing rule with others, over what the script word
// `motionlog` recorded.
//
// A step's packet has a row per automaton (MovingRow.h). Each goes from where it is drawn when the packet is taken to its new place, all by one
// fraction of one time (MovingTime). Nothing is carried further than its newest place, so nothing runs back by itself.
//
// What happens then:
// - The mod off, lockstep, a tutorial city: the packets have no rows. That clears all, and so does a city that ends or comes (MoverDrawing::Drop).
// - A pause: the steps go on and move nothing. What a step does not move arrives when it would have (Thing::hurry), and from then on nothing moves.
// - It goes on again: each starts anew from its newest place, where it stands. A gap over kAnew between two steps (a stall) starts the time anew too.
// - A packet for the camera alone (a scroll, a zoom, a turn: no animation tick since the last one): everything goes on as it was.
// - A picture without a new packet: the main loop draws the view in every frame, and the fraction goes on with the clock. At 1 all stand, and the
//   pictures are again what the packet has.
// - A packet that comes late, when a car had arrived and waited for it: it goes on in the picture that takes the packet, as far as it would have come
//   since the picture before (or since it arrived, if that was later). One that only starts now, and all after a gap over kAnew: from where they stand.
// - A new automaton, one that was put somewhere else (MovingPlace::relocations), a way over kJump, a driven one: there at once.
//   So is a followed one, and the view with it, in a picture that the main thread makes with the city: that shows the city's own camera.
// Known limit: a model that an automaton gets while it is just outside the view and moves (its headlights) has its light one picture later.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "render/scene/MovingRow.h"

namespace scene {

// How long the way of a step is drawn: it is there as long after the step's time stamp as was needed lately, the longest of the last four waits
// from a stamp to the next packet, and a little more. That grows at once and falls slowly: then nothing drives much faster than it does.
class MovingTime {
public:
    static constexpr double kMore = 10.0, kFalls = 0.1;           // ms; ms in a ms
    static constexpr double kShortest = 33.0, kLongest = 250.0;   // ms
    static constexpr double kAnew = 500.0;                        // a longer gap (a pause, a load) says nothing about the next one

    // The packet of another step is taken; stamp: when that step moved things, by the same clock.
    void Step(double now, double stamp) {
        const double gap = now - taken_;
        if (!any_) {
            delay_ = 100.0 + now - stamp;
        } else if (gap > kAnew) {   // the things are far from where they were: they get the longest time to come there
            delay_ = kLongest;
        } else {
            waits_[count_++ % 4] = now - stamp_;
            delay_ = std::max(*std::max_element(waits_, waits_ + 4) + kMore, delay_ - kFalls * gap);
        }
        delay_ = std::min(delay_, kLongest);
        start_ = taken_ = now;
        end_ = std::max(stamp + delay_, now + kShortest);
        stamp_ = stamp;
        any_ = true;
    }
    double Delay() const { return delay_; }
    double End() const { return end_; }
    float Fraction(double now) const { return now >= end_ ? 1.0f : now <= start_ ? 0.0f : static_cast<float>((now - start_) / (end_ - start_)); }

private:
    double waits_[4] = {};
    std::size_t count_ = 0;
    bool any_ = false;
    double taken_ = 0.0, stamp_ = 0.0, start_ = 0.0, end_ = 0.0, delay_ = 0.0;
};

// What is drawn elsewhere than its packet says: a move, and a turn about the automaton's place. One for all its models, so they keep together.
struct MovingShift {
    float pivot[3] = {}, to[3] = {};
    float axis[3] = {}, cosine = 1.0f;   // the shortest turn from the newest heading to the drawn one: the axis has the sine's length
    bool moves = false;                  // else it stands where the packet has it
    void Turn(const float (&r)[3], float (&out)[3]) const {
        const float along = (axis[0] * r[0] + axis[1] * r[1] + axis[2] * r[2]) / (1.0f + cosine);
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3, k = (i + 2) % 3;
            out[i] = cosine * r[i] + axis[j] * r[k] - axis[k] * r[j] + axis[i] * along;
        }
    }
    void Apply(const float (&p)[3], float (&out)[3]) const {
        const float r[3] = {p[0] - pivot[0], p[1] - pivot[1], p[2] - pivot[2]};
        Turn(r, out);
        for (int i = 0; i < 3; ++i) out[i] += to[i];
    }
};

template <class Time>   // MovingTime; the test has others
class MovingPlacesBy {
public:
    static constexpr float kJump = 64.0f;   // metres (four cells): a longer way in one step was not driven

    explicit MovingPlacesBy(Time time = {}) : time_(time) {}

    // A packet is taken. `ticks` is its count of animation ticks (MovingTicks): one with the count of the packet before is the same step seen by
    // another view, so everything goes on as it was. `before`: the time of the picture before (kNone: there is none). `atOnce`: the flags
    // (MovingPlace) of those that are drawn at their newest place.
    static constexpr double kNone = std::numeric_limits<double>::infinity();
    void Take(const std::vector<MovingPlace>& rows, double now, double stamp, std::uint32_t ticks, double before = kNone, std::uint8_t atOnce = MovingPlace::kDriven) {
        if (rows.empty()) return Clear();
        const bool step = !any_ || ticks != ticks_;
        const float fraction = time_.Fraction(now);   // the way so far
        any_ = true;
        ticks_ = ticks;
        const bool goesOn = step && now - stepped_ <= MovingTime::kAnew;
        if (step) time_.Step(now, stamp), stepped_ = now;
        const double end = time_.End();
        before_.swap(things_);
        things_.clear();
        for (const MovingPlace& row : rows) {
            Thing thing;
            thing.number = row.number;
            thing.relocations = row.relocations;
            thing.from = thing.to = PoseOf(row);
            thing.end = end;
            const Thing* was = (row.flags & atOnce) != 0 ? nullptr : Find(before_, row.number);
            if (was && was->relocations == row.relocations) {
                const bool stays = Same(was->to, thing.to);
                if (!step) {
                    if (stays) thing = *was;
                } else if (const Pose drawn = Between(*was, fraction); Near(drawn.place, row.place)) {
                    thing.from = drawn;
                    thing.drives = !std::equal(row.place, row.place + 3, was->to.place);
                    if (const double waited = now - std::max(before, was->end); goesOn && was->drives && waited > 0.0)
                        thing.from = Between(thing, static_cast<float>(waited / (waited + end - now)));
                    if (was->end < end && std::equal(row.place, row.place + 3, was->to.place)) {   // it arrives when it would have, though it may turn on
                        if (now >= was->end) {
                            std::copy(row.place, row.place + 3, thing.from.place);
                            if (stays) thing.from = thing.to;
                        } else if (stays || !std::equal(row.place, row.place + 3, drawn.place)) {
                            thing.end = was->end;
                            thing.hurry = static_cast<float>((end - now) / (was->end - now));
                        }
                    }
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
    }
    void Clear() { *this = MovingPlacesBy(Time{}); }

    struct Pose { float place[3] = {}, heading[3] = {}; };
    float Fraction(double now) const { return time_.Fraction(now); }   // one for the whole picture
    double Delay() const { return time_.Delay(); }
    std::size_t Bytes() const { return (things_.capacity() + before_.capacity()) * sizeof(Thing) + table_.capacity() * sizeof table_[0]; }
    Pose At(std::size_t row, float fraction) const { return Between(things_[row], fraction); }
    std::size_t Count() const { return things_.size(); }
    // The last step moved it, so the next one will, or it is not there yet.
    bool OnItsWay(std::size_t row) const { return !Same(things_[row].from, things_[row].to); }
    std::uint32_t Number(std::size_t row) const { return things_[row].number; }
    static MovingShift Way(const MovingPlace& from, const MovingPlace& to) { return Way(PoseOf(from), PoseOf(to)); }   // of one automaton
    MovingShift Shift(std::size_t row, float fraction) const {
        const Thing& thing = things_[row];
        if (fraction * thing.hurry >= 1.0f || Same(thing.from, thing.to)) return {};
        return Way(thing.to, Between(thing, fraction));
    }
    // That of calls written down: from where their automaton was then to where it is drawn. None if it is not in the packet, or has gone on for
    // more than a tick without them: then they were left behind (an effect that fades out).
    MovingShift Shift(const MovingRide& ride, float fraction) const {
        const Thing* const thing = Find(things_, ride.number);
        if (!thing || (!std::equal(ride.place, ride.place + 3, thing->to.place) && static_cast<std::int32_t>(ride.ticks - ticks_) < -1)) return {};
        const Pose was = PoseOf(ride), drawn = Between(*thing, fraction);
        if (Same(was, drawn) || !Near(was.place, drawn.place)) return {};
        MovingShift shift = Way(was, drawn);
        if (!ride.turns) {   // as far as its anchor
            float to[3];
            shift.Apply(ride.anchor, to);
            shift = {};
            shift.moves = true;
            std::copy(ride.anchor, ride.anchor + 3, shift.pivot);
            std::copy(to, to + 3, shift.to);
        }
        return shift;
    }
    // Every row's for one picture; none while all stand. Returns how far the furthest is drawn from where its packet has it, in metres.
    float Shifts(float fraction, std::vector<MovingShift>& out) const {
        out.clear();
        if (fraction >= 1.0f) return 0.0f;
        bool moves = false;
        float most = 0.0f;   // squared
        for (std::size_t i = 0; i < things_.size(); ++i) {
            const MovingShift& shift = out.emplace_back(Shift(i, fraction));
            if (!shift.moves) continue;
            const float way[3] = {shift.to[0] - shift.pivot[0], shift.to[1] - shift.pivot[1], shift.to[2] - shift.pivot[2]};
            moves = true;
            most = std::max(most, Dot(way, way));
        }
        if (!moves) out.clear();
        return std::sqrt(most);
    }

private:
    struct Thing {
        std::uint32_t number = 0;
        std::uint8_t relocations = 0;
        Pose from, to;
        double end = 0.0;     // when it is there: a step that did not move it changes nothing about that,
        float hurry = 1.0f;   // so of the way that is left it has done so many times the picture's fraction
        bool drives = false;  // its last step moved it
    };
    template <class Row>
    static Pose PoseOf(const Row& row) {
        Pose pose;
        std::copy(row.place, row.place + 3, pose.place);
        std::copy(row.heading, row.heading + 3, pose.heading);
        Unit(pose.heading);
        return pose;
    }
    static MovingShift Way(const Pose& from, const Pose& to) {
        MovingShift shift;
        shift.moves = true;
        std::copy(from.place, from.place + 3, shift.pivot);
        std::copy(to.place, to.place + 3, shift.to);
        const float *a = from.heading, *b = to.heading;
        if (const float cosine = Dot(a, b); cosine > 0.0f) {   // no heading: no turn
            shift.cosine = std::min(cosine, 1.0f);
            for (int i = 0; i < 3; ++i) shift.axis[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
        }
        return shift;
    }
    static bool Same(const Pose& a, const Pose& b) { return std::equal(a.place, a.place + 3, b.place) && std::equal(a.heading, a.heading + 3, b.heading); }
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
        f *= thing.hurry;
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

    Time time_;
    std::vector<Thing> things_, before_;
    std::vector<std::uint32_t> table_;   // by number: 1 + the place in things_
    std::uint32_t ticks_ = 0;
    double stepped_ = 0.0;   // when the last step's packet was taken
    bool any_ = false;
};
using MovingPlaces = MovingPlacesBy<MovingTime>;

}  // namespace scene
