// Where the automata are drawn between two steps (render/scene/MovingPlaces.h, built-in mod "simthread"): what a packet does to a car on its
// way, and how the timing rules compare on lists of packet times. The lists here are made up. Recorded ones (the script word `motionlog
// times FILE`) are given as arguments or in OCB_PACKET_TIMES, with spaces between; then their tables are printed too.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "render/scene/MovingPlaces.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
using scene::MovingPlace;
using scene::MovingPlaces;
using scene::MovingRule;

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
constexpr MovingRule kHundred{MovingRule::By::Stamp, 1.0f, 100.0f};   // there 100 ms after the stamp: easy to reckon with
float X(const MovingPlaces& places, double now, std::size_t row = 0) { return places.At(row, places.Fraction(now)).place[0]; }

// Even, late, early and left-out packets: the car is always between where it was and its newest place, and never goes back.
void NeverBack() {
    for (const MovingRule rule : {MovingRule{}, kHundred, MovingRule{MovingRule::By::Mean, 1.15f}, MovingRule{MovingRule::By::Longest, 1.0f}}) {
        MovingPlaces places(rule);
        double now = 0.0;
        float drawn = 0.0f, newest = 0.0f;
        std::uint32_t ticks = 0;
        for (const int gap : {33, 33, 33, 33, 90, 33, 12, 33, 250, 20, 33, 66, 33, 33, 400, 33, 5, 33}) {   // 66: one was left out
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
}

void Relocated() {
    MovingPlaces places(kHundred);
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
        CHECK(take(row) == row.place[0]);
    }
    places.Clear();
    CHECK(take(row) == row.place[0]);
    row.flags = 0;
    places.Clear();
    row.place[0] += 5.0f;
    CHECK(take(row) == row.place[0]);
}

// Many come and go in another order: each goes on from its own place.
void ManyNumbers() {
    MovingPlaces places(kHundred);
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
    MovingPlaces places(kHundred);
    places.Take({Row(1, 0.0f), Row(2, 0.0f)}, 0.0, 0.0, 1);
    places.Take({Row(1, 10.0f), Row(2, 20.0f)}, 100.0, 100.0, 2);
    CHECK(Close(X(places, 150.0), 5.0f));
    places.Take({Row(2, 20.0f), Row(1, 10.0f), Row(3, 7.0f)}, 150.0, 100.0, 2);
    CHECK(Close(X(places, 150.0), 10.0f) && Close(X(places, 150.0, 1), 5.0f) && X(places, 150.0, 2) == 7.0f);
    CHECK(Close(X(places, 175.0), 15.0f) && Close(X(places, 200.0), 20.0f));
    places.Take({Row(2, 22.0f)}, 210.0, 100.0, 2);   // no tick moved it: it was put there
    CHECK(X(places, 210.0) == 22.0f);
    // The same car with and without such packets, by a rule that counts from when a packet is taken.
    MovingPlaces with({MovingRule::By::Mean, 1.15f}), without({MovingRule::By::Mean, 1.15f});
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

// Two models of one automaton (its body and its headlights) keep their distance on a bend, and the turn is the heading's.
void OneShift() {
    MovingPlaces places(kHundred);
    places.Take({Row(1, 0.0f, 0.0f, 1.0f, 0.0f)}, 0.0, 0.0, 1);
    places.Take({Row(1, 8.0f, 6.0f, 0.0f, 3.0f)}, 100.0, 100.0, 2);   // a right angle: the new heading at once
    CHECK(Close(places.At(0, 0.5f).heading[2], 1.0f));
    places.Take({Row(1, 8.0f, 6.0f, 0.0f, 1.0f)}, 300.0, 300.0, 3);
    places.Take({Row(1, 10.0f, 10.0f, 0.6f, 0.8f)}, 400.0, 400.0, 4);
    const float a[3] = {10.0f, 0.0f, 10.0f}, b[3] = {10.0f + 2.0f * 0.6f, 1.0f, 10.0f + 2.0f * 0.8f};   // its middle, and a lamp 2 m ahead and 1 m up
    for (const float f : {0.0f, 0.3f, 0.7f, 1.0f}) {
        const scene::MovingShift shift = places.Shift(0, f);
        const MovingPlaces::Pose pose = places.At(0, f);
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

// ---- the timing rules ----
struct Packet {
    double taken, stamp;   // ms
    float place;           // of a car that drives 1 m in 20 ms of its animation ticks
    std::uint32_t ticks;
};
constexpr float kPerMs = 0.05f;
constexpr double kPicture = 1000.0 / 114.0;

// Steps `gaps` ms apart, each ready some ms after its stamp and taken with the next picture. Gaps below 0: the game is paused.
std::vector<Packet> Made(const std::function<double(int)>& gap, int count) {
    std::vector<Packet> out;
    double stamp = 0.0;
    float place = 0.0f;
    for (int k = 0; k < count; ++k) {
        const double ready = stamp + 10.0 + k * 7 % 11;
        out.push_back({std::ceil(ready / kPicture) * kPicture, stamp, place, static_cast<std::uint32_t>(k) + 1});
        const double next = gap(k);
        stamp += std::fabs(next);
        if (next > 0) place += kPerMs * static_cast<float>(std::min(next, 500.0));   // the most a tick is given
    }
    return out;
}
std::vector<Packet> Recorded(const std::string& path) {   // a car that drives all the time, as long as the ticks come
    std::ifstream in(path);
    std::vector<Packet> out;
    for (std::string line; std::getline(in, line);) {
        std::istringstream words(line);
        double taken = 0, stamp = 0;
        std::uint32_t number = 0, ticks = 0;
        std::string kind;
        if (line.starts_with('#') || !(words >> taken >> stamp >> number >> ticks >> kind) || kind == "left") continue;
        const float place = out.empty() ? 0.0f : out.back().place + kPerMs * static_cast<float>(std::clamp(stamp - out.back().stamp, 0.0, 500.0));
        out.push_back({taken, stamp, place, ticks});
    }
    return out;
}

// A file as MotionLog::WriteTimes writes it: a packet that was left out is not one, what is made for the view alone moves nothing.
void ReadsFile() {
    const std::string path = (std::filesystem::temp_directory_path() / ("packets-" + std::to_string(getpid()))).string();
    std::ofstream(path) << "# taken_ms stamp_ms packet ticks kind(step|view|left) rows rows_ms take_ms\n"
                           "20.500 10.000 7 3 step 12 0.0100 0.0020\n30.000 10.000 8 3 view 12 0.0100 0.0020\n"
                           "55.000 45.000 9 4 left 12 0.0100 0.0000\n90.000 80.000 10 5 step 12 0.0100 0.0020\n";
    const std::vector<Packet> packets = Recorded(path);
    std::filesystem::remove(path);
    CHECK(packets.size() == 3);
    if (packets.size() != 3) return;
    CHECK(packets[0].taken == 20.5 && packets[0].stamp == 10.0 && packets[0].ticks == 3 && packets[1].ticks == 3 && packets[1].place == packets[0].place);
    CHECK(packets[2].taken == 90.0 && packets[2].ticks == 5 && Close(packets[2].place, 70.0f * kPerMs));
}

struct Result {
    double stands = 0.0;    // share of the pictures of a driving car in which it stands
    double fastest = 0.0;   // its highest drawn speed, in shares of its own
    double change = 0.0;    // the longest change of it from one picture to the next
    double lag = 0.0, longestLag = 0.0;   // ms behind where it is at that moment
    bool back = false;
};
using Drawn = std::function<float(double now, const Packet* taken)>;   // where the car is drawn now; taken: with this packet, just taken
Result Replay(const std::vector<Packet>& packets, const Drawn& drawn) {
    Result out;
    std::size_t next = 0, truth = 0;
    int driving = 0, stands = 0, pictures = 0;
    float before = 0.0f;
    std::optional<double> speed;
    if (packets.size() < 8) return out;
    const double begin = packets[0].taken, measured = packets[7].taken;   // the first ones find the rule its history
    for (int n = 0;; ++n) {
        const double now = begin + n * kPicture;
        if (now >= packets.back().taken) break;
        const Packet* taken = nullptr;
        while (next < packets.size() && packets[next].taken <= now + 1e-6) taken = &packets[next++];
        const float x = drawn(now, taken);
        while (truth + 1 < packets.size() && packets[truth + 1].stamp <= now) ++truth;
        if (truth + 1 == packets.size()) break;
        const Packet &from = packets[truth], &to = packets[truth + 1];
        const bool drives = to.place > from.place;
        if (n > 0 && x < before - 1e-3f) out.back = true;
        if (now >= measured) {
            const double is = (x - before) / (kPerMs * kPicture);
            if (drives) {
                ++driving;
                stands += is < 0.01;
                if (speed) out.change = std::max(out.change, std::fabs(is - *speed));
                out.fastest = std::max(out.fastest, is);
                const double at = from.place + kPerMs * std::min(now - from.stamp, 500.0);
                const double lag = (at - x) / kPerMs;
                out.lag += lag;
                out.longestLag = std::max(out.longestLag, lag);
                ++pictures;
                speed = is;
            } else {
                speed.reset();
            }
        }
        before = x;
    }
    if (pictures != 0) out.lag /= pictures, out.stands = static_cast<double>(stands) / driving;
    return out;
}
Drawn By(MovingRule rule) {
    return [places = MovingPlaces(rule)](double now, const Packet* taken) mutable {
        if (taken) places.Take({Row(1, taken->place)}, now, taken->stamp, taken->ticks);
        return X(places, now);
    };
}
// A fixed delay behind the clock with the two newest places kept, for the comparison only.
Drawn TwoPlaces(double delay) {
    return [delay, a = Packet{}, b = Packet{}, any = false](double now, const Packet* taken) mutable {
        if (taken) a = any ? b : *taken, b = *taken, any = true;
        const double at = now - delay;
        return at >= b.stamp ? b.place : at <= a.stamp ? a.place : a.place + (b.place - a.place) * static_cast<float>((at - a.stamp) / (b.stamp - a.stamp));
    };
}
struct Named { const char* name; std::function<Drawn()> make; };
const std::vector<Named>& Rules() {
    static const std::vector<Named> rules = {
        {"as now: at each packet", [] { return Drawn([x = 0.0f](double, const Packet* taken) mutable { return taken ? x = taken->place : x; }); }},
        {"plan: 1.15 x mean of 4", [] { return By({MovingRule::By::Mean, 1.15f}); }},
        {"1.5 x mean of 4", [] { return By({MovingRule::By::Mean, 1.5f}); }},
        {"longest of 4", [] { return By({MovingRule::By::Longest, 1.0f}); }},
        {"1.15 x longest of 4", [] { return By({MovingRule::By::Longest, 1.15f}); }},
        {"two places, 60 ms", [] { return TwoPlaces(60.0); }},
        {"two places, 130 ms", [] { return TwoPlaces(130.0); }},
        {"stamp + 130 ms", [] { return By({MovingRule::By::Stamp, 1.0f, 130.0f}); }},
        {"stamp + longest wait", [] { return By(MovingRule{}); }},
    };
    return rules;
}
std::vector<Result> Table(const std::string& name, const std::vector<Packet>& packets) {
    std::printf("%s: %zu packets\n  %-24s %8s %9s %8s %8s %8s\n", name.c_str(), packets.size(), "rule", "stands", "fastest", "change", "lag ms", "longest");
    std::vector<Result> out;
    for (const Named& rule : Rules()) {
        const Result r = Replay(packets, rule.make());
        out.push_back(r);
        std::printf("  %-24s %7.1f%% %8.2fx %7.2fx %8.0f %8.0f%s\n", rule.name, 100.0 * r.stands, r.fastest, r.change, r.lag, r.longestLag, r.back ? "  GOES BACK" : "");
    }
    return out;
}
void Compare() {
    enum { kPlan = 1, kRecommended = 8 };
    const auto even = Table("even 33", Made([](int) { return 33.0; }, 300));
    const auto slow = Table("even 100", Made([](int) { return 100.0; }, 300));
    const auto turns = Table("33 and 100 in turn", Made([](int k) { return k % 2 ? 100.0 : 33.0; }, 300));
    const auto uneven = Table("uneven, 33 to 105", Made([](int k) { return 33.0 + k * k * 37 % 73; }, 300));
    const auto stall = Table("one of 700 among 33", Made([](int k) { return k == 100 ? 700.0 : 33.0; }, 200));
    const auto pause = Table("a pause", Made([](int k) { return k >= 80 && k < 160 ? -33.0 : 33.0; }, 240));
    for (const auto* results : {&even, &slow, &turns, &uneven, &stall, &pause})
        for (const Result& r : *results) CHECK(!r.back && r.lag > 0.0);
    CHECK(turns[kPlan].stands > 0.12 && turns[kPlan].stands < 0.25);   // the review's 18 %
    for (const auto* results : {&even, &slow, &turns}) CHECK((*results)[kRecommended].stands == 0.0 && (*results)[kRecommended].change < 0.2 && (*results)[kRecommended].fastest < 1.2);
    CHECK(uneven[kRecommended].stands < 0.01 && uneven[kRecommended].fastest < 1.6);
    CHECK(stall[kRecommended].fastest < 3.0 && pause[kRecommended].stands < 0.05);
}

void Cost() {
    std::vector<MovingPlace> rows;
    for (std::uint32_t n = 1; n <= 2000; ++n) rows.push_back(Row(n, static_cast<float>(n), 0.0f, 0.6f, 0.8f));
    MovingPlaces places;
    const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    double take = 1e9, shift = 1e9;
    float sum = 0.0f;
    for (std::uint32_t n = 1; n <= 50; ++n) {
        for (MovingPlace& row : rows) row.place[0] += 1.0f;
        const double a = now();
        places.Take(rows, n * 33.0, n * 33.0, n);
        const double b = now();
        for (std::size_t i = 0; i < rows.size(); ++i) sum += places.Shift(i, 0.5f).to[0];
        const double c = now();
        take = std::min(take, b - a);
        shift = std::min(shift, c - b);
    }
    CHECK(sum > 0.0f && places.Bytes() < 1u << 19);
    std::printf("2000 automata (this build has the checks in it): taking a packet %.3f ms, all shifts %.3f ms, %zu bytes\n", take, shift, places.Bytes());
}
}  // namespace

int main(int argc, char** argv) {
    NeverBack();
    Relocated();
    ManyNumbers();
    ViewOnly();
    OneShift();
    ReadsFile();
    Compare();
    Cost();
    std::vector<std::string> files(argv + 1, argv + argc);
    if (const char* given = std::getenv("OCB_PACKET_TIMES")) {
        std::istringstream words(given);
        files.insert(files.end(), std::istream_iterator<std::string>(words), {});
    }
    for (const std::string& file : files) {
        const std::vector<Packet> packets = Recorded(file);
        CHECK(packets.size() >= 8);
        for (const Result& r : Table(file, packets)) CHECK(!r.back);
    }
    std::printf("%s\n", failures ? "FAILED" : "moving places: all checks passed");
    return failures ? 1 : 0;
}
