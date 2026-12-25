// Where the automata are drawn between two steps (render/scene/MovingPlaces.h, built-in mod "simthread"): what a packet does to a car on its
// way, and how the timing rules compare. They are compared on made-up examples here, and on what the game recorded (the script word
// `motionlog`; sc4/MotionLog.h): its files are given as arguments or in OCB_MOTION_LOGS, with spaces between, and a table is printed of each.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

#include "render/scene/MovingPlaces.h"
#include "sc4/MotionLog.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
using scene::MovingPlace;
using scene::MovingPlaces;
using scene::MovingPlacesBy;

// Another rule: it is there `ms` after its step's time stamp.
struct FixedTime {
    double ms = 100.0, start = 0.0, end = 0.0;
    double End() const { return end; }
    void Step(double now, double stamp) { start = now, end = std::max(stamp + ms, now + 33.0); }
    float Fraction(double now) const { return now >= end ? 1.0f : now <= start ? 0.0f : static_cast<float>((now - start) / (end - start)); }
};
using RuledPlaces = MovingPlacesBy<FixedTime>;   // there 100 ms after the stamp: easy to reckon with

bool Close(float a, float b, float by = 1e-3f) { return std::fabs(a - b) <= by; }
MovingPlace Row(std::uint32_t number, float x, float z = 0.0f, float hx = 1.0f, float hz = 0.0f) {
    MovingPlace row;
    row.number = number;
    row.place[0] = x;
    row.place[2] = z;
    row.heading[0] = hx;
    row.heading[2] = hz;
    return row;
}
template <class Time> float X(const MovingPlacesBy<Time>& places, double now, std::size_t row = 0) { return places.At(row, places.Fraction(now)).place[0]; }

// Even, late, early and left-out packets: the car is always between where it was and its newest place, and never goes back.
void NeverBack() {
    MovingPlaces places;
    double now = 0.0;
    float drawn = 0.0f, newest = 0.0f;
    std::uint32_t ticks = 0;
    for (const int gap : {33, 33, 33, 33, 90, 33, 12, 33, 250, 20, 33, 66, 33, 33, 400, 33, 5, 33, 900, 33}) {   // 66: one was left out
        for (const double end = now + gap; ticks != 0 && now < end; now += 4.0) {
            const float x = X(places, now);
            CHECK(x >= drawn - 1e-4f && x <= newest + 1e-4f);
            drawn = x;
        }
        if (ticks != 0) drawn = X(places, now);
        newest += 0.05f * static_cast<float>(gap);
        places.Take({Row(7, newest)}, now, now - 10.0, ++ticks);
        const float at = X(places, now);
        CHECK(ticks == 1 ? at == newest : Close(at, drawn));   // it goes on from where it is
        drawn = at;
    }
    CHECK(X(places, now + 1000.0) == newest);   // and stands at the newest place: never further
}

void Relocated() {
    RuledPlaces places;
    double now = 0.0;
    std::uint32_t ticks = 0;
    const auto take = [&](const MovingPlace& row) {
        now += 100.0;
        places.Take({row}, now, now, ++ticks);
        return X(places, now);
    };
    CHECK(take(Row(1, 0.0f)) == 0.0f);
    CHECK(take(Row(1, 10.0f)) == 0.0f);
    CHECK(take(Row(2, 20.0f)) == 20.0f);                             // another automaton
    CHECK(take(Row(2, 20.0f + MovingPlaces::kJump - 1.0f)) == 20.0f);
    CHECK(take(Row(2, 200.0f)) == 200.0f);                           // over the limit
    MovingPlace row = Row(2, 210.0f);
    row.relocations = 1;
    CHECK(take(row) == 210.0f);                                      // near, but it was put there
    row.place[0] = 220.0f;
    CHECK(take(row) == 210.0f);
    for (const std::uint8_t flag : {MovingPlace::kDriven, MovingPlace::kFollowed}) {
        row.flags = flag;
        row.place[0] += 10.0f;
        if (flag == MovingPlace::kFollowed) {   // that goes its way as any other, but in a picture that the main thread makes with the city
            CHECK(take(row) == row.place[0] - 10.0f);
            row.place[0] += 10.0f;
            now += 100.0;
            places.Take({row}, now, now, ++ticks, MovingPlaces::kNone, MovingPlace::kNow);
            CHECK(X(places, now) == row.place[0]);
        } else {
            CHECK(take(row) == row.place[0]);
        }
    }
}

// Many come and go in another order: each goes on from its own place.
void ManyNumbers() {
    RuledPlaces places;
    std::vector<MovingPlace> rows;
    for (std::uint32_t n = 1; n <= 3000; ++n) rows.push_back(Row(n * 5, static_cast<float>(n)));
    places.Take(rows, 0.0, 0.0, 1);
    std::reverse(rows.begin(), rows.end());
    std::erase_if(rows, [](const MovingPlace& row) { return row.number % 3 == 0; });
    for (MovingPlace& row : rows) row.place[0] += 2.0f;
    rows.push_back(Row(1, 5.0f));
    places.Take(rows, 100.0, 100.0, 2);
    int wrong = 0;
    for (std::size_t i = 0; i < rows.size(); ++i)
        wrong += !Close(X(places, 150.0, i), rows[i].number == 1 ? 5.0f : rows[i].place[0] - 1.0f);
    CHECK(rows.size() == 2001 && wrong == 0);
}

// A packet that was made for the view alone does not start the time again.
void ViewOnly() {
    RuledPlaces places;
    places.Take({Row(1, 0.0f), Row(2, 0.0f)}, 0.0, 0.0, 1);
    places.Take({Row(1, 10.0f), Row(2, 20.0f)}, 100.0, 100.0, 2);
    CHECK(Close(X(places, 150.0), 5.0f));
    places.Take({Row(2, 20.0f), Row(1, 10.0f), Row(3, 7.0f)}, 150.0, 100.0, 2);
    CHECK(Close(X(places, 150.0), 10.0f) && Close(X(places, 150.0, 1), 5.0f) && X(places, 150.0, 2) == 7.0f);
    CHECK(Close(X(places, 175.0), 15.0f) && Close(X(places, 200.0), 20.0f));
    places.Take({Row(2, 22.0f)}, 210.0, 100.0, 2);   // no tick moved it: it was put there
    CHECK(X(places, 210.0) == 22.0f);
    // The same car with and without such packets, by the game's rule.
    MovingPlaces with, without;
    int differs = 0;
    for (std::uint32_t k = 1; k <= 20; ++k) {
        const double now = k * 100.0;
        const std::vector<MovingPlace> rows = {Row(1, static_cast<float>(k))};
        with.Take(rows, now, now, k);
        without.Take(rows, now, now, k);
        for (double t = now; t < now + 100.0; t += 10.0) {
            if (t == now + 30.0 || t == now + 60.0) with.Take(rows, t, now, k);
            differs += X(with, t) != X(without, t);
        }
    }
    CHECK(differs == 0);
}

