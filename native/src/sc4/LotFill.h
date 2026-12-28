// Built-in mod "lotfill" (OCB-L1): which open cells beside developed lots are filled with decoration, and with what. Pure: a map
// of cells goes in, pieces come out. It knows no game objects and uses no game random numbers, no clock and no address or
// hash-table order, so the same map gives the same pieces on every machine and compiler.
//
// A STRIP is a connected run of narrow open land between lots, or between a lot and a surface network. The EDGE is every other
// open cell that shares a side with a developed lot, shared out into pieces by fixed squares of the map. One side of a piece,
// the one with the lowest number of its place, leads: the kind of the lot beside it picks the set the piece is filled from.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace sc4::lotfill {

// The ten kinds of lot: the purpose and wealth of the building on it. None: parks, schools, ports and other placed buildings.
enum class Kind : std::uint8_t { None, House1, House2, House3, Shop1, Shop2, Shop3, Farm, Dirty, Manufacturing, HighTech };
inline constexpr int kKinds = 11;
// The building exemplar's purpose (0x27812833) and wealth (0x27812832).
Kind KindOfBuilding(std::uint32_t purpose, std::uint32_t wealth);

enum class Ground : std::uint8_t {
    Open,      // no zone, lot, building, network or water
    Lot,       // a developed lot
    Network,   // a surface network
    Railway,   // a railway or highway: a surface network that gets fences
    Water,
    Taken,     // anything else: zoned land without a building, a building without a lot
};
struct Cell {
    Ground ground = Ground::Open;
    Kind kind = Kind::None;   // of a developed lot
    bool planted = false;     // a tree or prop of the game or the player stands on it
    bool operator==(const Cell&) const = default;
};
struct Map {
    int width = 0, depth = 0;     // cells in x and z
    std::vector<Cell> cells;      // z * width + x
    std::vector<float> heights;   // the cell corners in metres, depth + 1 rows of width + 1
    float seaLevel = 250.0f;
};

inline constexpr int kCell = 160;   // a cell's side in decimetres
struct Object {
    std::uint32_t id;    // the exemplar: a prop, or (flora) a flora type
    std::int16_t x, z;   // the centre, decimetres from the cell's low x, low z corner
    std::int16_t w, d;   // the footprint in decimetres, already turned
    std::uint8_t turn;   // 0..3
    bool flora, fence;
    bool operator==(const Object&) const = default;
};
struct FillCell {
    int x = 0, z = 0;
    bool filled = false;       // flat enough and nothing of the game's or the player's on it
    bool beach = false;        // no lawn here
    std::uint32_t lawn = 0;    // lot base texture; 0 = none
    std::uint8_t alpha = 255;  // the lawn's strength
    std::array<float, 4> corners{};   // the ground its objects stand on
    std::vector<Object> objects;
    bool operator==(const FillCell&) const = default;
};
struct Piece {
    bool edge = false;
    Kind kind = Kind::None;                   // of the leading side's lot
    int leadX = 0, leadZ = 0, leadSide = 0;   // the leading side: a cell of the piece and 0 -z, 1 +x, 2 +z, 3 -x
    std::uint32_t lawn = 0;                   // the piece's one lawn; 0 = none (the edge of farms)
    std::vector<FillCell> cells;              // every cell of the strip or edge piece, filled or not, row by row
    bool operator==(const Piece&) const = default;
};

// Every piece, by the square of the map that its first cell is in: a square's strips, then, with `edge`, its edge piece.
std::vector<Piece> Fill(const Map& map, bool edge = true);
// The same in small steps, and again where the map has changed: only the pieces that can differ then.
class Filling {
public:
    explicit Filling(Map start, bool edge = true);
    Map map;   // changed only when Next has said that there is no more, and each change is told:
    void Changed(int x0, int z0, int x1, int z1);   // these cells, or the ground's height at their corners
    // A step, at most a whole strip: 4,000 cells that hang together take about a millisecond. False: there is no more. `out` has no cells
    // if the step ended without a piece; those of kind None are in no piece any more.
    bool Next(Piece& out);

private:
    bool edge_;
    int wide_;                            // squares in x
    std::vector<std::uint8_t> classes_;   // of the cells
    std::vector<char> seen_;              // strip cells
    std::vector<char> listed_;            // squares
    std::vector<int> squares_;            // to be done
    std::size_t classified_ = 0, filled_ = 0;   // so many of them
};

}  // namespace sc4::lotfill
