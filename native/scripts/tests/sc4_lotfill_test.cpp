// The pure rule of the built-in mod "lotfill" (sc4/LotFill.h), on maps drawn as text:
//   . open   t open with a tree   1 2 3 houses R$ R$$ R$$$   s c C shops C$ C$$ C$$$   f farm   d dirty industry   m manufacturing   h high tech
//   P a park (a lot of no kind)   # road   = railway   z zoned, not built   ~ water
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "sc4/LotFill.h"

using namespace sc4::lotfill;
static int failures = 0;
#define CHECK(c) do { if (!(c) && ++failures < 20) std::printf("FAIL line %d: %s\n", __LINE__, #c); } while (0)

using Rows = std::vector<std::string>;
static const std::string kLetters = "123scCfdmh", kOthers = "P#=z~";   // lots by kind; the rest in the order below
static Map Parse(const Rows& rows) {
    Map m;
    m.width = int(rows[0].size()), m.depth = int(rows.size());
    m.heights.assign(std::size_t(m.width + 1) * (m.depth + 1), 300.0f);
    static constexpr Ground kGrounds[] = {Ground::Lot, Ground::Network, Ground::Railway, Ground::Taken, Ground::Water};
    for (const std::string& row : rows)
        for (const char ch : row) {
            Cell c;
            const std::size_t kind = kLetters.find(ch), other = kOthers.find(ch);
            if (kind != std::string::npos) c.ground = Ground::Lot, c.kind = Kind(1 + kind);
            if (other != std::string::npos) c.ground = kGrounds[other];
            c.planted = ch == 't';
            m.cells.push_back(c);
        }
    return m;
}
static const FillCell* Find(const std::vector<Piece>& pieces, int x, int z, const Piece** of = nullptr) {
    for (const Piece& p : pieces)
        for (const FillCell& c : p.cells)
            if (c.x == x && c.z == z) return of ? (*of = &p, &c) : &c;
    return nullptr;
}
static std::vector<std::pair<int, int>> Cells(const std::vector<Piece>& pieces, bool edge) {
    std::vector<std::pair<int, int>> out;
    for (const Piece& p : pieces)
        if (p.edge == edge)
            for (const FillCell& c : p.cells) out.emplace_back(c.x, c.z);
    std::sort(out.begin(), out.end());
    return out;
}
static bool Tree(const Object& o) {
    const std::uint32_t high = o.id >> 16;
    return (high >= 0x2a10 && high <= 0x2a17) || (high >= 0x1660 && high <= 0x1690) || high == 0x1e12 || high == 0x1655;
}
static bool Yard(const Object& o) {
    const std::uint32_t high = o.id >> 16;
    return (high >= 0x1df5 && high <= 0x1dfa) || (high >= 0x2a42 && high <= 0x2a49) || high == 0x1c41 || high == 0x1d30;
}
// Rows of lots of all kinds with narrow and wide land between them, open country with lone lots, a railway at two sides and across.
static Map Town() {
    Rows rows(64, std::string(64, '.'));
    const std::string kinds = "123scCfdmhPz";
    for (int z = 0; z < 64; ++z)
        for (int x = 0; x < 64; ++x) {
            const bool block = x < 40 && z % 4 == 2, lone = x >= 40 && (x * 7 + z * 11) % 13 == 0;
            if (block || lone) rows[z][x] = kinds[std::size_t(x / 5 + z / 4) % kinds.size()];
            if (z == 0 || z == 33 || x == 0) rows[z][x] = '=';
        }
    return Parse(rows);
}

