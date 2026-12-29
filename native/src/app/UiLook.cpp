#include "app/UiLook.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>
#include <utility>

#include "app/UiPlaces.h"
#include "gz/cIGZPersistDBSegment.h"
#include "gz/cIGZPersistResourceManager.h"
#include "platform/GameDataPath.h"
#include "rz/cRZString.h"
#include "sc4/ServiceLocator.h"

namespace native {

namespace {
using uikit::Canvas;
using uikit::Colour;
using uikit::Path;
using uikit::Recipe;
using uikit::Rgb;

// ---- the colours (day) ------------------------------------------------------------------------------------------------
constexpr Colour kGlassTop = Rgb(0xe3ecf1), kGlassBottom = Rgb(0xb6c8d3), kEdge = Rgb(0xffffff), kRim = Rgb(0x5f7c91), kInk = Rgb(0x17283b),
                 kField = Rgb(0xf3f7f9), kFieldLine = Rgb(0x7d96a8), kHover = Rgb(0xffffff, 0.55f), kButtonTop = Rgb(0x4a72c4),
                 kButtonBottom = Rgb(0x25458a), kButtonHoverTop = Rgb(0x5380dc), kButtonHoverBottom = Rgb(0x294d9b), kButtonOffTop = Rgb(0x93a6bd),
                 kButtonOffBottom = Rgb(0x788da6), kButtonEdge = Rgb(0xdfe8ee), kSelected = Rgb(0x2a4f9e), kOnSelected = Rgb(0xffffff),
                 kGold = Rgb(0xffd75e), kShadow = Rgb(0x0a1624, 0.45f);
constexpr Colour Faded(Colour c, float share) { return {c.r, c.g, c.b, c.a * share}; }
// the coloured edge that tells the groups of tools apart, and the good and bad of the figures
constexpr Colour kLand = Rgb(0x3f9a4d), kZone = Rgb(0xa5bf3a), kRoad = Rgb(0xc274b0), kUtility = Rgb(0xd8c02c), kCivic = Rgb(0xee9430), kDoze = Rgb(0x93a6b6),
                 kAlert = Rgb(0xe2571f), kWeather = Rgb(0xa8784a), kEdges = Rgb(0x8d9440), kDay = Rgb(0x3d8bf2), kRuin = Rgb(0xc43527), kGood = Rgb(0x2f8f46),
                 kBad = Rgb(0xd04330), kTick = Rgb(0xaabdcb);

// ---- the symbols: our own, on a 24 x 24 grid; `solid` is filled, `line` drawn with round ends ---------------------------
struct Symbol { const char* solid; const char* line; };
constexpr Symbol kGod{"O12 12 4", "M12 2.8L12 5.4M12 18.6L12 21.2M2.8 12L5.4 12M18.6 12L21.2 12M5.5 5.5L7.3 7.3M16.7 16.7L18.5 18.5M18.5 5.5L16.7 7.3M7.3 16.7L5.5 18.5"};
constexpr Symbol kMayor{"M7.5 5.5C10.3 4.3 13.7 4.3 16.5 5.5L15.7 14.7L8.3 14.7Z",
                        "M3.5 16.2C7.5 19.2 16.5 19.2 20.5 16.2M3.5 16.2C4.7 15.2 6.1 14.7 8.3 14.7M20.5 16.2C19.3 15.2 17.9 14.7 15.7 14.7"};
constexpr Symbol kSims{"O8 6 2.3O16.5 7 2", "M4.8 20L4.8 13.5A8 13.5 3.2 180 360L11.2 20M8 15L8 20M13.8 20L13.8 14.5A16.5 14.5 2.7 180 360L19.2 20M16.5 16L16.5 20"};
constexpr Symbol kMore{"O5 12 1.9O12 12 1.9O19 12 1.9", ""};
constexpr Symbol kAsk{"O12 19 1.4", "M8.5 9A12 9 3.5 180 419C12.6 12.8 12 13.4 12 15"};
constexpr Symbol kTrips{"O5 18.5 2O19 5.5 2", "M7 18.5L15 18.5A15 15.2 3.3 90 -90L9 11.9A9 8.7 3.2 90 270L16.5 5.5"};
constexpr Symbol kPause{"M7 5L10.2 5L10.2 19L7 19ZM13.8 5L17 5L17 19L13.8 19Z", ""};
constexpr Symbol kPlay{"M8 5L18.5 12L8 19Z", ""};
constexpr Symbol kFast{"M4.5 6L12 12L4.5 18ZM12.5 6L20 12L12.5 18Z", ""};
constexpr Symbol kFaster{"M1.5 6L8.5 12L1.5 18ZM8.5 6L15.5 12L8.5 18ZM15.5 6L22.5 12L15.5 18Z", ""};
constexpr Symbol kPlus{"", "M12 5L12 19M5 12L19 12"};
constexpr Symbol kMinus{"", "M5 12L19 12"};
constexpr Symbol kCounterClockwise{"", "M5 13A11.96 12.27 7 174 -124.5M9.5 3L7.5 7L11.5 8.8"};
constexpr Symbol kClockwise{"", "M19 13A12.04 12.27 7 6 304.5M14.5 3L16.5 7L12.5 8.8"};
constexpr Symbol kDown{"", "M6 9.5L12 15.5L18 9.5"};
constexpr Symbol kUp{"", "M6 14.5L12 8.5L18 14.5"};
// the God tools: raise the land; a cloud in the wind; two neighbours meeting at their edge; a twister; moon and sun; all blown up
constexpr Symbol kTerraform{"", "M2.5 20C7.5 20 8 14 12 14C16 14 16.5 20 21.5 20ZM12 10.5L12 3.5M8.5 7L12 3.5L15.5 7"};
constexpr Symbol kWind{"O8 10 3.6O12.8 8 4.8O17 10.6 3.2M8 9L17 9L17 13.8L8 13.6Z", "M3 17.5L15 17.5A15 15.5 2 90 -90M6 21L12 21"};
constexpr Symbol kReconcile{"", "M12 3L12 21M2.5 12L8.5 12M5.5 8.5L9 12L5.5 15.5M21.5 12L15.5 12M18.5 8.5L15 12L18.5 15.5"};
constexpr Symbol kTwister{"", "M2.5 4L19.5 4M6 8.3L21.5 8.3M6.5 12.6L16 12.6M10 16.8L16.5 16.8M9 21L12 21"};
constexpr Symbol kDayNight{"O16.5 12 3.2M8.5 5.5C4.5 6.5 2.5 9 2.5 12C2.5 15.5 5 18 8.5 18.5C6 16.5 5 14.5 5 12C5 9.5 6 7.5 8.5 5.5Z",
                           "M16.5 4.5L16.5 6M16.5 18L16.5 19.5M22.3 12L22.6 12M20.7 7.8L21.7 6.8M20.7 16.2L21.7 17.2"};
constexpr Symbol kBlast{"M12 1.5L14.3 7.5L20.5 4.5L17.5 10.5L22.5 13.5L16.5 14.8L18 21.5L12.5 17.5L7 21.5L8 15L1.5 13.5L7 10.5L4 4.5L9.8 7.5Z", ""};
// the Mayor's tools
constexpr Symbol kTrees{"M8 3.5L12.5 10L10 10L13.5 15L2.5 15L6 10L3.5 10ZM12.5 19.5C13.5 15 15.5 12.5 17.8 12.5C20 12.5 21.5 15 22.5 19.5Z", "M8 14.5L8 19M2.5 19.8L22 19.8"};
constexpr Symbol kZones{"M12 3L17 6L12 9L7 6Z", "M12 3L22 9L12 15L2 9ZM7 6L17 12M17 6L7 12M2 14.5L12 20.5L22 14.5"};
constexpr Symbol kTransport{"", "M8.5 3.5L3.5 20.5M15.5 3.5L20.5 20.5M12 4.5L12 7M12 10.8L12 13.6M12 17.4L12 20.2"};
constexpr Symbol kPower{"M10.5 2.5L3.5 13L8.3 13L6.8 21.5L14.8 10.3L10 10.3Z",
                        "M18 11.5C19.6 13.6 20.8 15.4 20.8 17C20.8 18.6 19.6 19.8 18 19.8C16.4 19.8 15.2 18.6 15.2 17C15.2 15.4 16.4 13.6 18 11.5Z"};
constexpr Symbol kHall{"M12 2.8L21.5 9L2.5 9Z", "M5.5 11.8L5.5 17.5M9.8 11.8L9.8 17.5M14.2 11.8L14.2 17.5M18.5 11.8L18.5 17.5M3 20.3L21 20.3"};
constexpr Symbol kDozer{"M1.5 8.5L5 8.5C3.8 12.5 3.8 17 5 21.5L1.5 21.5C0.3 17 0.3 12.5 1.5 8.5ZM9 13.5L9 4.5L17 4.5L17 9.5L21.5 10.5L22 13.5ZM10 15L20 15A20 18.2 3.2 -90 90L10 21.4A10 18.2 3.2 90 270Z",
                        "M5 14.5L10 14.5"};
constexpr Symbol kWarning{"O12 17 1.3", "M12 3.5L22 20.5L2 20.5ZM12 9.5L12 13.8"};
// the figures' buttons: a house for the style of what is built, an adviser speaking, money, stacked maps, a curve, two voices
constexpr Symbol kHouse{"M10 14.5L14 14.5L14 20L10 20Z", "M2.5 11.5L12 3.5L21.5 11.5M5.5 10L5.5 20L18.5 20L18.5 10"};
constexpr Symbol kAdviser{"O8 9 3", "M3 20.5L3 19A8 19 5 180 360L13 20.5M13.5 3.5L21.5 3.5L21.5 10.5L18 10.5L15.5 13L15.5 10.5L13.5 10.5Z"};
constexpr Symbol kMoney{"", "M15.5 5.5C14.5 2.5 8.5 2.8 8.8 6.5C9 9.8 16.5 10.5 16.3 14C16.2 16 14.5 16.8 13 16.5M8.5 18.5C9.5 21.5 15.5 21.2 15.2 17.5C15 14.2 7.5 13.5 7.7 10C7.8 8 9.5 7.2 11 7.5"};   // the simoleon
constexpr Symbol kMaps{"M12 3L21.5 8L12 13L2.5 8Z", "M2.5 12.5L12 17.5L21.5 12.5M2.5 16.5L12 21.5L21.5 16.5"};
constexpr Symbol kGraph{"", "M3.5 3.5L3.5 20.5L21 20.5M7 16L11 10.5L14.5 13.5L20.5 6"};
constexpr Symbol kVoices{"M10.5 15.5L16 15.5L20 19.5L19.5 15.5L21.5 15.5L21.5 8.5L17 8.5L17 13.5L10.5 13.5Z", "M2.5 3.5L14 3.5L14 11L8.5 11L5 14.5L5.5 11L2.5 11Z"};
// My Sims: the microphone and the car
constexpr Symbol kMicrophone{"M9 6A12 6 3 180 360L15 11A12 11 3 0 180Z", "M6 11A12 11 6 180 0M12 17L12 21M8 21L16 21"};
constexpr Symbol kCar{"O7.5 17 2.6O16.5 17 2.6", "M4.5 17L2.5 17L2.5 12.5L6 11.5L8.5 6.5L15.5 6.5L18.5 11.5L21.5 12.5L21.5 17L19.5 17M10.2 17L13.8 17M6 11.5L18.5 11.5"};

void Draw(Canvas& c, const Symbol& symbol, float x, float y, float size, Colour colour, float weight) {   // weight: the line, on the grid
    if (*symbol.solid) c.Fill(Path::Symbol(symbol.solid, x, y, size), colour);
    if (*symbol.line) c.Line(Path::Symbol(symbol.line, x, y, size), weight * size / 24.0f, colour);
}

// ---- the buttons: the pictures' columns are off, at rest, pressed or on, under the pointer --------------------------------
enum State { kOff = 0, kRest = 1, kOn = 2, kUnder = 3 };

// A raised button: `shape(in)` is its outline `in` pixels inside, from y0 to y1. Outside the rim, then the edge of its state, then the face.
struct Face { Colour rim, rimOff; float rimWidth; Colour top, bottom, underTop, underBottom; };
constexpr Face kBlue{kRim, kRim, 1.0f, kButtonTop, kButtonBottom, kButtonHoverTop, kButtonHoverBottom};
// a tool of a column: blue, within the coloured edge of its group
constexpr Face Group(Colour c) { return {c, {(c.r + 1.2f) / 3, (c.g + 1.3f) / 3, (c.b + 1.4f) / 3, 1}, 3.0f, kButtonTop, kButtonBottom, kButtonHoverTop, kButtonHoverBottom}; }
constexpr Face kEmergency{kAlert, Group(kAlert).rimOff, 3.0f, Rgb(0xe0642a), Rgb(0xb13f0f), Rgb(0xf0742f), Rgb(0xc64b13)};

template <class Shape>
void Raised(Canvas& c, int state, float y0, float y1, bool small, const Face& face, float edge, const Shape& shape) {
    if (state != kOff) c.Shadow(shape(1.0f).Moved(0.8f, small ? 1.5f : 2.5f), small ? 3.0f : 5.0f, kShadow);
    c.Fill(shape(0.0f), state == kOff ? face.rimOff : face.rim);
    c.Fill(shape(face.rimWidth), state == kOn ? kGold : state == kUnder ? kEdge : state == kOff ? kFieldLine : kButtonEdge);
    const Colour top = state == kOff ? kButtonOffTop : state == kUnder ? face.underTop : face.top;
    const Colour bottom = state == kOff ? kButtonOffBottom : state == kUnder ? face.underBottom : face.bottom;
    c.Fill(shape(face.rimWidth + edge), top, bottom, y0, y1);
}

// An oval button; pressed or on it has a gold edge and sits one pixel lower, as the old ones did.
void Oval(Canvas& c, int state, float x, float y, float rx, float ry, const Symbol& symbol, float symbolY, float size, const Face& face = kBlue) {
    const float down = state == kOn ? 1.0f : 0.0f;
    const auto oval = [&](float in) { return Path().Ellipse(x, y + down, rx - in, ry - in); };
    const bool small = ry < 12;
    Raised(c, state, y - ry, y + ry, small, face, face.rimWidth > 1 ? 1.2f : small ? 1.4f : 2.0f, oval);
    Draw(c, symbol, x, symbolY + down, size, Faded(kOnSelected, state == kOff ? 0.55f : 1.0f), 1.75f);
}
// the tools of the three columns, at their cells' sizes: 74 x 58 (God, My Sims), 64 x 50 (Mayor), 48 x 38 (bulldozer, emergency)
void GodTool(Canvas& c, int state, Colour group, const Symbol& symbol) { Oval(c, state, 35, 28, 33, 24.5f, symbol, 28, 31, Group(group)); }
void MayorTool(Canvas& c, int state, Colour group, const Symbol& symbol) { Oval(c, state, 31, 23, 29.5f, 21, symbol, 23, 27, Group(group)); }
void SmallTool(Canvas& c, int state, const Face& face, const Symbol& symbol) { Oval(c, state, 23, 17.5f, 21.5f, 15.5f, symbol, 17.5f, 22, face); }
// the figures' six buttons, and the one that brings a hidden panel back: rounded squares
void Square(Canvas& c, int state, float l, float t, float r, float b, float radius, const Symbol& symbol, float size) {
    const float down = state == kOn ? 1.0f : 0.0f;
    const auto box = [&](float in) { return Path().Box(l + in, t + down + in, r - in, b + down - in, std::max(1.0f, radius - in)); };
    Raised(c, state, t, b, true, kBlue, 1.0f, box);
    Draw(c, symbol, (l + r) / 2, (t + b) / 2 + down, size, Faded(kOnSelected, state == kOff ? 0.55f : 1.0f), 1.9f);
}
void Panelled(Canvas& c, int state, const Symbol& symbol) { Square(c, state, 4, 3, 30, 30, 7, symbol, 20); }

// A flat button on the glass: only its symbol, a light field under the pointer, the selection's blue when pressed or on.
void Flat(Canvas& c, int state, float w, float h, const Symbol& symbol, float size, bool quiet = false) {
    const Path field = Path().Box(0.5f, 0.5f, w - 0.5f, h - 0.5f, std::min(4.0f, h / 2.0f - 1.0f));
    const bool blue = state == kOn && !quiet;
    if (blue) c.Fill(field, kSelected);
    else if (state == kUnder) c.Fill(field, kHover);
    else if (state == kOn) {   // on, but the game is paused: marked, without the colour
        c.Fill(field, kFieldLine);
        c.Fill(Path().Box(1.5f, 1.5f, w - 1.5f, h - 1.5f, 3.0f), kField);
    }
    Draw(c, symbol, w / 2.0f, h / 2.0f, size, blue ? kOnSelected : Faded(kInk, state == kOff ? 0.4f : 1.0f), 2.3f);
}

// ---- the panel: within the outline of the old one, half a pixel inside, so clicks go where they went ------------------------
Path PanelOutline() {
    return Path().Move(50, 54.2f).Cubic(123.7f, 54.2f, 142.2f, 86.1f, 151.8f, 100.4f).Line(189.3f, 156.2f).Cubic(192.8f, 161.4f, 198.2f, 163.3f, 206.1f, 163.3f)
        .Line(228, 163.3f).Cubic(229.4f, 163.3f, 234.5f, 165.9f, 234.5f, 169).Line(234.5f, 199.5f).Cubic(234.5f, 202.8f, 230.5f, 205.5f, 228.5f, 205.5f)
        .Line(14.1f, 205.5f).Cubic(6, 205.5f, 0.5f, 201.1f, 0.5f, 191.6f).Line(0.5f, 64.2f).Cubic(0.5f, 61.5f, 2.2f, 60.4f, 5.7f, 59.3f)
        .Cubic(16.2f, 56, 32.8f, 54.2f, 50, 54.2f).Close();
}
void Field(Canvas& c, float l, float t, float r, float b) {
    c.Fill(Path().Box(l, t, r, b, 5), kFieldLine);
    c.Fill(Path().Box(l + 1, t + 1, r - 1, b - 1, 4), kField);
}
// Glass within one outline, with the panel's thin edge.
void Glass(Canvas& c, const Path& outline, float y0, float y1) {
    c.Fill(outline, kGlassTop, kGlassBottom, y0, y1);
    c.Line(outline, 4, kEdge);
    c.Line(outline, 2, kRim);
    c.Clip(outline);
}
void Panel(Canvas& c, int, int) {
    Glass(c, PanelOutline(), 54, 206);
    c.Fill(Path().Box(15, 68, 85, 138, 5), kRim);   // the map's frame: the map itself is a window at (18, 71)
    c.Fill(Path().Box(16, 69, 84, 137, 4), kEdge);
    c.Fill(Path().Box(18, 71, 82, 135, 1), kField);
    Field(c, 92, 134.5f, 169.5f, 156.5f);           // the date
    Field(c, 40, 181, 191, 202);                    // the city's name
}

// The hour's bubble over the date.
void Bubble(Canvas& c, int, int) {
    c.Fill(Path().Box(0, 0, 48, 21, 5), kRim);
    c.Fill(Path().Box(1, 1, 47, 20, 4), kField);
}

// The compass on the ground: a ring with its three short arms, and an arrow towards north.
template <int kX, int kY>
void Compass(Canvas& c, int, int) {
    constexpr float x = 33, y = 21.5f, rx = 13.5f, ry = 9;
    const float dx = kX * 0.7071f, dy = kY * 0.7071f;
    const auto at = [&](float ux, float uy, float far) { return std::pair<float, float>{x + ux * rx * far, y + uy * ry * far}; };
    Path arms, head;
    for (const auto& [ux, uy] : {std::pair{-dx, -dy}, std::pair{-dy, dx}, std::pair{dy, -dx}}) {
        const auto [ax, ay] = at(ux, uy, 1.0f);
        const auto [bx, by] = at(ux, uy, 1.55f);
        arms.Move(ax, ay).Line(bx, by);
    }
    const auto [tx, ty] = at(dx, dy, 2.6f);
    const auto [lx, ly] = at(dx * 1.45f - dy * 0.75f, dy * 1.45f + dx * 0.75f, 1.0f);
    const auto [mx, my] = at(dx, dy, 1.62f);
    const auto [nx, ny] = at(dx * 1.45f + dy * 0.75f, dy * 1.45f - dx * 0.75f, 1.0f);
    head.Move(tx, ty).Line(lx, ly).Line(mx, my).Line(nx, ny).Close();
    const Path ring = Path().Ellipse(x, y, rx, ry);
    for (int pass = 0; pass < 2; ++pass) {   // a dark edge keeps it readable on light ground
        const float more = pass == 0 ? 1.8f : 0.0f;
        const Colour colour = pass == 0 ? Rgb(0x0a1624, 0.35f) : Rgb(0xffffff, 0.9f);
        c.Line(ring, 2.4f + more, colour);
        c.Line(arms, 2.4f + more, colour);
        if (pass == 0) c.Line(head, more, colour);
        c.Fill(head, colour);
    }
}

// ---- behind the tool columns: a rail, a sweep, a ring round the mode's button, in one piece -----------------------------------
// The outlines of `shapes` are drawn clockwise and may overlap: the edge goes round all of them, outside. The colour is the
// panel's at its top, where the columns meet it.
void Backing(Canvas& c, const Path& shapes) {
    c.Line(shapes, 4, kRim);
    c.Line(shapes, 2, kEdge);
    c.Fill(shapes, kGlassTop);
}
// God's rail, above the piece with the ring: see-through, and whole where the two meet
template <int kHeight>
void Rail(Canvas& c, int, int) {
    Backing(c, Path().Box(2, 2, 20, kHeight + 20, 9));
    c.Fade(0.65f, 1.0f, kHeight - 50.0f, float(kHeight));
}
void GodRing(Canvas& c, int, int) {
    Path shapes;
    shapes.Box(2, -20, 20, 12, 1).Ellipse(56, 43, 31, 24);
    shapes.Move(2, 0).Line(20, 0).Line(20, 5).Cubic(21, 18, 32, 23, 48, 23).Line(56, 60).Cubic(28, 60, 2, 40, 2, 10).Close();
    Backing(c, shapes);
    Oval(c, kOn, 56, 42, 28, 21, kGod, 42, 28);   // the column lies over the panel's mode button: the old picture has one painted in
}
void MayorBack(Canvas& c, int, int) {
    Path shapes;
    shapes.Box(2, 9, 20, 434, 9).Ellipse(125, 465, 30, 23);
    shapes.Move(2, 400).Line(20, 400).Line(20, 421).Cubic(22, 442, 45, 446, 75, 447).Line(112, 444).Line(112, 486).Line(96, 468).Cubic(45, 468, 2, 455, 2, 424).Close();
    Backing(c, shapes);
    c.Fade(0.65f, 1.0f, 370, 420);
    Oval(c, kOn, 125.5f, 463.5f, 26, 19, kMayor, 464, 27);
}
void SimsBack(Canvas& c, int, int) {
    Path shapes;
    shapes.Box(3, 2, 21, 232, 9).Ellipse(128, 258, 27, 21);
    shapes.Move(3, 200).Line(21, 200).Line(21, 215).Cubic(24, 236, 60, 240, 100, 240).Line(125, 238).Line(125, 276).Line(105, 265).Cubic(50, 262, 3, 248, 3, 215).Close();
    shapes.Move(128, 268).Line(150, 260).Cubic(152, 274, 154, 281, 159, 287).Line(149, 287).Cubic(146, 281, 140, 278, 132, 277).Close();
    Backing(c, shapes);
    c.Fade(0.65f, 1.0f, 170, 215);
    Oval(c, kOn, 128, 257, 23, 17, kSims, 256.5f, 23);
}

// ---- the Mayor's figures --------------------------------------------------------------------------------------------------
// The texts stand in windows of their own, which show pieces of a second picture (dx, dy from the ground's place) without
// blending: ground and pieces draw the same glass and fields, so that no seam and no square corner shows. The two labels
// (mayor rating, RCI) stand on the glass itself.
struct Spot { float l, t, r, b, dx, dy; };
constexpr Spot kSpots[] = {{100, 85, 242, 104, 9, 0}, {110, 112, 238, 130, 12, -1}};   // funds, population
void Spots(Canvas& c, bool pieces) {
    for (const Spot& s : kSpots) {
        const float dx = pieces ? s.dx : 0.0f, dy = pieces ? s.dy : 0.0f;
        Field(c, s.l + dx, s.t + dy, s.r + dx, s.b + dy);
    }
}
// before the number of people: a head and shoulders, in the text's colour
void Head(Canvas& c, float x, float y) {
    c.Fill(Path().Ellipse(x, y, 3.2f, 3.2f).Move(x - 5.5f, y + 11).Cubic(x - 5.5f, y + 2.5f, x + 5.5f, y + 2.5f, x + 5.5f, y + 11).Close(), Rgb(0x3f4967));
}
// where the old ground answers a click: a curve on top, the slope at the left that hides behind the panel, the step down under the maps
void MayorGround(Canvas& c, int, int) {
    Glass(c, Path().Move(240.2f, 0).Line(863.7f, 0).Cubic(871.6f, 0, 878, 6.8f, 878, 15.2f).Line(878, 167).Cubic(878, 175.3f, 871.7f, 182, 863.9f, 182)
                 .Line(537, 182).Line(537, 141).Line(145.1f, 141).Line(143.1f, 140).Line(64, 140).Cubic(60, 140, 58, 139, 54.5f, 135.2f).Line(5.9f, 63).Line(0.6f, 58)
                 .Line(21, 58).Line(21, 14.4f).Cubic(69, 6.8f, 154, -0.25f, 240.2f, 0).Close(), 29, 181);
    c.Fill(Path().Box(96, 55, 248, 70, 5), Faded(kRim, 0.2f));   // behind the rating's ticks and arrows
    Spots(c, false);
    Head(c, 103, 117);
}
void MayorPieces(Canvas& c, int, int) {
    c.Fill(Path().Box(0, 0, 878, 182, 0), kGlassTop, kGlassBottom, 29, 181);
    Spots(c, true);
}
// The rating's ticks: the game shows one of the 26 rows, from -100 at the top to 100 at the bottom, across the whole meter.
void Rating(Canvas& c, int, int) {
    Path empty, good, bad, middle;
    for (int row = 0; row < 26; ++row) {
        const float v = (row + 0.5f) / 13.0f - 1.0f, y = float(row);
        const int filled = int(std::lround(std::fabs(v) * 12));
        for (int k = 0; k < 12; ++k) {   // from the middle outwards
            (v < 0 && k < filled ? bad : empty).Box(44.0f - 4 * k, y, 47.0f - 4 * k, y + 1, 0);
            (v > 0 && k < filled ? good : empty).Box(55.0f + 4 * k, y, 58.0f + 4 * k, y + 1, 0);
        }
        middle.Box(49, y, 53, y + 1, 0);
    }
    c.Fill(empty, kTick);
    c.Fill(good, kGood);
    c.Fill(bad, kBad);
    c.Fill(middle, kInk);
}
// three arrows down (left, red) and three up (right, green): the game shows one to three of either
void Arrows(Canvas& c, int, int) {
    Path down, up;
    for (int k = 0; k < 3; ++k) {
        const float l = 7.0f * k, r = 21.0f + 7.0f * k;
        down.Move(l + 6, 0.9f).Line(l + 6, 8.1f).Line(l + 0.8f, 4.5f).Close();
        up.Move(r + 1, 0.9f).Line(r + 6.2f, 4.5f).Line(r + 1, 8.1f).Close();
    }
    c.Fill(down, kBad);
    c.Fill(up, kGood);
}
// behind the demand bars (the game draws them, kBar high from kTop): a track for each and their zero line; under the pointer or pressed, a frame
template <int kTop, int kBar, int kHeight>
void Demand(Canvas& c, int state, int) {
    constexpr float zero = kTop + kBar / 2;
    const float share = state == kOff ? 0.4f : 1.0f;
    for (int i = 0; i < 3; ++i) {
        c.Fill(Path().Box(6.5f + 10 * i, kTop - 1, 15.5f + 10 * i, kTop + kBar + 1, 3), Faded(kFieldLine, 0.45f * share));
        c.Fill(Path().Box(7.5f + 10 * i, kTop, 14.5f + 10 * i, kTop + kBar, 2), Faded(kField, 0.75f * share));
    }
    c.Fill(Path().Box(4, zero - 0.5f, 38, zero + 0.5f, 0), Faded(kRim, share));
    if (state == kOn || state == kUnder) c.Line(Path().Box(1.5f, 1.5f, 40.5f, kHeight - 1.5f, 7), 1.6f, state == kOn ? kGold : kRim);
}
void Tray(Canvas& c, int, int) { c.Fill(Path().Box(0.5f, 6, 54.5f, 116, 8), Faded(kRim, 0.22f)); }
// the opinion polls: a field for each of the six, and the frame round each bar
void Polls(Canvas& c, int, int) {
    Glass(c, Path().Box(0.5f, 0.5f, 515.5f, 129.5f, 7), 0, 130);
    for (int i = 0; i < 6; ++i) {
        const float l = 11.0f + 163.0f * float(i % 3), t = i < 3 ? 34.0f : 78.0f;
        Field(c, l, t, l + 152, t + 41);
    }
}
void PollFrame(Canvas& c, int, int) { c.Line(Path().Box(0.8f, 0.8f, 100.2f, 10.2f, 4), 1.4f, kRim); }

// ---- the bar of the look "Modern" (app/UiPlaces.h) --------------------------------------------------------------------------
// The glass of the bar with its edge on top: every piece draws the same, so none shows where the next begins.
void Strip(Canvas& c, float width, float top) {
    const float foot = top + lowbar::kHeight;
    c.Fill(Path().Box(0, top, width, foot, 0), kGlassTop, kGlassBottom, top, foot);
    c.Fill(Path().Box(0, top, width, top + 1, 0), kRim);
    c.Fill(Path().Box(0, top + 1, width, top + 2.5f, 0), kEdge);
}
void Divider(Canvas& c, float x, float top) { c.Fill(Path().Box(x, top + 8, x + 1, top + lowbar::kHeight - 8, 0), Faded(kRim, 0.4f)); }
// The panel: the strip, and before it the round frame of the map, which stands out above it.
void BarPanel(Canvas& c, int, int) {
    constexpr float top = lowbar::kRise;
    Strip(c, lowbar::kPanelWidth, top);
    Divider(c, lowbar::kPanelWidth - 1, top);
    const Path round = Path().Ellipse(100, 94, 92.5f, 92.5f);
    c.Fill(round, kGlassTop, kGlassBottom, 1, 187);
    c.Line(Path().Ellipse(100, 94, 91, 91), 2, kEdge);
    c.Line(round, 2, kRim);
    c.Fill(Path().Box(34, 28, 166, 160, 5), kRim);
    c.Fill(Path().Box(35, 29, 165, 159, 4), kEdge);
    c.Fill(Path().Box(36, 30, 164, 158, 1), kField);
    Field(c, 202, top + 5, 353, top + 27);          // the city's name
    Field(c, 201, top + 29.5f, 279, top + 51.5f);   // the date
}
void BarFigures(Canvas& c, const lowbar::Figures& f) {
    const auto x = [](int v) { return static_cast<float>(v); };
    Strip(c, x(f.width), 0);
    Divider(c, 0, 0);
    c.Fill(Path().Box(x(f.ratingX + 8), x(f.meterY - 2), x(f.ratingX + 160), x(f.meterY + 13), 5), Faded(kRim, 0.2f));
    Field(c, x(f.fundsX), x(f.fundsY), x(f.fundsX + 142), x(f.fundsY + 19));
    Field(c, x(f.peopleX), x(f.peopleY), x(f.peopleX + 128), x(f.peopleY + 18));
    Head(c, x(f.peopleX - 7), x(f.peopleY + 5));
}
// The ground of a menu and of our own windows, in 3 x 3 tiles: glass with round corners.
void BarBox(Canvas& c, int, int) {
    c.Fill(Path().Box(0.3f, 0.3f, 47.7f, 47.7f, 9), kRim);
    c.Fill(Path().Box(1.3f, 1.3f, 46.7f, 46.7f, 8), kEdge);
    c.Fill(Path().Box(2.8f, 2.8f, 45.2f, 45.2f, 6.5f), kGlassTop);
}
// The grounds of a shelf's entries, and of its open group, in 3 x 3 tiles: the active one, the one under the mouse.
void Marked(Canvas& c, int, int) {
    c.Fill(Path().Box(0, 0, 24, 24, 5), kSelected);
    c.Fill(Path().Box(2, 2, 22, 22, 3.5f), kEdge);
}
void Pointed(Canvas& c, int, int) {
    c.Fill(Path().Box(0, 0, 24, 24, 5), Faded(kRim, 0.5f));
    c.Fill(Path().Box(1, 1, 23, 23, 4), kField);
}
void Mode(Canvas& c, int state, const Symbol& symbol) { Oval(c, state, 22, 19.5f, 21, 17.5f, symbol, 19.5f, 23); }
void Lesser(Canvas& c, int state, const Symbol& symbol) { Oval(c, state, 21, 16.5f, 18, 14, symbol, 16.5f, 18); }

constexpr std::uint32_t kPictures = 0x46a006b0, kCommon = 0x1abe787d;
constexpr std::uint32_t kPanelArrow = 0x53244588;   // also the minimize button of many windows: ours only where the city asks

}  // namespace

const std::vector<Recipe>& UiLookRecipes() {
    static const std::vector<Recipe> recipes{
        // the lower left panel (script c973b411)
        {kPictures, 0x13d14ca0, 235, 222, 1, 1, true, Panel, true},   // the one a click reads
        {kPictures, 0x13d14c10, 24, 22, 4, 1, false, [](Canvas& c, int s, int) { Flat(c, s, 24, 22, kDown, 17); }},                // hide the tools
        {kPictures, 0x13d14c80, 22, 21, 4, 1, false, [](Canvas& c, int s, int) { Flat(c, s, 22, 21, kPlus, 17); }},                // zoom
        {kPictures, 0x13d14c90, 21, 12, 4, 1, false, [](Canvas& c, int s, int) { Flat(c, s, 21, 12, kMinus, 17); }},
        {kPictures, 0x13d14c60, 19, 21, 4, 1, false, [](Canvas& c, int s, int) { Flat(c, s, 19, 21, kClockwise, 17); }},           // turn
        {kPictures, 0x13d14c70, 19, 21, 4, 1, false, [](Canvas& c, int s, int) { Flat(c, s, 19, 21, kCounterClockwise, 17); }},
        {kPictures, 0x13d14c20, 18, 16, 4, 1, false, [](Canvas& c, int s, int) { Flat(c, s, 18, 16, kPause, 16); }},               // speed; the second row while paused
        {kPictures, 0x13d14c30, 19, 16, 4, 2, false, [](Canvas& c, int s, int row) { Flat(c, s, 19, 16, kPlay, 16, row == 1); }},
        {kPictures, 0x13d14c40, 24, 16, 4, 2, false, [](Canvas& c, int s, int row) { Flat(c, s, 24, 16, kFast, 17, row == 1); }},
        {kPictures, 0x13d14c50, 29, 16, 4, 2, false, [](Canvas& c, int s, int row) { Flat(c, s, 29, 16, kFaster, 17, row == 1); }},
        {kPictures, 0x14415860, 64, 50, 4, 1, false, [](Canvas& c, int s, int) { Oval(c, s, 30, 22, 28, 21, kGod, 22, 28); }},      // the modes
        {kPictures, 0x14015555, 60, 46, 4, 1, false, [](Canvas& c, int s, int) { Oval(c, s, 28, 20, 26, 19, kMayor, 20.5f, 27); }},
        {kPictures, 0x13f15230, 54, 42, 4, 1, false, [](Canvas& c, int s, int) { Oval(c, s, 25, 18, 23, 17, kSims, 17.5f, 23); }},
        {kPictures, 0x13e14fb3, 34, 26, 4, 1, false, [](Canvas& c, int s, int) { Oval(c, s, 15, 10, 13, 9, kMore, 10, 18); }},
        // the two halves of the question button
        {kPictures, 0x14015547, 37, 21, 4, 1, false, [](Canvas& c, int s, int) {
             Oval(c, s, 18.5f, 21, 13.5f, 18.5f, kAsk, 13, 15);
             c.Fill(Path().Box(6, 20, 31, 22, 0), Faded(kButtonEdge, 0.7f));
         }},
        {kPictures, 0x4b8da4a4, 37, 23, 4, 1, false, [](Canvas& c, int s, int) { Oval(c, s, 18.5f, 0, 13.5f, 17, kTrips, 7, 13); }},
        {kPictures, 0x14416102, 66, 43, 1, 1, false, Compass<1, -1>},
        {kPictures, 0x14416105, 66, 43, 1, 1, false, Compass<-1, -1>},
        {kPictures, 0x14416104, 66, 43, 1, 1, false, Compass<-1, 1>},
        {kPictures, 0x14416103, 66, 43, 1, 1, false, Compass<1, 1>},
        {kCommon, 0x13d14ca3, 48, 21, 1, 1, true, Bubble},
        // behind the God (before and after the city is founded), Mayor and My Sims columns (scripts 69e3d347, aa53e3ea, 2bc90671, aa1f1f57)
        {kPictures, 0x14415876, 74, 351, 1, 1, false, Rail<351>},
        {kPictures, 0x1441587b, 74, 291, 1, 1, false, Rail<291>},
        {kPictures, 0x14415870, 90, 70, 1, 1, false, GodRing},
        {kPictures, 0x14015546, 157, 489, 1, 1, false, MayorBack},
        {kPictures, 0x8bb230d4, 161, 289, 1, 1, false, SimsBack},
        // God's tools
        {kPictures, 0x14415874, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kLand, kTerraform); }},
        {kPictures, 0x14415879, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kWeather, kWind); }},
        {kPictures, 0x14415878, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kEdges, kReconcile); }},
        {kPictures, 0x14415872, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kCivic, kTwister); }},
        {kPictures, 0x14415873, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kDay, kDayNight); }},
        {kPictures, 0x1441587a, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kRuin, kBlast); }},
        // the Mayor's
        {kPictures, 0x14215e21, 64, 50, 4, 1, false, [](Canvas& c, int s, int) { MayorTool(c, s, kLand, kTrees); }},
        {kPictures, 0x14215e22, 64, 50, 4, 1, false, [](Canvas& c, int s, int) { MayorTool(c, s, kZone, kZones); }},
        {kPictures, 0x14215e23, 64, 50, 4, 1, false, [](Canvas& c, int s, int) { MayorTool(c, s, kRoad, kTransport); }},
        {kPictures, 0x14215e24, 64, 50, 4, 1, false, [](Canvas& c, int s, int) { MayorTool(c, s, kUtility, kPower); }},
        {kPictures, 0x14215e25, 64, 50, 4, 1, false, [](Canvas& c, int s, int) { MayorTool(c, s, kCivic, kHall); }},
        {kPictures, 0x14015548, 48, 38, 4, 1, false, [](Canvas& c, int s, int) { SmallTool(c, s, Group(kDoze), kDozer); }},
        {kPictures, 0x14215e26, 48, 38, 4, 1, false, [](Canvas& c, int s, int) { SmallTool(c, s, kEmergency, kWarning); }},
        // My Sims'
        {kPictures, 0xabb172fb, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kRoad, kMicrophone); }},
        {kPictures, 0xabb172fa, 74, 58, 4, 1, false, [](Canvas& c, int s, int) { GodTool(c, s, kLand, kCar); }},
        // the Mayor's figures (script 2bc90671) and the opinion polls (4bc906b5)
        {kPictures, 0x4bbe9c7d, 878, 182, 1, 1, false, MayorGround, true},
        {kPictures, 0x14015545, 878, 182, 1, 1, true, MayorPieces},   // under texts: not blended
        {kPictures, 0x14015549, 102, 26, 1, 1, true, Rating},
        {kPictures, 0x1401554b, 42, 9, 1, 1, true, Arrows},
        {kPictures, 0x1401554c, 42, 118, 4, 1, false, Demand<40, 71, 118>},
        {kPictures, 0x0bc6638a, 55, 117, 1, 1, false, Tray},
        {kPictures, 0x14015550, 34, 35, 4, 1, false, [](Canvas& c, int s, int) { Panelled(c, s, kHouse); }},     // building style
        {kPictures, 0x14015541, 34, 35, 4, 1, false, [](Canvas& c, int s, int) { Panelled(c, s, kAdviser); }},
        {kPictures, 0x14015542, 34, 35, 4, 1, false, [](Canvas& c, int s, int) { Panelled(c, s, kMoney); }},     // budget
        {kPictures, 0x14015543, 34, 35, 4, 1, false, [](Canvas& c, int s, int) { Panelled(c, s, kMaps); }},      // data views
        {kPictures, 0x14015544, 34, 35, 4, 1, false, [](Canvas& c, int s, int) { Panelled(c, s, kGraph); }},
        {kPictures, 0x14015583, 34, 35, 4, 1, false, [](Canvas& c, int s, int) { Panelled(c, s, kVoices); }},    // opinion polls
        {kPictures, 0x2bbeb1af, 516, 130, 1, 1, false, Polls},
        {kPictures, 0x14015585, 101, 11, 1, 1, false, PollFrame},
        // the button that brings a hidden panel back (V3D asks for it itself)
        {kPictures, kPanelArrow, 21, 19, 4, 1, false, [](Canvas& c, int s, int) { Square(c, s, 2, 1, 19, 17, 4, kUp, 15); }},
        // the low bar's own
        {lowbar::kPictures, lowbar::kGround, 84, lowbar::kHeight, 1, 1, false, [](Canvas& c, int, int) { Strip(c, 84, 0); }},
        {lowbar::kPictures, lowbar::kPanel, lowbar::kPanelWidth, lowbar::kRise + lowbar::kHeight, 1, 1, true, BarPanel, true},
        {lowbar::kPictures, lowbar::kNarrow, lowbar::kNarrowFigures.width, lowbar::kHeight, 1, 1, false, [](Canvas& c, int, int) { BarFigures(c, lowbar::kNarrowFigures); }},
        {lowbar::kPictures, lowbar::kWide, lowbar::kWideFigures.width, lowbar::kHeight, 1, 1, false, [](Canvas& c, int, int) { BarFigures(c, lowbar::kWideFigures); }},
        {lowbar::kPictures, lowbar::kGod, 46, 42, 4, 1, false, [](Canvas& c, int s, int) { Mode(c, s, native::kGod); }},
        {lowbar::kPictures, lowbar::kMayor, 46, 42, 4, 1, false, [](Canvas& c, int s, int) { Mode(c, s, native::kMayor); }},
        {lowbar::kPictures, lowbar::kSims, 46, 42, 4, 1, false, [](Canvas& c, int s, int) { Mode(c, s, native::kSims); }},
        {lowbar::kPictures, lowbar::kAsk, 44, 36, 4, 1, false, [](Canvas& c, int s, int) { Lesser(c, s, native::kAsk); }},
        {lowbar::kPictures, lowbar::kTrips, 44, 36, 4, 1, false, [](Canvas& c, int s, int) { Lesser(c, s, native::kTrips); }},
        {lowbar::kPictures, lowbar::kMore, 44, 36, 4, 1, false, [](Canvas& c, int s, int) { Lesser(c, s, native::kMore); }},
        {lowbar::kPictures, lowbar::kDemand, 42, lowbar::kHeight, 4, 1, false, Demand<lowbar::kBarsTop, lowbar::kBarsHeight, lowbar::kHeight>},
        {lowbar::kPictures, lowbar::kBox, 48, 48, 1, 1, false, BarBox},
        {lowbar::kPictures, lowbar::kMarked, 24, 24, 1, 1, false, Marked},
        {lowbar::kPictures, lowbar::kPointed, 24, 24, 1, 1, false, Pointed},
        {lowbar::kPictures, lowbar::kScrollUp, 24, 24, 4, 1, false, [](Canvas& c, int s, int) { Square(c, s, 1, 1, 22, 21, 5, kUp, 17); }},
        {lowbar::kPictures, lowbar::kScrollDown, 24, 24, 4, 1, false, [](Canvas& c, int s, int) { Square(c, s, 1, 1, 22, 21, 5, kDown, 17); }},
    };
    return recipes;
}

