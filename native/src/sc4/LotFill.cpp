#include "sc4/LotFill.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <tuple>
#include <utility>

namespace sc4::lotfill {
namespace {

// ---- the sets: stock props and flora, footprints in metres (the size a plant's name gives, else its size property) --------
struct Thing { std::uint32_t id; int w, d; bool flora = false; };
constexpr Thing kTrees[2][2] = {{{0x2a170000, 6, 6}, {0x2a150000, 6, 6}}, {{0x2a160000, 6, 6}, {0x2a140000, 6, 6}}};       // leafy, pine
constexpr Thing kMoreTrees[2][2] = {{{0x2a100000, 6, 6}, {0x2a110000, 6, 6}}, {{0x2a120000, 6, 6}, {0x2a130000, 6, 6}}};
constexpr Thing kSmallTrees[2][2] = {{{0x16600000, 4, 4, true}, {0x16700000, 4, 4, true}}, {{0x16800000, 5, 5, true}, {0x16900000, 5, 5, true}}};
constexpr Thing kTopiary{0x1e120000, 2, 2}, kFruit[2] = {{0x16630000, 5, 5}, {0x16550000, 5, 5}};
constexpr Thing kBushes[] = {{0x1ed70000, 4, 4}, {0x1ed90000, 4, 4}, {0x1eda0000, 4, 4}, {0x1ede0000, 3, 3}};
constexpr Thing kRough[] = {{0x1ecc0000, 3, 3}, {0x1ece0000, 3, 3}, {0x1ecf0000, 3, 3}};
constexpr Thing kFlowers[] = {{0x1ee00000, 2, 2}, {0x1ee20000, 2, 2}, {0x28f00000, 2, 2}, {0x28f10000, 2, 2}, {0x29300000, 2, 2}, {0x29320000, 2, 2}};
constexpr Thing kFarmYard[] = {{0x2a490000, 6, 6}, {0x1c410000, 6, 9}};                                                 // haystack, bales
constexpr Thing kDirtyYard[] = {{0x1d300000, 1, 1}, {0x2a420000, 4, 4}, {0x2a430000, 4, 4}, {0x2a440000, 4, 4}};        // drums, crates, pallets
constexpr Thing kMakingYard[] = {{0x1df50000, 4, 8}, {0x1df60000, 4, 8}, {0x1df70000, 4, 8}, {0x1df80000, 4, 8},        // boxes, crates, pallets
                                 {0x1df90000, 4, 8}, {0x1dfa0000, 4, 8}, {0x2a430000, 4, 4}, {0x2a440000, 4, 4}};

constexpr std::uint32_t kWornYard = 0x25420000, kEdgeForWorn = 0x252b1000;

enum : unsigned { kRoughGrowth = 1, kFlower = 2, kLargerTrees = 4, kTopiaries = 8, kFruitTrees = 16, kFewTrees = 32 };   // bushes: every set
struct Set {
    std::uint32_t lawns[3], fences[3];   // 0 ends a shorter list
    unsigned plants;
    const Thing* yard = nullptr;
    int yards = 0;
};
#define POOR {0x25271000, 0x252b1000, 0x251c1000}
#define MIDDLE {0x252b2000, 0x251c2000, 0x25272000}
#define RICH {0x252b3000, 0x25273000, 0x251c3000}
constexpr Set kSets[kKinds] = {
    {},
    {POOR, {0x29840000, 0x1d8f0000, 0x29870000}, 0},                                     // R$
    {MIDDLE, {0x1f0b0000, 0x1d8f0000, 0x29870000}, kFlower},                             // R$$
    {RICH, {0x1f0b0000, 0x1de50000, 0x1de60000}, kFlower | kTopiaries},                  // R$$$
    {POOR, {0x29860000, 0x29840000, 0x29870000}, kRoughGrowth},                          // C$
    {MIDDLE, {0x1f0b0000, 0x1d8f0000}, kFlower | kLargerTrees},                          // C$$
    {RICH, {0x1f0b0000, 0x1d8f0000, 0x1de50000}, kFlower | kLargerTrees | kTopiaries},   // C$$$
    {{0x25d60000, 0x261a0000}, {0x29840000, 0x29860000}, kRoughGrowth | kFruitTrees, kFarmYard, 2},
    {{kWornYard, kEdgeForWorn}, {0x29860000, 0x29870000}, kRoughGrowth | kFewTrees, kDirtyYard, 4},
    {{0x252b1000, 0x25271000}, {0x29860000, 0x29870000}, 0, kMakingYard, 8},
    {{0x252b2000, 0x25272000, 0x252b3000}, {0x1d8f0000, 0x1f0b0000}, kFlower | kLargerTrees | kTopiaries},
};
#undef POOR
#undef MIDDLE
#undef RICH

// ---- numbers fixed by the place (never a generator of the game's) ---------------------------------------------------------
enum Choice : std::uint32_t { kLead, kLawn, kFence, kMix, kDensity, kYard, kGroup, kUse, kEdgeLawn, kContents };
std::uint32_t Number(int x, int z, std::uint32_t index, Choice choice) {
    std::uint64_t v = (std::uint64_t(std::uint32_t(x)) << 44) ^ (std::uint64_t(std::uint32_t(z)) << 24) ^ (std::uint64_t(index) << 8) ^ choice;
    v += 0x9e3779b97f4a7c15u;   // splitmix64
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9u;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebu;
    return std::uint32_t((v ^ (v >> 31)) >> 32);
}
int Scale(std::uint32_t number, int n) { return int((std::uint64_t(number) * std::uint32_t(n)) >> 32); }   // 0..n-1
struct Draws {   // a cell's own numbers, one after the other
    int x, z;
    std::uint32_t next = 0;
    int operator()(int n) { return Scale(Number(x, z, next++, kContents), n); }
};

// ---- the map --------------------------------------------------------------------------------------------------------------
constexpr int kDx[4] = {0, 1, 0, -1}, kDz[4] = {-1, 0, 1, 0};
constexpr int kNarrow = 3;   // the longest row of open cells that is a narrow gap
constexpr int kSquare = 8;   // the edge is shared out into squares of so many cells
enum : std::uint8_t { kOther, kStrip, kEdge };
bool Inside(const Map& m, int x, int z) { return x >= 0 && z >= 0 && x < m.width && z < m.depth; }
const Cell& At(const Map& m, int x, int z) { return m.cells[std::size_t(z) * m.width + x]; }
float Height(const Map& m, int x, int z) { return m.heights[std::size_t(z) * (m.width + 1) + x]; }
Kind SideKind(const Map& m, int x, int z, int side) {
    const int nx = x + kDx[side], nz = z + kDz[side];
    return Inside(m, nx, nz) && At(m, nx, nz).ground == Ground::Lot ? At(m, nx, nz).kind : Kind::None;
}

std::uint8_t ClassOf(const Map& m, int x, int z, bool edge) {
    if (At(m, x, z).ground != Ground::Open) return kOther;
    const auto closes = [](const Cell& c) { return c.ground == Ground::Lot || c.ground == Ground::Network || c.ground == Ground::Railway; };
    for (const bool alongZ : {false, true}) {   // the row of open cells through it
        int length = 1, closed = 0;
        bool lot = false;
        for (const int way : {-1, 1})
            for (int i = 1; i <= kNarrow; ++i, ++length) {
                const int nx = alongZ ? x : x + way * i, nz = alongZ ? z + way * i : z;
                if (!Inside(m, nx, nz)) break;   // the map's border closes nothing
                const Cell& end = At(m, nx, nz);
                if (end.ground == Ground::Open) continue;
                closed += closes(end);
                lot = lot || (end.ground == Ground::Lot && end.kind != Kind::None);
                break;
            }
        if (length <= kNarrow && closed == 2 && lot) return kStrip;
    }
    for (int side = 0; edge && side < 4; ++side)
        if (SideKind(m, x, z, side) != Kind::None) return kEdge;
    return kOther;
}

bool Filled(const Map& m, int x, int z) {
    const auto [low, high] = std::minmax({Height(m, x, z), Height(m, x + 1, z), Height(m, x, z + 1), Height(m, x + 1, z + 1)});
    return !At(m, x, z).planted && high - low <= 4.0f;
}
bool Beach(const Map& m, int x, int z) {   // the game's own beach: 4 cells from water, under 7 m above the sea (cSTETerrain.h)
    const float low = std::min({Height(m, x, z), Height(m, x + 1, z), Height(m, x, z + 1), Height(m, x + 1, z + 1)});
    if (low >= m.seaLevel + 7.0f) return false;
    for (int nz = std::max(0, z - 4); nz <= std::min(m.depth - 1, z + 4); ++nz)
        for (int nx = std::max(0, x - 4); nx <= std::min(m.width - 1, x + 4); ++nx)
            if (At(m, nx, nz).ground == Ground::Water) return true;
    return false;
}
// The sides of a strip cell that get a fence: towards a railway or highway, level along the piece, and two cells in a row.
unsigned Fences(const Map& m, const std::vector<std::uint8_t>& cls, int x, int z) {
    unsigned out = 0;
    for (int side = 0; side < 4; ++side) {
        const auto takes = [&](int cx, int cz) {
            if (!Inside(m, cx, cz) || cls[std::size_t(cz) * m.width + cx] != kStrip || !Filled(m, cx, cz)) return false;
            const int nx = cx + kDx[side], nz = cz + kDz[side];
            const float a = Height(m, cx + (side == 1), cz + (side == 2)), b = Height(m, cx + (side != 3), cz + (side != 0));
            return Inside(m, nx, nz) && At(m, nx, nz).ground == Ground::Railway && std::fabs(a - b) <= 1.0f;
        };
        const int ax = side % 2 ? 0 : 1, az = side % 2;   // along the side
        if (takes(x, z) && (takes(x - ax, z - az) || takes(x + ax, z + az))) out |= 1u << side;
    }
    return out;
}
// A filled cell whose number is the highest among the filled cells of its class around it (8 neighbours).
bool Peak(const Map& m, const std::vector<std::uint8_t>& cls, int x, int z) {
    const std::uint8_t mine = cls[std::size_t(z) * m.width + x];
    const auto key = [](int cx, int cz) { return std::make_tuple(Number(cx, cz, 0, kGroup), cx, cz); };
    for (int nz = z - 1; nz <= z + 1; ++nz)
        for (int nx = x - 1; nx <= x + 1; ++nx)
            if (Inside(m, nx, nz) && cls[std::size_t(nz) * m.width + nx] == mine && Filled(m, nx, nz) && key(nx, nz) > key(x, z)) return false;
    return true;
}
// An edge cell also stands back from a strip's group, so that no two groups ever stand side by side.
bool GroupPlace(const Map& m, const std::vector<std::uint8_t>& cls, int x, int z) {
    if (!Peak(m, cls, x, z)) return false;
    if (cls[std::size_t(z) * m.width + x] != kEdge) return true;
    for (int nz = z - 1; nz <= z + 1; ++nz)
        for (int nx = x - 1; nx <= x + 1; ++nx)
            if (Inside(m, nx, nz) && cls[std::size_t(nz) * m.width + nx] == kStrip && Filled(m, nx, nz) && Peak(m, cls, nx, nz)) return false;
    return true;
}

// ---- placing: inside its cell, overlapping nothing ------------------------------------------------------------------------
struct Box { int x0, z0, x1, z1; };   // decimetres
constexpr Box kWholeCell{0, 0, kCell, kCell};
Box Half(int side) {   // the 8 m beside a side
    Box b = kWholeCell;
    (side == 0 ? b.z1 : side == 1 ? b.x0 : side == 2 ? b.z0 : b.x1) = kCell / 2;
    return b;
}
Box Around(const Object& o, int reach) { return {o.x - o.w / 2 - reach, o.z - o.d / 2 - reach, o.x + o.w / 2 + reach, o.z + o.d / 2 + reach}; }
// Puts the thing wholly inside `bounds` with its centre within `window`; false when 32 tries find no free place. A call never
// draws numbers in two of its arguments: their order is the compiler's.
bool Put(FillCell& cell, Draws& draw, const Thing& thing, const Box& bounds, const Box& window = kWholeCell) {
    for (int attempt = 0; attempt < 32; ++attempt) {
        const int turn = draw(4), w = 10 * (turn % 2 ? thing.d : thing.w), d = 10 * (turn % 2 ? thing.w : thing.d);
        const int x0 = std::max(bounds.x0 + w / 2, window.x0), x1 = std::min(bounds.x1 - w / 2, window.x1);
        const int z0 = std::max(bounds.z0 + d / 2, window.z0), z1 = std::min(bounds.z1 - d / 2, window.z1);
        if (x0 > x1 || z0 > z1) continue;
        const Object o{thing.id, std::int16_t(x0 + draw(x1 - x0 + 1)), std::int16_t(z0 + draw(z1 - z0 + 1)),
                       std::int16_t(w), std::int16_t(d), std::uint8_t(turn), thing.flora, false};
        const bool free = std::none_of(cell.objects.begin(), cell.objects.end(), [&](const Object& p) {
            return std::abs(o.x - p.x) * 2 < o.w + p.w && std::abs(o.z - p.z) * 2 < o.d + p.d;
        });
        if (free) return cell.objects.push_back(o), true;
    }
    return false;
}

struct Look {
    const Set* set;
    std::uint32_t lawn, fence;
    int mix, density;    // 0 mostly leafy, 1 mostly pine, 2 mixed; 0 thin, 1 normal, 2 full
    const Thing* yard;   // the one yard object of the piece
};
Look LookOf(Kind kind, int x, int z, int side) {
    const Set& set = kSets[int(kind)];
    const auto pick = [&](Choice choice, int n) { return Scale(Number(x, z, std::uint32_t(side), choice), n); };
    Look look{&set, set.lawns[pick(kLawn, set.lawns[2] ? 3 : 2)], set.fences[pick(kFence, set.fences[2] ? 3 : 2)], 0, pick(kDensity, 3), nullptr};
    const int mix = pick(kMix, 10);
    look.mix = mix < 4 ? 0 : mix < 7 ? 1 : 2;
    // dirty industry: only its worn strips have yard objects
    if (set.yard && (kind != Kind::Dirty || look.lawn == kWornYard)) look.yard = &set.yard[pick(kYard, set.yards)];
    return look;
}

int Leaf(const Look& look, Draws& draw) { return draw(10) < (look.mix == 0 ? 8 : look.mix == 1 ? 2 : 5) ? 0 : 1; }   // 0 leafy, 1 pine
Thing Tree(const Look& look, Draws& draw, bool smaller) {
    const int leaf = Leaf(look, draw);
    const unsigned plants = look.set->plants;
    if (!smaller) {
        const int n = draw(plants & kLargerTrees ? 4 : 2);
        return n < 2 ? kTrees[leaf][n] : kMoreTrees[leaf][n - 2];
    }
    const int n = draw(2 + (plants & kTopiaries ? 1 : 0) + (plants & kFruitTrees ? 2 : 0));
    if (n < 2) return kSmallTrees[leaf][n];
    return plants & kTopiaries ? kTopiary : kFruit[n - 2];
}
Thing LowPlant(const Look& look, Draws& draw) {
    const unsigned plants = look.set->plants;
    const int bushes = 4, rough = plants & kRoughGrowth ? 3 : 0, flowers = plants & kFlower ? 6 : 0;   // every set has bushes
    int n = draw(bushes + rough + flowers);
    if (n < bushes) return kBushes[n];
    n -= bushes;
    return n < rough ? kRough[n] : kFlowers[n - rough];
}
bool HasTree(const Look& look, Draws& draw) { return !(look.set->plants & kFewTrees) || draw(3) == 0; }

// One large tree (or 2 to 3 smaller) and 2 to 4 low plants, the yard object in place of one, all within 5 m.
void StripGroup(FillCell& cell, const Look& look, Draws& draw) {
    const std::size_t first = cell.objects.size();   // after the fences
    std::size_t trees = 0;
    // beside one of the group's trees; with none, beside its first object
    const auto put = [&](const Thing& thing) {
        const std::size_t have = std::min(cell.objects.size() - first, std::max<std::size_t>(trees, 1));
        const Box window = have ? Around(cell.objects[first + std::size_t(draw(int(have)))], 50) : kWholeCell;
        return Put(cell, draw, thing, kWholeCell, window);
    };
    if (HasTree(look, draw)) {
        const bool smaller = draw(3) == 0;
        for (int i = smaller ? 2 + draw(2) : 1; i > 0; --i) {
            const Thing tree = Tree(look, draw, smaller);
            put(tree);
        }
        trees = cell.objects.size() - first;
    }
    int low = 2 + draw(3);
    if (look.yard && draw(3) == 0) low -= 1, put(*look.yard);
    while (low-- > 0) {
        const Thing plant = LowPlant(look, draw);
        put(plant);
    }
}

void StripCell(const Map& m, const std::vector<std::uint8_t>& cls, const Look& look, FillCell& cell) {
    if (!cell.beach) cell.lawn = look.lawn;
    const unsigned fences = Fences(m, cls, cell.x, cell.z);
    for (int side = 0; side < 4; ++side) {
        if (!(fences & (1u << side))) continue;
        const std::int16_t across = std::int16_t(side == 1 || side == 2 ? kCell - 5 : 5), mid = kCell / 2;
        const bool alongX = side % 2 == 0;
        cell.objects.push_back({look.fence, alongX ? mid : across, alongX ? across : mid, std::int16_t(alongX ? kCell : 10),
                                std::int16_t(alongX ? 10 : kCell), std::uint8_t(side), false, true});
    }
    Draws draw{cell.x, cell.z};
    static constexpr int kUsed[3] = {60, 80, 100}, kLow[3] = {15, 25, 40};
    if (GroupPlace(m, cls, cell.x, cell.z) && Scale(Number(cell.x, cell.z, 0, kUse), 100) < kUsed[look.density]) return StripGroup(cell, look, draw);
    if (draw(100) < kLow[look.density])
        for (int i = 0; i < 2; ++i) Put(cell, draw, LowPlant(look, draw), kWholeCell);
}

void EdgeCell(const Map& m, const std::vector<std::uint8_t>& cls, const Look& look, std::uint32_t lawn, FillCell& cell) {
    const int strength = Scale(Number(cell.x, cell.z, 0, kEdgeLawn), 3);   // a third at 70 %, a third at 35 %, a third bare
    if (lawn && !cell.beach && strength < 2) cell.lawn = lawn, cell.alpha = strength ? 89 : 179;
    int beside = -1;   // the lot side with the lowest number
    for (int side = 0; side < 4; ++side)
        if (SideKind(m, cell.x, cell.z, side) != Kind::None &&
            (beside < 0 || Number(cell.x, cell.z, std::uint32_t(side), kLead) < Number(cell.x, cell.z, std::uint32_t(beside), kLead)))
            beside = side;
    Draws draw{cell.x, cell.z};
    static constexpr int kUsed[3] = {40, 60, 80};
    if (GroupPlace(m, cls, cell.x, cell.z) && Scale(Number(cell.x, cell.z, 0, kUse), 100) < kUsed[look.density]) {
        const bool tree = HasTree(look, draw) && Put(cell, draw, Tree(look, draw, draw(3) == 0), Half(beside));
        const Box window = tree ? Around(cell.objects.back(), 50) : Half(beside);
        for (int i = 1 + draw(2); i > 0; --i) Put(cell, draw, LowPlant(look, draw), kWholeCell, window);
    }
    if (draw(2) == 0)   // the low plants of every edge cell, a group's too
        for (int i = 2 + draw(2); i > 0; --i) Put(cell, draw, LowPlant(look, draw), Half(beside));
    if (draw(7) == 0) Put(cell, draw, LowPlant(look, draw), Half((beside + 2) % 4));
}

Piece MakePiece(const Map& m, const std::vector<std::uint8_t>& cls, const std::vector<int>& cells, bool edge) {
    Piece piece;
    piece.edge = edge;
    std::tuple<std::uint32_t, int, int, int> lead{};
    for (const int i : cells) {
        const int x = i % m.width, z = i / m.width;
        for (int side = 0; side < 4; ++side) {
            const Kind kind = SideKind(m, x, z, side);
            if (kind == Kind::None) continue;
            const std::tuple<std::uint32_t, int, int, int> mine{Number(x, z, std::uint32_t(side), kLead), x, z, side};
            if (piece.kind == Kind::None || mine < lead) lead = mine, piece.kind = kind;
        }
    }
    std::tie(std::ignore, piece.leadX, piece.leadZ, piece.leadSide) = lead;
    Look look = LookOf(piece.kind, piece.leadX, piece.leadZ, piece.leadSide);
    piece.lawn = look.lawn;
    if (edge) {   // the edge: no worn ground, and no lawn beside farms (EdgeCell places no fence and no yard object)
        piece.lawn = piece.kind == Kind::Farm ? 0 : look.lawn == kWornYard ? kEdgeForWorn : look.lawn;
    }
    for (const int i : cells) {
        FillCell cell;
        cell.x = i % m.width, cell.z = i / m.width;
        cell.filled = Filled(m, cell.x, cell.z);
        cell.beach = Beach(m, cell.x, cell.z);
        for (int k = 0; k < 4; ++k) cell.corners[k] = Height(m, cell.x + k % 2, cell.z + k / 2);
        if (cell.filled) edge ? EdgeCell(m, cls, look, piece.lawn, cell) : StripCell(m, cls, look, cell);
        piece.cells.push_back(std::move(cell));
    }
    return piece;
}

}  // namespace

Kind KindOfBuilding(std::uint32_t purpose, std::uint32_t wealth) {
    const int level = std::clamp(int(wealth), 1, 3) - 1;
    switch (purpose) {
        case 1: return Kind(int(Kind::House1) + level);
        case 2:
        case 3: return Kind(int(Kind::Shop1) + level);   // services and offices
        case 5: return Kind::Farm;
        case 6: return Kind::Dirty;
        case 7: return Kind::Manufacturing;
        case 8: return Kind::HighTech;
        default: return Kind::None;
    }
}

Filling::Filling(Map start, bool edge)
    : map(std::move(start)), edge_(edge), wide_((map.width + kSquare - 1) / kSquare), classes_(map.cells.size(), kOther), seen_(map.cells.size(), 0),
      listed_(std::size_t(wide_) * ((map.depth + kSquare - 1) / kSquare), 0) {
    Changed(0, 0, map.width - 1, map.depth - 1);
}

// A cell's class depends on the cells up to 3 away, what stands on it on the classes up to 2 away (an edge cell's group stands back from a
// strip's), a beach on water 4 away. So every piece that can differ has a cell, or its square, in these squares.
void Filling::Changed(int x0, int z0, int x1, int z1) {
    constexpr int kReach = 5;
    for (int z = std::max(z0 - kReach, 0) / kSquare; z <= std::min(z1 + kReach, map.depth - 1) / kSquare; ++z)
        for (int x = std::max(x0 - kReach, 0) / kSquare; x <= std::min(x1 + kReach, map.width - 1) / kSquare; ++x)
            if (const int square = z * wide_ + x; !std::exchange(listed_[square], 1)) squares_.push_back(square);
}

bool Filling::Next(Piece& out) {
    out = {};
    if (squares_.empty()) return false;
    if (filled_ == squares_.size()) {
        for (const int square : squares_) listed_[square] = 0;
        squares_.clear();
        classified_ = filled_ = 0;
        std::fill(seen_.begin(), seen_.end(), 0);
        return false;
    }
    const bool classify = classified_ < squares_.size();   // all of them first
    const int square = squares_[classify ? classified_++ : filled_], x0 = square % wide_ * kSquare, z0 = square / wide_ * kSquare;
    std::vector<int> edges;
    for (int z = z0; z < std::min(z0 + kSquare, map.depth); ++z)
        for (int x = x0; x < std::min(x0 + kSquare, map.width); ++x) {
            const int i = z * map.width + x;
            if (classify) {
                const std::uint8_t before = std::exchange(classes_[i], ClassOf(map, x, z, edge_));
                if (before == kOther || classes_[i] != kOther) continue;
                FillCell& gone = out.cells.emplace_back();
                gone.x = x, gone.z = z;
                continue;
            }
            if (classes_[i] == kEdge) edges.push_back(i);
            if (classes_[i] != kStrip || seen_[i]) continue;
            std::vector<int> cells{i};
            seen_[i] = 1;
            for (std::size_t k = 0; k < cells.size(); ++k)
                for (int side = 0; side < 4; ++side) {
                    const int nx = cells[k] % map.width + kDx[side], nz = cells[k] / map.width + kDz[side], at = nz * map.width + nx;
                    if (Inside(map, nx, nz) && classes_[at] == kStrip && !seen_[at]) seen_[at] = 1, cells.push_back(at);
                }
            std::sort(cells.begin(), cells.end());
            out = MakePiece(map, classes_, cells, false);
            return true;
        }
    if (classify) return true;
    ++filled_;
    if (!edges.empty()) out = MakePiece(map, classes_, edges, true);
    return true;
}

std::vector<Piece> Fill(const Map& map, bool edge) {
    std::vector<Piece> out;
    Filling filling(map, edge);
    for (Piece piece; filling.Next(piece);)
        if (!piece.cells.empty()) out.push_back(std::move(piece));
    return out;
}

}  // namespace sc4::lotfill