static void Gap() {
    const std::string open(15, '.');
    const std::vector<Piece> p = Fill(Parse({open, ".1..1....1zz...", open, open, open, open, "1...1....1....1", open, open, open, open,
                                             "#..#.P..P.#..1.", open}));
    // narrow rows with both ends closed and a kind at one end: not the country, not zoned land, not a row of four
    CHECK((Cells(p, false) == std::vector<std::pair<int, int>>{{1, 6}, {2, 1}, {2, 6}, {3, 1}, {3, 6}, {11, 11}, {12, 11}}));
    CHECK(!Find(p, 0, 0) && !Find(p, 13, 1) && !Find(p, 10, 1) && !Find(p, 12, 1));
    // a tree, a slope over 4 m and beach: the strip goes on, nothing is put there
    Map m = Parse({"11111111", "..t.....", "11111111", "........", "........", "~......."});
    m.heights[std::size_t(1) * 9 + 6] = 304.5f;   // cells 5 and 6
    m.heights[std::size_t(1) * 9 + 4] = 304.0f;   // cells 3 and 4: just allowed
    std::vector<Piece> q = Fill(m, false);
    CHECK(q.size() == 1 && q[0].cells.size() == 8);
    for (const FillCell& c : q[0].cells)
        CHECK(c.filled == (c.x != 2 && c.x != 5 && c.x != 6) && (c.lawn != 0) == c.filled && (c.filled || c.objects.empty()));
    for (float& h : m.heights) h -= 45.0f;   // 255 m, 4 cells from the water
    q = Fill(m, false);
    CHECK(q[0].cells[0].beach && q[0].cells[0].lawn == 0 && !q[0].cells[7].beach && q[0].cells[7].lawn != 0);
}

static void OneFenceKind() {
    Map m = Parse({"==========#=====",
                   "................",
                   "11ssff11cc33dd11",
                   "................",
                   "################"});
    m.heights[17 + 14] = 302.0f;   // the pieces of cells 13 and 14 would hang 2 m
    const std::vector<Piece> p = Fill(m, false);
    CHECK(p.size() == 2);
    std::uint32_t kind = 0;
    for (const FillCell& c : p[0].cells) {
        int fences = 0;
        for (const Object& o : c.objects)
            if (o.fence) {
                ++fences;
                CHECK((kind == 0 || o.id == kind) && o.turn == 0 && o.x == 80 && o.z == 5 && o.w == 160 && o.d == 10);
                kind = o.id;
            }
        // none beside the road at cell 10, none where the ground differs by more than 1 m (13, 14), none on a lone cell (15)
        CHECK(fences == (c.x == 10 || c.x >= 13 ? 0 : 1));
    }
    for (const FillCell& c : p[1].cells)
        for (const Object& o : c.objects) CHECK(!o.fence);
}

static void GroupsNeverTouch() {
    const std::vector<Piece> p = Fill(Town());
    std::vector<int> tree(64 * 64, 0);
    int strips = 0, edges = 0;
    for (const Piece& piece : p)
        for (const FillCell& c : piece.cells)
            if (std::any_of(c.objects.begin(), c.objects.end(), Tree)) tree[std::size_t(c.z * 64 + c.x)] = 1, ++(piece.edge ? edges : strips);
    CHECK(strips > 50 && edges > 50);
    for (int z = 0; z < 63; ++z)
        for (int x = 0; x < 64; ++x)
            if (tree[std::size_t(z * 64 + x)])
                for (const auto& [dx, dz] : {std::pair{1, 0}, {-1, 1}, {0, 1}, {1, 1}})
                    CHECK(x + dx < 0 || x + dx > 63 || !tree[std::size_t((z + dz) * 64 + x + dx)]);
}

static void NoOverlap() {
    const std::vector<Piece> p = Fill(Town());
    int corners = 0, objects = 0;
    for (const Piece& piece : p)
        for (const FillCell& c : piece.cells)
            for (std::size_t i = 0; i < c.objects.size(); ++i) {
                const Object& a = c.objects[i];
                ++objects;
                CHECK(a.x - a.w / 2 >= 0 && a.z - a.d / 2 >= 0 && a.x + a.w / 2 <= kCell && a.z + a.d / 2 <= kCell);
                for (std::size_t j = 0; j < i; ++j) {
                    const Object& b = c.objects[j];
                    const int x = (a.w + b.w) / 2 - std::abs(a.x - b.x), z = (a.d + b.d) / 2 - std::abs(a.z - b.z);
                    if (x <= 0 || z <= 0) continue;
                    CHECK(a.fence && b.fence && x == 10 && z == 10);
                    ++corners;
                }
            }
    CHECK(objects > 2000 && corners > 0);
}