// ---- the doors ----------------------------------------------------------------------------------------------------------
namespace {
std::atomic<UiLook> g_look{UiLook::Original};

// The recipe for a picture that the game's own packages give, or for one of the low bar's own.
const Recipe* Ours(std::uint32_t group, std::uint32_t instance, bool panelArrow = false) {
    if (instance == kPanelArrow && !panelArrow) return nullptr;
    const auto& all = UiLookRecipes();
    const auto recipe = std::find_if(all.begin(), all.end(), [&](const Recipe& r) { return r.group == group && r.instance == instance; });
    if (recipe == all.end()) return nullptr;
    // early start: only the shipped packages are read (LoadResourceBytes)
    return group == lowbar::kPictures || !SL::spRM || UiLookShipped(0x856ddbac, group, instance) ? &*recipe : nullptr;
}
}  // namespace

bool UiLookShipped(std::uint32_t type, std::uint32_t group, std::uint32_t instance) {
    cIGZPersistDBSegment* segment = nullptr;
    if (!SL::spRM || !SL::spRM->FindDBSegment({type, group, instance}, &segment) || !segment) return false;
    cRZString path;
    segment->GetPath(path);
    segment->Release();
    const std::filesystem::path file(path.ToChar());
    std::string name = file.filename().string();
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const std::set<std::string> kShipped{"simcity_1.dat", "simcity_2.dat", "simcity_3.dat", "simcity_4.dat", "simcity_5.dat", "ep1.dat"};
    return kShipped.contains(name) && file.parent_path() == std::filesystem::path(platform::GameDataDir()).parent_path();
}