// A pause: the steps go on with their ticks and move nothing, or only another one. The car arrives when it would have, on the same way, and does
// not move any more. When it goes on it starts from there. A gap (a stall) starts the time anew: with the longest delay.
void Pauses() {
    for (const float other : {0.0f, 1.0f}) {   // what the other one moves in a step of the pause
        MovingPlaces places, without;
        double now = 0.0;
        float x = 0.0f, z = 0.0f;
        std::uint32_t ticks = 0;
        const auto take = [&] {
            now += 33.0;
            places.Take({Row(1, x), Row(2, 5.0f, z)}, now, now - 10.0, ++ticks);
        };
        for (int i = 0; i < 10; ++i) x += 1.0f, take();
        without = places;
        const double there = now - 10.0 + places.Delay();
        CHECK(X(places, now) < x && there > now + 33.0);
        std::vector<scene::MovingShift> shifts;
        for (int i = 0; i < 40; ++i) {
            z += other;
            take();
            for (const double at : {now, now + 16.0}) {
                CHECK(Close(X(places, at), X(without, at)) && (at < there || X(places, at) == x));
                CHECK(places.OnItsWay(0) == (now < there) && places.OnItsWay(1) == (other != 0.0f));
                places.Shifts(places.Fraction(at), shifts);
                CHECK(shifts.empty() == (at >= there && other == 0.0f) && (shifts.empty() || shifts[0].moves == (at < there)));
            }
        }
        x += 1.0f;
        take();
        CHECK(X(places, now) == x - 1.0f && X(places, now + 5.0) > x - 1.0f && X(places, now + 5.0) < x);
        now += 600.0;
        x += 1.0f;
        take();
        CHECK(X(places, now) == x - 1.0f && places.Delay() == scene::MovingTime::kLongest && places.Fraction(now + 230.0) < 1.0f && places.Fraction(now + 240.0) == 1.0f);
    }
}

// A car that stops at a light: its place stands, its heading still turns a little with every step. It arrives all the same, and turns there.
void TurnsWhereItStands() {
    MovingPlaces places;
    double now = 0.0, there = 0.0;
    std::uint32_t ticks = 0;
    for (int i = 0; i < 40; ++i) {
        now += 33.0;
        places.Take({Row(1, std::min(static_cast<float>(i), 9.0f), 0.0f, 1.0f, 0.02f * static_cast<float>(i))}, now, now - 10.0, ++ticks);
        if (i == 9) there = now - 10.0 + places.Delay();
        CHECK(i < 10 || (X(places, now) < 9.0f) == (now < there));
        if (now < there || i < 10) continue;
        const float a = places.At(0, places.Fraction(now)).heading[2], b = places.At(0, places.Fraction(now + 16.0)).heading[2];
        CHECK(X(places, now + 16.0) == 9.0f && b > a && b < places.At(0, 1.0f).heading[2]);
    }
    CHECK(there > 0.0 && there < now - 500.0);
}

// A packet comes after the car had arrived: it goes on in this picture, by the time since the picture before or since it arrived, and evenly to its
// newest place. One that stood and starts, one that waits after a pause, and all after a gap: from where they stand.
void Late() {
    for (const double before : {225.0, 150.0, 235.0}) {   // the way was over at 200
        RuledPlaces places;
        places.Take({Row(1, 0.0f), Row(2, 5.0f)}, 0.0, 0.0, 1);
        places.Take({Row(1, 10.0f), Row(2, 5.0f)}, 100.0, 100.0, 2, 90.0);
        CHECK(X(places, 100.0) == 0.0f);   // the first one, and it stood
        places.Take({Row(1, 20.0f), Row(2, 15.0f)}, 235.0, 235.0, 3, before);
        const double start = std::max(before, 200.0);
        for (const double now : {235.0, 280.0, 334.0}) CHECK(Close(X(places, now), 10.0f + static_cast<float>(10.0 * (now - start) / (335.0 - start))));
        CHECK(X(places, 235.0, 1) == 5.0f && X(places, 335.0) == 20.0f && X(places, 400.0) == 20.0f);
        places.Take({Row(1, 20.0f), Row(2, 15.0f)}, 435.0, 435.0, 4, 430.0);   // a pause
        places.Take({Row(1, 30.0f), Row(2, 25.0f)}, 635.0, 635.0, 5, 630.0);
        CHECK(X(places, 635.0) == 20.0f && X(places, 635.0, 1) == 15.0f);
        places.Take({Row(1, 40.0f), Row(2, 35.0f)}, 1235.0, 1235.0, 6, 1230.0);
        CHECK(X(places, 1235.0) == 30.0f);
    }
}

// A packet without rows (the mod goes off, a tutorial city): nothing is remembered, neither a place nor the time.
void Cleared() {
    MovingPlaces places;
    for (std::uint32_t k = 1; k <= 3; ++k) places.Take({Row(1, static_cast<float>(k))}, k * 200.0, k * 200.0, k);
    CHECK(X(places, 600.0) < 2.1f && places.Delay() > 0.0);
    places.Take({}, 610.0, 600.0, 3);
    CHECK(places.Fraction(610.0) == 1.0f && places.Delay() == 0.0);
    places.Take({Row(1, 4.0f)}, 620.0, 620.0, 4);
    CHECK(X(places, 620.0) == 4.0f);
}

// The delay in numbers: 10 ms more than the longest of the last four waits, which it falls back from by a tenth; a stall is none of them.
void Delays() {
    scene::MovingTime time;
    double now = 0.0;
    const auto step = [&](double gap, double old = 10.0) {
        now += gap;
        time.Step(now, now - old);
        return time.Delay();
    };
    for (int i = 0; i < 40; ++i) step(40.0);
    CHECK(Close(static_cast<float>(step(40.0)), 60.0f) && step(100.0) == 120.0);   // 40 and 100 from step to step, 10 from the stamp
    for (int i = 0; i < 3; ++i) CHECK(step(40.0) == 120.0);
    CHECK(step(40.0) == 116.0 && step(40.0) == 112.0);
    CHECK(step(600.0) == scene::MovingTime::kLongest && step(40.0) == 246.0);
    step(40.0, 240.0);   // it is late: there is a little time left all the same
    CHECK(time.Fraction(now + 32.0) < 1.0f && time.Fraction(now + 33.0) == 1.0f);
}

