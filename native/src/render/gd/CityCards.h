// The city's static view in the card's own memory (built-in mod "modernbase", port): corners that are written down once and drawn again as long as
// what they were made from stands. This is the driver's side, which the renderer asks for (Punt); what is written down when, and in which order it is
// drawn, is render/scene/CityBase.h's. A driver without it answers no, and the city is drawn as ever.
#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gd {

// ---- a corner ----
struct CardCorner {
    float place[3];           // in the whole frame, -1 to 1, by the camera it was written down with; that has no perspective
    float uv[2][2];           // of the picture and of the one laid over it, in pictures
    std::uint16_t colour[4];  // 0 to 2, without the daylight; signed formula: the factor's red, green and blue and the corner's own alpha
    std::uint32_t pictures;   // CardPictures
};
static_assert(sizeof(CardCorner) == 40);

enum : std::uint32_t { kCardClampU = 1, kCardClampV = 2, kCardSmooth = 4 };   // else repeated, nearest
constexpr std::uint32_t kCardSelfLit = 1u << 30;                              // the daylight is not laid over this one
constexpr std::uint32_t kCardMostPictures = 4095;                             // number 0: none
// Each number has 12 bits and its way of reading 3.
constexpr std::uint32_t CardPictures(std::uint32_t first, std::uint32_t how, std::uint32_t over, std::uint32_t howOver) {
    return first | how << 12 | over << 15 | howOver << 27;
}

// ---- the pictures' places on the layers ----
constexpr std::uint32_t kCardLayer = 256;   // a layer's width and height
struct CardPlace {
    std::uint32_t x = 0, y = 0, layer = 0;
};
// Rows of boxes of powers of two, one row of each height open at a time. What has a place keeps it until all begins anew.
class CardLayers {
public:
    CardPlace Put(std::uint32_t width, std::uint32_t height) {
        const std::uint32_t wide = std::bit_ceil(width), high = std::bit_ceil(height);
        Row& row = rows_[std::countr_zero(high)];
        if (row.end == 0 || row.at.x + wide > kCardLayer) {
            if (layers_ == 0 || used_ + high > kCardLayer) used_ = 0, ++layers_;
            row = {{0, used_, layers_ - 1}, 1};
            used_ += high;
        }
        const CardPlace place = row.at;
        row.at.x += wide;
        return place;
    }
    std::uint32_t Layers() const { return layers_; }

private:
    struct Row {
        CardPlace at;
        int end = 0;   // 0: none was begun
    } rows_[std::countr_zero(kCardLayer) + 1];
    std::uint32_t layers_ = 0, used_ = 0;
};

// ---- what is written down ----
struct CardState {   // what a draw reads of the driver's state besides its corners, nothing that it does not read
    std::uint8_t isSigned = 0, blend = 0, blendSource = 0, blendTarget = 0, alphaTest = 0, alphaFunction = 0, alphaReference = 0, depthTest = 0, depthFunction = 0, depthWrite = 0;
    std::uint8_t mark = 0, layer = 0;   // DrawMark, LayerKind: what the ambient occlusion is told of it
    friend bool operator==(const CardState&, const CardState&) = default;
};
struct CardRun {
    std::uint32_t state = 0, first = 0, count = 0;   // CardTape::states, indices
};
// While the driver has one (cardTape) its draws go there and nowhere else.
struct CardTape {
    std::vector<CardCorner> corners;
    std::vector<std::uint32_t> indices;   // into corners
    std::vector<CardRun> runs;
    std::vector<CardState> states;        // each once; they stay when the rest is cleared
    unsigned refused = 0;                 // draws that no corner can carry: whoever made them draws them as ever
    double* takeMs = nullptr;             // present only while timing an update for the perf log
    std::uint32_t takes = 0;              // ... of its draws: one in kCardTimedDraw is timed, and counts for all of them
    bool selfLit = false;                 // SC4DrawContext: the colour multiplier has no daylight in it
    float day[3] = {1.0f, 1.0f, 1.0f};    // the daylight that it has in it else
    std::vector<std::uint32_t> squares;   // of the ground, whose corners were drawn: CitySquare
    void Ground(std::uint32_t cellX, std::uint32_t cellZ);
    void Clear() { corners.clear(), indices.clear(), runs.clear(), squares.clear(), refused = 0; }
};
inline CardTape* cardTape = nullptr;
// Two clock reads a draw were a sixth of the writing they measured. A prime, so that a block's draws of the same kind, one in two or four, are not all
// that is timed.
constexpr std::uint32_t kCardTimedDraw = 17;
constexpr std::uint32_t kCitySquareCells = 8;
constexpr std::uint32_t CitySquare(std::uint32_t cellX, std::uint32_t cellZ) { return cellZ / kCitySquareCells << 16 | cellX / kCitySquareCells; }
inline void CardTape::Ground(std::uint32_t cellX, std::uint32_t cellZ) {
    const std::uint32_t square = CitySquare(cellX, cellZ);
    for (std::size_t i = squares.size(); i-- > 0;)
        if (squares[i] == square) return;
    squares.push_back(square);
}

// ---- the driver's side ----
struct CardBytes {
    std::size_t corners = 0, indices = 0, pictures = 0;
    std::size_t growths = 0, reread = 0;   // ever, for the perf log: the times the corners' store grew, and what was read back and sent again
    bool limit = false;                    // since the last Drop: a store was not asked for, it would have passed kMostCardBytes
};
// The most the card's part may hold: corners, list and pictures together, also while a store and the one that replaces it are both there. A 1024 city built
// all over, by calculation from a 512 one: 515 MB of corners (645 with the room for edits), 110 MB of indices (twice while the list is replaced) and up to
// 256 MB of pictures. So that one fits as it is first written, and a card of 2 GB keeps room for the rest; one whose edits pass that room is given up.
constexpr std::size_t kMostCardBytes = std::size_t{1280} << 20;
// From a corner's place, as it was written down, to where it is now: what is added to it, by row, of its x, y, z and 1. The numbers are small, so that
// the sum is as exact as the place. All zero: it has not moved.
struct CardMove {
    float add[3][4] = {};
};
using CardRanges = std::vector<std::pair<std::size_t, std::size_t>>;
class ICityCards {
public:
    virtual ~ICityCards() = default;
    virtual std::uint64_t Serial() const = 0;           // another one: all that was put into the last is gone
    virtual void Record(CardTape* tape) = 0;            // the draws from here on, in the whole frame whatever is clipped; null: no more
    virtual bool Full() const = 0;                      // pictures were refused for want of room: BeginPictures helps if others left since
    virtual void BeginPictures() = 0;                   // no picture is there any more, nor what names one
    virtual bool Put(std::size_t at, const CardCorner* corners, std::size_t count) = 0;   // false: no memory, or over the limit
    // changed: where the indices are not those put before (from, to); a list of another length is all new. The bytes sent; 0: as Put's false.
    virtual std::size_t List(const std::vector<std::uint32_t>& indices, const CardRanges& changed) = 0;
    virtual void Look(const CardMove& moved, const float (&day)[3]) = 0;   // and the daylight now
    virtual void Draw(const CardRun* runs, std::size_t count, const std::vector<CardState>& states) = 0;   // within the driver's clip
    virtual void Drop() = 0;                            // all of it goes back
    virtual CardBytes Bytes() const = 0;
};
constexpr std::uint32_t kCityCardsExtension = 0x0cb2f0e3;   // a port code (not the original's)

}  // namespace gd
