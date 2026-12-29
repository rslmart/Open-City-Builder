// The picture of the "Road with turning lane" (built-in mod "roadstyles", port): the game's own road picture with its centre line
// taken out and a solid and a broken yellow line painted on each side of a middle lane, in the picture's own yellow. Pure; metres
// with x to the right and y up from the middle of the cell, which is 16 m wide; pixels are R, G, B, A, the picture is square.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

namespace native::turninglane {

struct Point { double x = 0, y = 0; };
using Line = std::vector<Point>;

constexpr double kCell = 16, kMiddle = 2.7, kWidth = 0.375, kGap = 0.25, kDash = 5, kTaper = 6, kOldLine = 0.28, kBeyond = 6;
constexpr double kSolid = kMiddle / 2 + (kWidth + kGap) / 2, kBroken = kMiddle / 2 - (kWidth + kGap) / 2;   // from the centre line

inline double Between(Point a, Point b) { return std::hypot(b.x - a.x, b.y - a.y); }
inline double Unit(double v) { return std::clamp(v, 0.0, 1.0); }

// `count` points at even distances along the line.
inline Line Even(const Line& line, std::size_t count) {
    std::vector<double> at{0};
    for (std::size_t i = 1; i < line.size(); ++i) at.push_back(at.back() + Between(line[i - 1], line[i]));
    Line out;
    for (std::size_t n = 0, i = 1; n < count; ++n) {
        const double t = at.back() * static_cast<double>(n) / static_cast<double>(count - 1);
        while (i + 1 < line.size() && at[i] < t) ++i;
        const double f = at[i] > at[i - 1] ? Unit((t - at[i - 1]) / (at[i] - at[i - 1])) : 0;
        out.push_back({line[i - 1].x + f * (line[i].x - line[i - 1].x), line[i - 1].y + f * (line[i].y - line[i - 1].y)});
    }
    return out;
}

struct Picture {
    std::vector<std::uint8_t>& rgba;
    int n;   // pixels a side
    std::uint8_t* At(int row, int column) const { return &rgba[(static_cast<std::size_t>(row) * static_cast<std::size_t>(n) + static_cast<std::size_t>(column)) * 4]; }
    double Metres(int pixel) const { return (pixel + 0.5) * kCell / n - kCell / 2; }
    static bool Asphalt(const std::uint8_t* p) { return p[3] > 250; }
    static int Yellow(const std::uint8_t* p) { return p[0] - p[2]; }
    static bool Painted(const std::uint8_t* p) { return Asphalt(p) && Yellow(p) > 20; }
};

// Where a point lies by the line: its distance, on the left (1) or right (-1), how far along, and the line's direction there. The
// line runs on straight past both ends, so that one crossing the cell's edge at a slant is not rounded off there.
struct Place { double distance = 0, side = 1, along = 0; Point direction; };
inline Place PlaceOf(Point p, const Line& line) {
    Place best;
    double start = -kBeyond, nearest = 1e18;
    for (std::size_t i = 0; i <= line.size(); ++i) {
        const std::size_t from = std::clamp<std::size_t>(i, 1, line.size() - 1) - 1;
        const double whole = Between(line[from], line[from + 1]);
        const Point u{(line[from + 1].x - line[from].x) / whole, (line[from + 1].y - line[from].y) / whole};
        const bool before = i == 0, after = i == line.size();
        const Point a = before ? Point{line[0].x - kBeyond * u.x, line[0].y - kBeyond * u.y} : line[i - 1];
        const double length = before || after ? kBeyond : whole;
        const double along = std::clamp((p.x - a.x) * u.x + (p.y - a.y) * u.y, 0.0, length);
        const double dx = p.x - a.x - along * u.x, dy = p.y - a.y - along * u.y, square = dx * dx + dy * dy;
        if (square < nearest) nearest = square, best = {0, (p.y - a.y) * u.x - (p.x - a.x) * u.y < 0 ? -1.0 : 1.0, start + along, u};
        start += length;
    }
    best.distance = std::sqrt(nearest);
    return best;
}

inline double Length(const Line& line) {
    double length = 0;
    for (std::size_t i = 1; i < line.size(); ++i) length += Between(line[i - 1], line[i]);
    return length;
}

// The centre line from edge to edge of the cell: midway between the two car paths (`there` and `back`), then moved onto the line
// painted in the nearest picture, metre by metre: the paths lie up to 0.4 m off it, and pieces must join. Empty: no yellow line there.
inline Line Centre(const Line& there, Line back, const Picture& nearest) {
    std::reverse(back.begin(), back.end());
    Line middle = Even(there, 33);
    const Line other = Even(back, 33);
    for (std::size_t i = 0; i < middle.size(); ++i) middle[i] = {(middle[i].x + other[i].x) / 2, (middle[i].y + other[i].y) / 2};
    const double length = Length(middle);
    if (length < 4) return {};
    struct Mark { double x = 0, y = 0; int pixels = 0; };
    std::vector<Mark> marks(2 + static_cast<std::size_t>(std::ceil(length - 2.9)));   // where the line meets the edge, every metre, the edge
    const auto add = [&](Mark& mark, Point p) { mark.x += p.x, mark.y += p.y, ++mark.pixels; };
    for (int row = 0; row < nearest.n; ++row)
        for (int column = 0; column < nearest.n; ++column) {
            if (!Picture::Painted(nearest.At(row, column))) continue;
            const Point p{nearest.Metres(column), -nearest.Metres(row)};
            const Place place = PlaceOf(p, middle);
            if (place.distance >= 2) continue;
            const bool rim = row == 0 || column == 0 || row == nearest.n - 1 || column == nearest.n - 1;
            if (rim && place.along < 2) add(marks.front(), p);
            if (rim && place.along > length - 2) add(marks.back(), p);
            for (std::size_t i = 1; i + 1 < marks.size(); ++i)
                if (std::abs(place.along - (static_cast<double>(i) + 0.5)) < 1) add(marks[i], p);
        }
    Line line;
    for (const Mark& mark : marks) {
        if (mark.pixels == 0) return {};
        line.push_back({mark.x / mark.pixels, mark.y / mark.pixels});
    }
    line = Even(line, 65);
    line.insert(line.begin(), {2 * line[0].x - line[4].x, 2 * line[0].y - line[4].y});
    const Point last = line.back(), inner = line[line.size() - 5];
    line.push_back({2 * last.x - inner.x, 2 * last.y - inner.y});
    line = Even(line, 1000);
    std::erase_if(line, [](Point p) { return std::max(std::abs(p.x), std::abs(p.y)) > kCell / 2; });
    return line.size() < 2 ? Line{} : Even(line, 33);
}

// The piece's sides its line leaves by, as bits: 1 left, 2 top, 4 right, 8 bottom.
inline unsigned SideOf(Point end) {
    const double out[] = {-end.x, end.y, end.x, -end.y};
    return 1u << (std::max_element(std::begin(out), std::end(out)) - std::begin(out));
}

// `closes`: the sides at which the four lines close into the ordinary centre line. False: no yellow line in this picture.
inline bool Paint(const Picture& picture, const Line& line, unsigned closes, bool broken) {
    const int n = picture.n;
    const double px = kCell / n, length = Length(line);
    const std::vector<std::uint8_t> before = picture.rgba;
    std::vector<Place> places;
    std::vector<const std::uint8_t*> yellow;
    double old = 0;   // half the old line's width
    const auto index = [n](int row, int column) { return static_cast<std::size_t>(row) * static_cast<std::size_t>(n) + static_cast<std::size_t>(column); };
    for (int row = 0; row < n; ++row)
        for (int column = 0; column < n; ++column) {
            places.push_back(PlaceOf({picture.Metres(column), -picture.Metres(row)}, line));
            const std::uint8_t* p = &before[index(row, column) * 4];
            if (!Picture::Painted(p) || places.back().distance >= 2) continue;
            yellow.push_back(p);
            old = std::max(old, places.back().distance + px / 2);
        }
    if (yellow.empty()) return false;
    std::sort(yellow.begin(), yellow.end(), [](const std::uint8_t* a, const std::uint8_t* b) { return Picture::Yellow(a) > Picture::Yellow(b); });
    std::array<double, 3> colour{};   // of the strongest quarter
    const std::size_t strong = (yellow.size() + 3) / 4;
    for (std::size_t i = 0; i < strong; ++i)
        for (std::size_t c = 0; c < 3; ++c) colour[c] += static_cast<double>(yellow[i][c]) / static_cast<double>(strong);

    const bool first = closes & SideOf(line.front()), second = closes & SideOf(line.back());
    const double wide = std::max(kWidth, px);   // no thinner than a pixel
    const double period = length / std::max(1.0, std::nearbyint(length / kDash));   // whole dashes, one in the middle of each cell edge
    for (int row = 0; row < n; ++row)
        for (int column = 0; column < n; ++column) {
            const Place& at = places[index(row, column)];
            std::uint8_t* out = picture.At(row, column);
            if (!Picture::Asphalt(&before[index(row, column) * 4])) continue;
            const double d = at.distance;
            for (int turn = d < old ? 0 : 2; turn < 2; ++turn) {   // the old line out: the asphalt beside it, else that on its other side
                const double move = ((turn == 0 ? at.side : -at.side) * (old + px / 2 + (old - d) / 2) - at.side * d) / px;
                const int r = static_cast<int>(std::nearbyint(row - at.direction.x * move)), c = static_cast<int>(std::nearbyint(column - at.direction.y * move));
                if (r < 0 || c < 0 || r >= n || c >= n || places[index(r, c)].distance < old || !Picture::Asphalt(&before[index(r, c) * 4])) continue;
                std::copy_n(&before[index(r, c) * 4], 3, out);
                break;
            }
            const double open = std::min(first ? Unit(at.along / kTaper) : 1.0, second ? Unit((length - at.along) / kTaper) : 1.0);
            const auto cover = [&](double from) { return Unit((wide / 2 - std::abs(d - from)) / px + 0.5); };
            const double turn = at.along / period + 0.5, dash = Unit((period / 4 - std::abs(turn - std::floor(turn) - 0.5) * period) / px + 0.5);
            const double paint = std::max(cover(kOldLine + (kSolid - kOldLine) * open), broken && open >= 1 ? cover(kBroken) * dash : 0.0);
            for (std::size_t c = 0; c < 3; ++c) out[c] = static_cast<std::uint8_t>(std::nearbyint(out[c] * (1 - paint) + colour[c] * paint));
        }
    return true;
}

}  // namespace native::turninglane