// The drawing's walk over a packet: 20 x 1 quadrants of 32 m along x of which 5 to 9 are in view, cars in them that drove 30 m.
struct Road {
    scene::MoverDrawing drawing{1u << 20};
    double now = 1000.0;
    std::uint32_t ticks = 0;
    struct Car { std::uint32_t number; float x; scene::Moving::Kind kind = scene::Moving::Kind::Plain; std::uint32_t list = 0; };
    void Take(const std::vector<Car>& cars, bool step = true) {
        scene::MoverPicture& in = drawing.link.PacketBody();
        in.Clear();
        in.x0 = 5, in.x1 = 9, in.z0 = in.z1 = 0;
        in.pitch = 32.0f;
        in.projection[0] = 0.001f;   // farther along x is nearer
        std::vector<std::vector<std::uint32_t>> held(20);
        for (const Car& car : cars) {
            scene::Moving& m = in.moving.emplace_back();
            m.kind = car.kind;
            m.list = static_cast<std::uint8_t>(car.list);
            m.box = {{car.x - 4.0f, 0.0f, 0.0f}, {car.x + 4.0f, 2.0f, 2.0f}};
            m.x0 = static_cast<int>(m.box.min[0] / 32.0f);
            for (int q = m.x0; q <= static_cast<int>(m.box.max[0] / 32.0f); ++q) held[static_cast<std::size_t>(q)].push_back(static_cast<std::uint32_t>(in.moving.size()) - 1);
            if (car.number == 0) continue;
            in.places.push_back(Row(car.number, car.x));
            m.row = static_cast<std::uint32_t>(in.places.size());
        }
        for (int q = 0; q < 20; ++q) {
            const auto begin = static_cast<std::uint32_t>(in.order.size());
            in.order.insert(in.order.end(), held[static_cast<std::size_t>(q)].begin(), held[static_cast<std::size_t>(q)].end());
            if (in.order.size() != begin) in.quadrants.push_back({q, 0, begin, static_cast<std::uint32_t>(in.order.size())});
        }
        in.ticks = {ticks += step, now};
        drawing.link.Publish();
        CHECK(drawing.Acquire(now));
    }
    std::vector<std::uint32_t> Drawn(double at, int list = 0) {   // the cars' numbers in their order
        drawing.Walk(at);
        std::vector<std::uint32_t> out;
        const scene::MoverPicture& in = drawing.link.Current().body;
        for (const auto& entry : drawing.lists[list]) out.push_back(entry.model->row ? in.places[entry.model->row - 1].number : 0);
        return out;
    }
};
void Walks() {
    using Numbers = std::vector<std::uint32_t>;
    using Kind = scene::Moving::Kind;
    Road road;
    road.Take({{1, 200.0f}, {2, 240.0f}, {3, 150.0f}, {4, 310.0f}, {5, 312.0f, Kind::Recorded}, {0, 330.0f}, {6, 260.0f, Kind::Sprite}, {7, 319.0f}});
    CHECK(road.Drawn(road.now) == Numbers({7, 5, 4, 6, 2, 1}));   // the first packet: all where it has them
    const double taken = road.now += 1.0;
    // 1 passes 2. 3 comes into the view, 4 and 5 leave it; what stands beyond its edge stays out. 7 goes over the edge and has two quadrants.
    road.Take({{1, 230.0f}, {2, 215.0f}, {3, 180.0f}, {4, 340.0f}, {5, 342.0f, Kind::Recorded}, {0, 330.0f}, {6, 280.0f, Kind::Sprite}, {7, 323.0f}});
    CHECK(road.Drawn(taken) == Numbers({7, 5, 4, 6, 2, 1, 3}) && road.drawing.fraction == 0.0f);   // by where they are drawn, 5's written calls too
    CHECK(road.Drawn(taken + 95.0) == Numbers({5, 4, 7, 6, 1, 2, 3}));
    const scene::MovingShift* shift = road.drawing.ShiftOf(road.drawing.link.Current().body.moving[0]);
    CHECK(shift && shift->to[0] > 225.0f && shift->to[0] < 230.0f && road.drawing.ShiftOf(road.drawing.link.Current().body.moving[4]));
    CHECK(road.Drawn(taken + 200.0) == Numbers({7, 6, 1, 2, 3}) && road.drawing.fraction == 1.0f && road.drawing.lists[0].size() == 5);   // there, by the clock alone
    CHECK(road.Drawn(scene::MoverDrawing::kNewest) == Numbers({7, 6, 1, 2, 3}));
    {   // more than a quadrant in one packet, out of the view and into it: 51 m, from one side of its edge to the second quadrant behind it and back
        Road fast;
        fast.Take({{1, 315.0f}, {2, 165.0f}, {3, 366.0f}, {4, 114.0f}, {5, 240.0f}});
        CHECK(fast.Drawn(fast.now) == Numbers({1, 5, 2}));
        const double at = fast.now += 1.0;
        fast.Take({{1, 366.0f}, {2, 114.0f}, {3, 315.0f}, {4, 165.0f}, {5, 240.0f}});
        const std::vector<std::uint32_t> drawn = fast.Drawn(at);
        for (const std::uint32_t number : {1u, 2u, 5u}) CHECK(std::count(drawn.begin(), drawn.end(), number) == 1);
        CHECK(fast.Drawn(at + 200.0) == Numbers({3, 5, 4}));
        std::vector<scene::MovingShift> shifts;
        CHECK(Close(fast.drawing.places.Shifts(0.0f, shifts), 51.0f) && Close(fast.drawing.places.Shifts(0.5f, shifts), 25.5f) && fast.drawing.places.Shifts(1.0f, shifts) == 0.0f);
        CHECK(scene::QuadrantsFurther(0.0f, 32.0f) == 1 && scene::QuadrantsFurther(31.0f, 32.0f) == 1 && scene::QuadrantsFurther(51.0f, 32.0f) == 2 && scene::QuadrantsFurther(51.0f, 64.0f) == 1);
    }
    road.now = taken + 40.0;   // the camera's: the way goes on. Then the city ends in the middle of it
    road.Drawn(road.now);
    const float before = road.drawing.fraction;
    road.Take({{1, 230.0f}, {2, 215.0f}}, false);
    CHECK(road.Drawn(road.now) == Numbers({2, 1}) && road.drawing.fraction == before && before > 0.2f && before < 0.8f);
    platform::MarkMainThread();
    road.drawing.Drop();
    road.drawing.link.BeginEpoch(2);
    CHECK(road.Drawn(road.now).empty() && road.drawing.fraction == 1.0f && road.drawing.places.Delay() == 0.0);
    // A plain model turns with its automaton, a sprite and a box only move.
    scene::MovingShift by;
    by.pivot[0] = 10.0f, by.to[0] = 4.0f, by.to[2] = 1.0f;
    by.axis[1] = 1.0f, by.cosine = 0.0f, by.moves = true;   // a quarter about y
    cS3DTransform at;
    at.translation[0] = 12.0f;
    const cS3DTransform moved = scene::Shifted(at, by);
    CHECK(Close(moved.translation[0], 4.0f) && Close(moved.translation[2], -1.0f) && Close(moved.rotation[2][0], -1.0f) && Close(moved.rotation[0][2], 1.0f));
    CHECK(Close(moved.rotation[0][0], 0.0f) && Close(moved.rotation[1][1], 1.0f) && moved.flags != 0);
    scene::Sprite sprite{};
    sprite.vertices[3] = {12.0f, 1.0f, 2.0f, 5, 0.5f, 0.5f};
    const scene::Sprite shown = scene::Shifted(sprite, by);
    CHECK(shown.vertices[3].x == 6.0f && shown.vertices[3].y == 1.0f && shown.vertices[3].z == 3.0f && shown.vertices[3].color == 5 && shown.vertices[0].x == -6.0f);
}