UiLook SessionUiLook() { return g_look; }
void SetSessionUiLook(UiLook look) { g_look = look; }

cGZBuffer* UiLookPicture(std::uint32_t group, std::uint32_t instance) {
    if (SessionUiLook() == UiLook::Original) return nullptr;
    const Recipe* recipe = Ours(group, instance);
    return recipe ? uikit::MakePicture(*recipe) : nullptr;
}

cGZBuffer* UiLookPanelArrow(std::uint32_t group, std::uint32_t instance) {
    const Recipe* recipe = SessionUiLook() != UiLook::Original && instance == kPanelArrow ? Ours(group, instance, true) : nullptr;
    return recipe ? uikit::MakePicture(*recipe) : nullptr;
}

bool UiLookScript(std::string& text) {
    if (SessionUiLook() == UiLook::Original) return false;
    static const std::string kNo = " winflag_alphablend=no", kImage = " image={", kButton = "clsid=GZWinBtn ";
    bool changed = false;
    // Not the panel and the bubble: their windows hold texts, which are drawn without a share of their own, and blend already or need not.
    for (std::size_t from = 0; from < text.size();) {
        const std::size_t end = std::min(text.find('\n', from), text.size()), image = text.find(kImage, from), flag = text.find(kNo, from);
        unsigned group = 0, instance = 0;
        // buttons only: a tool column's own window names one of its buttons' pictures and is left as it is
        const Recipe* recipe = text.find(kButton, from) < end && image < end && flag < end && std::sscanf(text.c_str() + image + kImage.size(), "%x,%x", &group, &instance) == 2 ? Ours(group, instance) : nullptr;
        if (recipe && !recipe->clickThrough) {
            text.replace(flag, kNo.size(), " winflag_alphablend=yes");
            changed = true;
        }
        from = std::min(text.find('\n', from), text.size()) + 1;
    }
    return changed;
}

}  // namespace native