static const Rows kLong = {"123scC123scC123s", "................", "s321Ccs321Ccs321"};
static void KeepsItsLook() {
    const Map m = Parse(kLong);
    const std::vector<Piece> before = Fill(m, false);
    CHECK(before.size() == 1);
    const int beside = before[0].leadSide == 0 ? before[0].leadX : 32 + before[0].leadX;   // the leading side's lot
    Map changed = m;
    for (std::size_t i = 0; i < changed.cells.size(); ++i)
        if (changed.cells[i].ground == Ground::Lot && int(i) != beside) changed.cells[i].kind = before[0].kind == Kind::Farm ? Kind::Dirty : Kind::Farm;
    CHECK(before == Fill(changed, false));
}

static void EdgeToStripAndBack() {
    const Rows country = {"..........", "..1.......", "..1.......", "..c.......", ".........."};
    Rows road = country;
    for (std::string& row : road) row[5] = '#';
    const std::vector<Piece> a = Fill(Parse(country)), b = Fill(Parse(road)), c = Fill(Parse(country));
    CHECK(Cells(a, false).empty() && Find(a, 3, 2) && !Find(a, 4, 2));
    const Piece* of = nullptr;
    CHECK(Find(b, 3, 2, &of) && !of->edge && Find(b, 4, 2));
    CHECK(a == c);
}

static void LawnsEquallyOften() {
    for (const char lot : {'1', 'd'}) {
        Rows rows;
        for (int z = 0; z < 201; ++z) {
            std::string row(400, z % 2 ? '.' : lot);
            if (z % 2)
                for (int x = 0, length = 1 + z % 18; x + length < 400; x += length + 1, length = 1 + length % 18) row[std::size_t(x + length)] = 'z';
            rows.push_back(row);
        }
        std::vector<std::uint32_t> lawns;
        std::vector<int> all, longer;
        for (const Piece& p : Fill(Parse(rows), false)) {
            const std::size_t i = std::size_t(std::find(lawns.begin(), lawns.end(), p.lawn) - lawns.begin());
            if (i == lawns.size()) lawns.push_back(p.lawn), all.push_back(0), longer.push_back(0);
            ++all[i];
            longer[i] += p.cells.size() >= 10;
        }
        const int ways = lot == 'd' ? 2 : 3;
        CHECK(int(lawns.size()) == ways);
        for (const std::vector<int>* counts : {&all, &longer}) {
            int sum = 0;
            for (const int n : *counts) sum += n;
            CHECK(sum > 1000);
            for (const int n : *counts) CHECK(std::abs(n * ways - sum) < sum / 10);
        }
    }
}

static void CutStripKeepsItsLook() {   // one cut on each side of the leading side, near enough to matter
    const Map m = Parse(kLong);
    const std::vector<Piece> strips = Fill(m, false);
    const Piece& before = strips[0];
    CHECK(strips.size() == 1 && before.leadX >= 4 && before.leadX <= 11);
    for (const int cut : {before.leadX - 3, before.leadX + 3}) {
        Map changed = m;
        changed.cells[std::size_t(16 + cut)].ground = Ground::Taken;
        const std::vector<Piece> after = Fill(changed, false);
        const Piece* part = nullptr;
        CHECK(after.size() == 2 && Find(after, before.leadX, 1, &part));
        if (!part) continue;
        CHECK(part->kind == before.kind && part->lawn == before.lawn && part->leadX == before.leadX && part->leadSide == before.leadSide);
        for (const FillCell& c : part->cells)
            if (std::abs(c.x - cut) > 1) CHECK(c == before.cells[std::size_t(c.x)]);   // beside the cut a group may move
    }
}

static void UnrelatedStripStays() {
    Rows rows = kLong;
    rows.insert(rows.end(), 6, std::string(16, 'z'));
    rows.insert(rows.end(), kLong.begin(), kLong.end());
    const std::vector<Piece> before = Fill(Parse(rows), false);
    rows[0] = rows[2] = "ffffffffdddddddd", rows[1] = "....zzzz........";
    const std::vector<Piece> after = Fill(Parse(rows), false);
    CHECK(before.size() == 2 && after.size() == 3 && before.back() == after.back());
}