// A click: the automata on their way near its ray, the nearest first and no more than eight, each where the last picture has it.
void Clicked() {
    Road road;
    std::vector<Road::Car> cars;
    for (std::uint32_t n = 1; n <= 20; ++n) cars.push_back({n, 160.0f + 4.0f * static_cast<float>(n)});
    cars.push_back({21, 201.0f});   // it stands
    road.Take(cars);
    for (std::size_t i = 0; i < 20; ++i) cars[i].x += 10.0f;
    road.Take(cars);
    const auto near = [&](double at, float reach) {
        road.drawing.Walk(at);
        const float origin[3] = {201.0f, 100.0f, 0.0f}, down[3] = {0.0f, -1.0f, 0.0f};
        std::vector<std::pair<std::uint32_t, float>> out;
        for (const MovingPlace& place : road.drawing.DrawnNear(origin, down, reach)) out.push_back({place.number, place.place[0] * place.heading[0]});
        return out;
    };
    using Near = std::vector<std::pair<std::uint32_t, float>>;
    CHECK((near(road.now, 40.0f) == Near{{10, 200.0f}, {11, 204.0f}, {9, 196.0f}, {12, 208.0f}, {8, 192.0f}, {13, 212.0f}, {7, 188.0f}, {14, 216.0f}}));
    CHECK((near(road.now, 4.0f) == Near{{10, 200.0f}, {11, 204.0f}}));
    {   // the view's own row takes no place of an automaton's
        scene::MoverDrawing follow{1u << 20};
        for (const float x : {0.0f, 10.0f}) {
            follow.link.PacketBody().Clear();
            follow.link.PacketBody().places = {Row(3, x), Row(scene::kTheView, x)};
            follow.link.PacketBody().ticks = {x == 0.0f ? 1u : 2u, 0.0};
            follow.link.Publish();
            CHECK(follow.Acquire(1000.0));
        }
        follow.Walk(1000.0);
        const float origin[3] = {0.0f, 100.0f, 0.0f}, down[3] = {0.0f, -1.0f, 0.0f};
        const std::vector<MovingPlace> drawn = follow.DrawnNear(origin, down, 40.0f);
        CHECK(drawn.size() == 1 && drawn[0].number == 3);
        follow.Drop();
    }
    CHECK((near(road.now + 1000.0, 2.0f) == Near{{8, 202.0f}}));   // arrived: the city may have it further by now
    road.drawing.Drop();
}

// Two models of one automaton (its body and its headlights) keep their distance on a bend, and the turn is the heading's.
void OneShift() {
    RuledPlaces places;
    places.Take({Row(1, 0.0f, 0.0f, 1.0f, 0.0f)}, 0.0, 0.0, 1);
    places.Take({Row(1, 8.0f, 6.0f, 0.0f, 3.0f)}, 100.0, 100.0, 2);   // a right angle: the new heading at once
    CHECK(Close(places.At(0, 0.5f).heading[2], 1.0f));
    places.Take({Row(1, 8.0f, 6.0f, 0.0f, 1.0f)}, 300.0, 300.0, 3);
    places.Take({Row(1, 10.0f, 10.0f, 0.6f, 0.8f)}, 400.0, 400.0, 4);
    const float a[3] = {10.0f, 0.0f, 10.0f}, b[3] = {10.0f + 2.0f * 0.6f, 1.0f, 10.0f + 2.0f * 0.8f};   // its middle, and a lamp 2 m ahead and 1 m up
    for (const float f : {0.0f, 0.3f, 0.7f, 1.0f}) {
        const scene::MovingShift shift = places.Shift(0, f);
        const auto pose = places.At(0, f);
        float p[3], q[3];
        shift.Apply(a, p);
        shift.Apply(b, q);
        CHECK(Close(p[0], pose.place[0]) && Close(p[2], pose.place[2]) && Close(p[1], 0.0f));
        CHECK(Close(q[0], p[0] + 2.0f * pose.heading[0]) && Close(q[2], p[2] + 2.0f * pose.heading[2]) && Close(q[1], 1.0f));
    }
    CHECK(Close(places.At(0, 0.0f).heading[2], 1.0f) && Close(places.At(0, 0.0f).place[2], 6.0f) && places.At(0, 1.0f).place[2] == 10.0f);
    places.Take({Row(1, 11.0f, 10.0f, 0.0f, 0.0f)}, 500.0, 500.0, 5);   // no heading: only the move
    float p[3];
    places.Shift(0, 0.0f).Apply(b, p);
    CHECK(Close(p[0], b[0] - 1.0f) && Close(p[1], 1.0f) && Close(p[2], b[2]));
}

// Calls that were placed on an automaton keep their place on it, also those of the step after the packet's or before it (the effects' record).
void Rides() {
    RuledPlaces places;
    const MovingPlace rows[4] = {Row(9, 0.0f), Row(9, 6.0f, 1.0f, 0.8f, 0.6f), Row(9, 11.0f, 6.0f, 0.6f, 0.8f), Row(9, 14.0f, 12.0f, 0.0f, 1.0f)};
    for (std::uint32_t k = 0; k < 3; ++k) places.Take({Row(8, 500.0f), rows[k]}, 100.0 * k, 100.0 * k, k + 1);
    const auto ride = [&](std::uint32_t k, bool turns) {   // 2 m behind it and 1 m up, placed in step k + 1
        scene::MovingRide out;
        out.number = 9, out.ticks = k + 1, out.turns = turns;
        std::copy_n(rows[k].place, 3, out.place);
        std::copy_n(rows[k].heading, 3, out.heading);
        out.anchor[0] = out.place[0] - 2.0f * out.heading[0], out.anchor[1] = 1.0f, out.anchor[2] = out.place[2] - 2.0f * out.heading[2];
        return out;
    };
    for (int i = 0; i <= 20; ++i) {
        const float f = static_cast<float>(i) / 20.0f;
        const auto car = places.At(1, f);
        for (const std::uint32_t k : {1u, 2u, 3u})
            for (const bool turns : {false, true}) {
                const scene::MovingRide on = ride(k, turns);
                const scene::MovingShift by = places.Shift(on, f);
                float at[3] = {on.anchor[0], on.anchor[1], on.anchor[2]};
                if (by.moves) by.Apply(on.anchor, at);
                CHECK(Close(at[0], car.place[0] - 2.0f * car.heading[0], 0.05f) && Close(at[1], 1.0f, 0.05f) && Close(at[2], car.place[2] - 2.0f * car.heading[2], 0.05f));
                CHECK(turns || !by.moves || by.cosine == 1.0f);   // a billboard does not turn
            }
    }
    CHECK(!places.Shift(ride(2, true), 1.0f).moves);     // it is there
    CHECK(places.Shift(ride(1, true), 0.5f).moves && !places.Shift(ride(0, true), 0.5f).moves);   // two steps old: left behind
    scene::MovingRide other = ride(2, true);
    other.number = 77;
    CHECK(!places.Shift(other, 0.5f).moves && !places.Shift(scene::MovingRide{}, 0.5f).moves);
    double least = 1e9;
    float sum = 0.0f;
    for (int k = 0; k < 20; ++k) {
        const auto begin = std::chrono::steady_clock::now();
        for (int i = 0; i < 1000; ++i) sum += places.Shift(ride(2, false), 0.5f).to[0];
        least = std::min(least, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
    }
    CHECK(sum > 0.0f);
    std::printf("1000 effects on automata: where they are drawn, %.3f ms\n", least);
}

// ---- the timing rules, over what happened in the game: its packets in their order at their times, its pictures at theirs ----
using Log = sc4::MotionLog;
struct Take {
    Log::Packet is;
    std::vector<MovingPlace> rows;
};
struct Recording {
    struct Picture { double at; std::uint32_t packet; std::set<std::uint32_t> drawn; };   // drawn: the automata's numbers
    std::vector<Take> packets;
    std::vector<Picture> pictures;
};
// A packet's rows are of all that any picture of it drew: while the view moves, automata come and go. Of the packets after the last picture
// nothing is known: they are off.
bool Read(const std::string& path, Recording& out) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(in), {});
    const bool first = bytes.starts_with("OCBMOTN1");   // its things are without `packet`
    if (bytes.size() < 24 || !(first || bytes.starts_with("OCBMOTN2"))) return false;
    std::uint32_t counts[4];
    std::memcpy(counts, bytes.data() + 8, sizeof counts);
    const std::size_t size = first ? offsetof(Log::Thing, packet) : sizeof(Log::Thing);
    const std::size_t pictures = 24 + counts[0] * sizeof(Log::Packet), things = pictures + counts[1] * sizeof(Log::Picture);
    if (bytes.size() != things + counts[2] * size) return false;
    out = {};
    out.packets.resize(counts[0]);
    for (std::size_t i = 0; i < counts[0]; ++i) std::memcpy(&out.packets[i].is, bytes.data() + 24 + i * sizeof(Log::Packet), sizeof(Log::Packet));
    std::uint32_t last = ~0u;
    std::set<std::uint32_t> had;   // those with a row in the packet
    for (std::size_t i = 0; i < counts[1]; ++i) {
        Log::Picture picture;
        std::memcpy(&picture, bytes.data() + pictures + i * sizeof picture, sizeof picture);
        if (picture.packet >= counts[0] || (last != ~0u && picture.packet < last) || picture.first + picture.count > counts[2]) return false;
        Recording::Picture& to = out.pictures.emplace_back(Recording::Picture{picture.at, picture.packet, {}});
        for (std::uint32_t k = last == ~0u ? 0 : last + 1; k < picture.packet; ++k)
            if ((out.packets[k].is.kind & Log::Packet::kLeftOut) == 0) return false;   // it was taken, and where its automata are is not known
        if (picture.packet != last) had.clear();
        last = picture.packet;
        for (std::uint32_t k = 0; k < picture.count; ++k) {
            Log::Thing thing;
            std::memcpy(&thing, bytes.data() + things + (picture.first + k) * size, size);
            to.drawn.insert(thing.number);
            if (!had.insert(thing.number).second) continue;   // an automaton may have several models
            MovingPlace& row = out.packets[last].rows.emplace_back();
            row.number = thing.number;
            std::copy_n(thing.newest, 3, row.place);
            std::copy_n(thing.heading, 3, row.heading);
            row.flags = thing.flags;
            row.relocations = thing.relocations;
        }
    }
    out.packets.resize(last + 1);
    return true;
}

// What the game's writer writes is what is read here.
void ReadsFile() {
    scene::MoverPicture packet;
    packet.moving.resize(4);
    packet.places = {Row(5, 1.0f), Row(6, 2.0f)};
    packet.places[1].flags = MovingPlace::kDriven;
    packet.places[1].relocations = 3;
    const std::uint32_t rows[4] = {1, 2, 0, 1};
    for (int i = 0; i < 4; ++i) packet.moving[i].row = rows[i];
    Log log;
    double now = 0.0;
    log.Start(4, 100);
    const auto draw = [&] {
        CHECK(log.Draws(now += 1.0));
        for (const scene::Moving& moving : packet.moving) log.Drawn(packet, moving);
    };
    packet.ticks = {1, 0.5};
    log.Taken(packet, now += 1.0);
    draw();
    draw();
    packet.ticks = {2, 1.5};
    packet.places[0].place[0] = 9.0f;
    log.Taken(packet, now += 1.0, true);
    packet.places[0].place[0] = 3.0f;
    log.Taken(packet, now += 1.0);
    draw();
    log.Taken(packet, now += 1.0);
    const std::string path = (std::filesystem::temp_directory_path() / ("motion-" + std::to_string(getpid()))).string();
    Recording is;
    CHECK(log.Write(path) && Read(path, is));
    std::filesystem::remove(path);
    log.Stop();
    CHECK(is.packets.size() == 3 && is.pictures.size() == 3);
    if (is.packets.size() != 3 || is.pictures.size() != 3) return;
    CHECK(is.pictures[0].packet == 0 && is.pictures[1].packet == 0 && is.pictures[2].packet == 2 && is.pictures[2].at == 6.0 && is.packets[2].is.taken == 5.0);
    CHECK(is.packets[0].rows.size() == 2 && is.packets[1].rows.empty() && is.packets[1].is.kind == (Log::Packet::kStep | Log::Packet::kLeftOut));
    const Take& take = is.packets[2];
    CHECK(take.is.kind == Log::Packet::kStep && take.is.stamp == 1.5 && take.is.ticks == 2 && take.rows.size() == 2);
    CHECK(take.rows[0].number == 5 && take.rows[0].place[0] == 3.0f && take.rows[1].flags == MovingPlace::kDriven && take.rows[1].relocations == 3);
}