static void Edge() {
    const Map m = Town();
    int cells = 0, beside = 0;
    for (const Piece& p : Fill(m)) {
        if (!p.edge) continue;
        for (const FillCell& c : p.cells) {
            ++cells;
            CHECK(c.x / 8 == p.cells[0].x / 8 && c.z / 8 == p.cells[0].z / 8);
            bool lot = false, rail = false;
            for (const auto& [dx, dz] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                const int x = c.x + dx, z = c.z + dz;
                if (x < 0 || z < 0 || x >= 64 || z >= 64) continue;
                const Cell& n = m.cells[std::size_t(z * 64 + x)];
                lot |= n.ground == Ground::Lot && n.kind != Kind::None;
                rail |= n.ground == Ground::Railway;
            }
            beside += rail;
            CHECK(lot);                                                         // one cell deep
            CHECK(c.lawn != 0x25420000 && (p.kind != Kind::Farm || !c.lawn));   // no worn ground, no lawn beside farms
            for (const Object& o : c.objects) CHECK(!o.fence && !Yard(o));
        }
    }
    CHECK(cells > 200 && beside > 0);
}

static void StripsSameWithoutEdge() {
    std::vector<Piece> with = Fill(Town()), without = Fill(Town(), false);
    with.erase(std::remove_if(with.begin(), with.end(), [](const Piece& p) { return p.edge; }), with.end());
    CHECK(!without.empty() && with == without);
}

// Lots, roads, railways, zones, water, trees and heights come and go, one or some at once: what follows them is the whole new fill each time.
static Map Scattered(unsigned seed) {   // 24 x 24 cells, a third of them lots
    std::mt19937 random(seed);
    Rows rows(24, std::string(24, '.'));
    for (std::string& row : rows)
        for (char& ch : row)
            if (random() % 3 == 0) ch = "123scCfdmhP="[random() % 12];
    return Parse(rows);
}

static void FollowedIsWhole(Map map, unsigned seed, int most) {   // `most` changes, some at once
    using Plan = std::map<std::pair<int, int>, FillCell>;
    const auto put = [](Plan& plan, Piece& piece) {
        for (FillCell& c : piece.cells) piece.kind == Kind::None ? void(plan.erase({c.z, c.x})) : void(plan[{c.z, c.x}] = c);
    };
    std::mt19937 random(seed);
    const auto draw = [&](int n) { return int(random() % unsigned(n)); };
    const int width = map.width;
    Filling filling(std::move(map));
    Plan followed;
    int redone = 0, changes = 0;
    for (int round = 0; changes < most; ++round) {
        for (Piece piece; filling.Next(piece); put(followed, piece)) redone += round ? int(piece.cells.size()) : 0;
        Plan whole;
        for (Piece& piece : Fill(filling.map)) put(whole, piece);
        CHECK(followed == whole);
        for (int some = draw(3) ? 1 : 1 + draw(8); some > 0; --some, ++changes) {
            const int x = draw(width), z = draw(width), length = draw(4) ? 1 : 1 + draw(12);   // a cell, or a road
            if (draw(5) == 0) {
                filling.map.heights[std::size_t(z) * (width + 1) + x] += float(draw(9) - 4);
                filling.Changed(x - 1, z - 1, x, z);
                continue;
            }
            const std::string kinds = "123scCfdmhP#=z~t......";
            const Cell cell = Parse({std::string(1, kinds[std::size_t(draw(int(kinds.size())))])}).cells[0];
            for (int i = x; i < std::min(x + length, width); ++i) filling.map.cells[std::size_t(z) * width + i] = cell;
            filling.Changed(x, z, std::min(x + length, width) - 1, z);
        }
    }
    CHECK(redone > 0 && redone / changes < 400);   // not the whole town each time
}

int main() {
    Gap();
    OneFenceKind();
    GroupsNeverTouch();
    NoOverlap();
    KeepsItsLook();
    EdgeToStripAndBack();
    LawnsEquallyOften();
    CutStripKeepsItsLook();
    UnrelatedStripStays();
    Edge();
    StripsSameWithoutEdge();
    FollowedIsWhole(Town(), 7, 200);
    FollowedIsWhole(Scattered(1645), 1645, 200);   // one that needs all of the rule's reach
    std::printf("sc4_lotfill: %d failures\n", failures);
    return failures ? 1 : 0;
}