struct Point { float x[3]; };
float Distance(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }
struct Rule {   // where the automata of the last packet are drawn
    std::function<void(const Take&)> take;
    std::function<Point(std::size_t row, double now)> at;
};
template <class Time>
Rule By(Time time) {
    const auto places = std::make_shared<MovingPlacesBy<Time>>(time);
    const auto before = std::make_shared<double>(MovingPlaces::kNone);   // the last picture
    return {[=](const Take& t) { places->Take(t.rows, t.is.taken, t.is.stamp, t.is.ticks, *before); },
            [=](std::size_t row, double now) {
                *before = now;
                const auto pose = places->At(row, places->Fraction(now));
                return Point{{pose.place[0], pose.place[1], pose.place[2]}};
            }};
}
Rule AsNow() {
    const auto rows = std::make_shared<std::vector<MovingPlace>>();
    return {[=](const Take& t) { *rows = t.rows; }, [=](std::size_t row, double) { const float* p = (*rows)[row].place; return Point{{p[0], p[1], p[2]}}; }};
}
struct Result {
    std::size_t driving = 0;   // how often an automaton was drawn that drives: only those count
    double stands = 0.0;       // share of them where it did not move since the picture before
    double fast = 0.0, fastest = 0.0;     // its drawn speed in shares of its own: 99 % are below; the highest
    double change = 0.0;                  // of that from one picture to the next: 99 % are below
    double lag = 0.0, longestLag = 0.0;   // ms behind where it is at that moment
    std::size_t back = 0;                 // it went against its way, though it did not turn round
    std::map<std::string, std::size_t> out;   // what did not count, and why
};
// It drives if each of its last two steps, as recorded, was 5 cm or more: so what stands in a pause or before a light does not count, nor what
// starts or stops. Its own speed is the highest of the steps of the last 300 ms: before a light it is drawn on the way of a faster one. It goes
// back if it goes against every step of the last second: after a turn it is still drawn on its way there, up to twice the longest delay later.
Result Replay(const Recording& is, const Rule& rule) {
    struct Mover {
        std::uint32_t packet = 0, picture = 0;   // the last packet it was in and the last picture that drew it, from 1 on
        bool put = false;
        struct Way { double stamp; float x[3], metres, speed; };   // speed: metres in a ms
        std::vector<Way> ways;                       // it went by itself, up to that packet: the last one first
        MovingPlace newest;
        Point drawn = {};
        double speed = -1.0;                     // -1: it was not driving
    };
    std::map<std::uint32_t, Mover> movers;
    std::vector<Mover*> rows;
    std::vector<float> speeds, changes;
    Result out;
    std::uint32_t next = 0, takes = 0, ticks = ~0u;
    int steps = 0;
    double stamp = 0.0, stepped = 0.0;
    for (std::uint32_t n = 1; n <= is.pictures.size(); ++n) {
        const auto& [now, packet, drawn] = is.pictures[n - 1];
        for (; next <= packet; ++next) {
            const Take& take = is.packets[next];
            if ((take.is.kind & Log::Packet::kLeftOut) != 0) continue;
            rule.take(take);
            ++takes;
            const bool step = take.is.ticks != ticks;
            const auto ms = static_cast<float>(take.is.stamp - stamp);
            if (step) ticks = take.is.ticks, stamp = take.is.stamp, stepped = take.is.taken, ++steps;
            rows.clear();
            for (const MovingPlace& row : take.rows) {
                Mover& mover = movers[row.number];
                rows.push_back(&mover);
                const float *a = mover.newest.place, *b = row.place, moved = Distance(a, b);
                if (mover.packet == 0 || mover.packet != takes - 1) {
                    mover.ways.clear(), mover.put = false;
                } else if (row.relocations != mover.newest.relocations || moved > MovingPlaces::kJump || (!step && moved > 0.0f)) {
                    mover.ways.clear(), mover.put = true;
                } else if (step) {
                    mover.ways.insert(mover.ways.begin(), {stamp, {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, moved, moved / ms});
                    while (mover.ways.size() > 2 && stamp - mover.ways.back().stamp > 1000.0) mover.ways.pop_back();
                }
                mover.packet = takes;
                mover.newest = row;
            }
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            Mover& mover = *rows[i];
            const Point at = rule.at(i, now), was = mover.drawn;
            const bool drawnBefore = mover.picture == n - 1 && n > 1, drawnNow = drawn.contains(mover.newest.number);
            const double before = drawnBefore ? mover.speed : -1.0;
            mover.drawn = at;
            if (drawnNow) mover.picture = n;
            mover.speed = -1.0;
            const auto& ways = mover.ways;
            const int moves = ways.size() < 2 ? 0 : (ways[0].metres >= 0.05f) + (ways[1].metres >= 0.05f);
            const char* why = steps < 8                                                ? "the first steps"
                              : (mover.newest.flags & MovingPlace::kNow) != 0          ? "driven or followed"
                              : now - stepped > 250.0                                  ? "no step for 250 ms"
                              : ways.size() < 2                                        ? (mover.put ? "relocated" : "appeared")
                              : !drawnNow || !drawnBefore                              ? "not drawn in both pictures"
                              : moves == 0                                             ? "stands"
                              : moves == 1                                             ? "starts or stops"
                                                                                       : nullptr;
            if (why) {
                ++out.out[why];
                continue;
            }
            ++out.driving;
            const auto along = [&](const Mover::Way& way, const float* x) { return (way.x[0] * x[0] + way.x[1] * x[1] + way.x[2] * x[2]) / way.metres; };
            float own = 0.0f;
            bool turned = false;
            for (const Mover::Way& way : ways) {
                if (&way - ways.data() < 2 || stamp - way.stamp <= 300.0) own = std::max(own, way.speed);
                turned |= along(ways[0], way.x) < 0.0f;
            }
            mover.speed = Distance(at.x, was.x) / (own * (now - is.pictures[n - 2].at));
            out.stands += mover.speed < 0.01;
            speeds.push_back(static_cast<float>(mover.speed));
            if (before >= 0.0) changes.push_back(static_cast<float>(std::fabs(mover.speed - before)));
            const double lag = now - stamp + Distance(mover.newest.place, at.x) / own;
            out.lag += lag;
            out.longestLag = std::max(out.longestLag, lag);
            const float moved[3] = {at.x[0] - was.x[0], at.x[1] - was.x[1], at.x[2] - was.x[2]};
            out.back += !turned && along(ways[0], moved) < -1e-3f;
        }
    }
    const auto most = [](std::vector<float>& values, double share) {
        if (values.empty()) return 0.0;
        const auto at = values.begin() + static_cast<std::ptrdiff_t>(share * static_cast<double>(values.size() - 1));
        std::nth_element(values.begin(), at, values.end());
        return static_cast<double>(*at);
    };
    if (out.driving == 0) return out;
    out.stands /= static_cast<double>(out.driving);
    out.lag /= static_cast<double>(out.driving);
    out.fast = most(speeds, 0.99);
    out.fastest = most(speeds, 1.0);
    out.change = most(changes, 0.99);
    return out;
}
const std::vector<std::pair<const char*, std::function<Rule()>>> kRules = {
    {"without: at each packet", AsNow},
    {"stamp + 130 ms", [] { return By(FixedTime{130.0}); }},
    {"stamp + longest wait", [] { return By(scene::MovingTime{}); }},   // the game's
};
constexpr std::size_t kGame = 2;
std::vector<Result> Table(const std::string& name, const Recording& is) {
    std::vector<Result> out;
    for (const auto& rule : kRules) out.push_back(Replay(is, rule.second()));
    std::printf("%s: %zu packets, %zu pictures; %zu places of driving ones; not counted:", name.c_str(), is.packets.size(), is.pictures.size(), out[0].driving);
    for (const auto& [why, count] : out[0].out) std::printf(" %s %zu;", why.c_str(), count);
    std::printf("\n  99%% to, fastest, change: drawn speed over the largest of its recent recorded step speeds");
    std::printf("\n  lag ms, longest: straight distance from where it is drawn to where it is by then, divided by that speed");
    std::printf("\n  %-24s %8s %8s %8s %8s %8s %8s\n", "rule", "stands", "99% to", "fastest", "change", "lag ms", "longest");
    for (std::size_t i = 0; i < out.size(); ++i) {
        const Result& r = out[i];
        std::printf("  %-24s %7.1f%% %7.2fx %7.2fx %7.2fx %8.0f %8.0f", kRules[i].first, 100.0 * r.stands, r.fast, r.fastest, r.change, r.lag, r.longestLag);
        if (r.back != 0) std::printf("  BACK %zu", r.back);
        std::printf("\n");
    }
    return out;
}

// Made up: one car that drives 1 m in 20 ms of its animation ticks; steps `gap` ms apart, each ready some ms after its stamp and taken with the
// next picture. Gaps below 0: the game is paused. The pictures are unevenly apart; one takes `slow` ms: the packets of the meantime are taken
// one after the other then.
Recording Made(const std::function<double(int)>& gap, int count, double slow = 0.0, bool camera = false) {
    Recording out;
    double stamp = 0.0, picture = 0.0;
    float place = 0.0f;
    std::uint32_t n = 0, number = 0;
    const auto draw = [&] {
        if (!out.packets.empty()) out.pictures.push_back({picture, static_cast<std::uint32_t>(out.packets.size()) - 1, {1}});
        ++n;
        picture += n == 200 && slow != 0.0 ? slow : 7.0 + n * 5 % 7 * 0.5;
    };
    for (int k = 0; k < count; ++k) {
        const double ready = stamp + 10.0 + k * 7 % 11;
        const auto ticks = static_cast<std::uint32_t>(k) + 1;
        while (picture < ready) {
            draw();
            if (camera && n % 3 == 0 && !out.packets.empty()) {
                Take again = out.packets.back();
                again.is.taken = picture - 0.5;
                again.is.number = ++number;
                again.is.kind = 0;
                out.packets.push_back(again);
            }
        }
        out.packets.push_back({{picture - 0.25, stamp, ++number, ticks, 1, Log::Packet::kStep}, {Row(1, place)}});
        const double next = gap(k);
        stamp += std::fabs(next);
        if (next > 0) place += 0.05f * static_cast<float>(std::min(next, 500.0));   // the most a tick is given
    }
    draw();
    return out;
}
double Even(int) { return 33.0; }

// The replay itself: every packet but those left out, in order, each before the picture that was drawn from it, and nothing else.
void InOrder() {
    Recording is = Made(Even, 60, 120.0);
    is.packets[20].is.kind |= Log::Packet::kLeftOut;
    std::vector<std::uint32_t> taken;
    std::vector<std::pair<double, std::uint32_t>> drawn;
    Replay(is, {[&](const Take& t) { taken.push_back(t.is.number); },
                [&](std::size_t, double now) { drawn.push_back({now, taken.back()}); return Point{}; }});
    std::vector<std::uint32_t> all;
    std::size_t together = 0;
    for (const Take& t : is.packets)
        if (t.is.number != 21) all.push_back(t.is.number);
    CHECK(taken == all && drawn.size() == is.pictures.size());
    for (std::size_t i = 0; i < drawn.size(); ++i) {
        CHECK(drawn[i].first == is.pictures[i].at && (drawn[i].second == is.pictures[i].packet + 1 || is.pictures[i].packet == 20));
        together += i != 0 && is.pictures[i].packet > is.pictures[i - 1].packet + 1;
    }
    CHECK(together >= 1);
}
// What was made for the camera alone changes nothing, by any rule.
void Camera() {
    const Recording with = Made(Even, 100, 0.0, true), without = Made(Even, 100);
    CHECK(with.packets.size() > without.packets.size() + 50 && with.pictures.size() == without.pictures.size());
    for (const auto& rule : kRules) {
        const Result a = Replay(with, rule.second()), b = Replay(without, rule.second());
        CHECK(a.driving == b.driving && a.stands == b.stands && a.fastest == b.fastest && a.lag == b.lag);
    }
}
// The view moves within one packet: its first picture draws one car, its next both, its last only the other. Both cars have their row, and
// each counts only where the picture before drew it too.
void CameraMoves() {
    scene::MoverPicture packet;
    packet.moving.resize(2);
    packet.places = {Row(5, 0.0f), Row(6, 0.0f, 10.0f)};
    packet.moving[0].row = 1, packet.moving[1].row = 2;
    Log log;
    log.Start(36, 100);
    for (std::uint32_t k = 1; k <= 12; ++k) {
        packet.ticks = {k, k * 100.0};
        for (MovingPlace& row : packet.places) row.place[0] += 1.0f;
        double now = k * 100.0;
        log.Taken(packet, now);
        for (const int cars : {1, 3, 2}) {
            CHECK(log.Draws(now += 5.0));
            for (int i = 0; i < 2; ++i)
                if (cars & 1 << i) log.Drawn(packet, packet.moving[i]);
        }
    }
    const std::string path = (std::filesystem::temp_directory_path() / ("motion-moves-" + std::to_string(getpid()))).string();
    Recording is;
    CHECK(log.Write(path) && Read(path, is));
    std::filesystem::remove(path);
    log.Stop();
    CHECK(is.packets.size() == 12 && is.packets.back().rows.size() == 2);
    const Result r = Replay(is, AsNow());   // packets 8 to 12 count, in each the second picture's car 5 and the third's car 6
    CHECK(r.driving == 10 && r.out.contains("not drawn in both pictures") && r.out.at("not drawn in both pictures") == 20);
}
void Compare() {
    const auto even = Table("even 33", Made(Even, 300));
    const auto slow = Table("even 100", Made([](int) { return 100.0; }, 300));
    const auto turns = Table("33 and 100 in turn", Made([](int k) { return k % 2 ? 100.0 : 33.0; }, 300));
    const auto uneven = Table("uneven, 33 to 105", Made([](int k) { return 33.0 + k * k * 37 % 73; }, 300));
    const auto stall = Table("one of 700 among 33", Made([](int k) { return k == 100 ? 700.0 : 33.0; }, 200));
    const auto picture = Table("a picture of 120 ms among 33", Made(Even, 200, 120.0));
    Recording paused = Made([](int k) { return k >= 80 && k < 160 ? -33.0 : 33.0; }, 240);
    const auto pause = Table("a pause", paused);
    for (const auto* results : {&even, &slow, &turns, &uneven, &stall, &picture, &pause})
        for (const Result& r : *results) CHECK(r.back == 0 && r.lag > 0.0 && r.driving > 100);
    for (const auto* results : {&even, &slow, &turns}) CHECK((*results)[kGame].stands == 0.0 && (*results)[kGame].fastest < 1.2);
    CHECK(uneven[kGame].stands < 0.01 && stall[kGame].fastest < 3.0 && picture[kGame].fastest < 1.6);
    // By where it is, not by where it will be: in the pause it stands, and that is no fault of a rule's.
    CHECK(pause[kGame].stands == 0.0 && pause[kGame].out.at("stands") > 200 && pause[kGame].out.at("starts or stops") > 4);
    for (Take& take : paused.packets) take.rows[0].relocations = static_cast<std::uint8_t>(take.is.ticks / 100);
    CHECK(Replay(paused, AsNow()).out.contains("relocated"));
    for (Take& take : paused.packets) take.rows[0].flags = MovingPlace::kFollowed;
    CHECK(Replay(paused, AsNow()).driving == 0);
}

// What 2,000 automata cost the main thread, each with one model, all in view: more than any picture has.
void Cost() {
    scene::MoverDrawing drawing(1u << 20);
    double take = 1e9, walk = 1e9, rest = 1e9, shift = 1e9;
    float sum = 0.0f;
    const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    for (std::uint32_t k = 1; k <= 50; ++k) {
        scene::MoverPicture& in = drawing.link.PacketBody();
        in.Clear();
        in.x0 = in.x1 = in.z0 = in.z1 = 0;
        in.projection[0] = 0.001f;
        for (std::uint32_t n = 1; n <= 2000; ++n) {
            in.places.push_back(Row(n, static_cast<float>(n * 7919 % 4096) + static_cast<float>(k), 0.0f, 0.6f, 0.8f));
            in.places.back().heading[2] += 0.01f * static_cast<float>(k);
            in.movers.emplace_back().transform.translation[0] = in.places.back().place[0];
            scene::Moving& m = in.moving.emplace_back();
            m.kind = scene::Moving::Kind::Plain;
            m.at = n - 1;
            m.row = n;
            m.box = {{in.places.back().place[0], 0.0f, 0.0f}, {in.places.back().place[0] + 1.0f, 1.0f, 1.0f}};
            in.order.push_back(n - 1);
        }
        in.quadrants.push_back({0, 0, 0, 2000});
        in.ticks = {k, k * 33.0};
        drawing.link.Publish();
        const double a = now();
        CHECK(drawing.Acquire(k * 33.0));
        const double b = now();
        drawing.Walk(k * 33.0 + 5.0);
        const double c = now();
        for (const auto& entry : drawing.lists[0])
            if (const scene::MovingShift* by = drawing.ShiftOf(*entry.model)) sum += scene::Shifted(drawing.link.Current().body.movers[entry.model->at].transform, *by).translation[0];
        const double d = now();
        drawing.Walk();
        const double e = now();
        take = std::min(take, b - a), walk = std::min(walk, c - b), shift = std::min(shift, d - c), rest = std::min(rest, e - d);
    }
    CHECK(sum > 0.0f);
    std::printf("2000 automata: a packet %.3f ms more; a picture %.3f ms more (the walk %.3f, at rest %.3f; the models' places %.3f); %zu KB\n", take, walk - rest + shift, walk, rest,
                shift, (drawing.places.Bytes() + 2000 * (sizeof(scene::MovingShift) + 4 * sizeof(MovingPlace))) / 1024);
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
    CHECK(walk - rest + shift <= 0.2 && take + walk - rest + shift <= 0.3);
#endif
}
}  // namespace

int main(int argc, char** argv) {
    NeverBack();
    Relocated();
    ManyNumbers();
    ViewOnly();
    Pauses();
    TurnsWhereItStands();
    Late();
    Cleared();
    Delays();
    Walks();
    Clicked();
    OneShift();
    Rides();
    ReadsFile();
    InOrder();
    Camera();
    CameraMoves();
    Compare();
    Cost();
    std::vector<std::string> files(argv + 1, argv + argc);
    if (const char* given = std::getenv("OCB_MOTION_LOGS")) {
        std::istringstream words(given);
        files.insert(files.end(), std::istream_iterator<std::string>(words), {});
    }
    for (const std::string& file : files) {
        Recording is;
        const bool good = Read(file, is);
        CHECK(good);
        if (!good) std::printf("%s: no motion log, or with a packet whose automata are not known\n", file.c_str());
        else for (const Result& r : Table(file, is)) CHECK(r.back == 0);
    }
    std::printf("%s\n", failures ? "FAILED" : "moving places: all checks passed");
    return failures ? 1 : 0;
}
