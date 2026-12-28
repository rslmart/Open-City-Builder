#include "app/UiLook.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <set>
#include <utility>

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

void Draw(Canvas& c, const Symbol& symbol, float x, float y, float size, Colour colour, float weight) {   // weight: the line, on the grid
    if (*symbol.solid) c.Fill(Path::Symbol(symbol.solid, x, y, size), colour);
    if (*symbol.line) c.Line(Path::Symbol(symbol.line, x, y, size), weight * size / 24.0f, colour);
}

// ---- the buttons: the pictures' columns are off, at rest, pressed or on, under the pointer --------------------------------
enum State { kOff = 0, kRest = 1, kOn = 2, kUnder = 3 };

// An oval blue button; pressed or on it has a gold edge and sits one pixel lower, as the old ones did.
void Oval(Canvas& c, int state, float x, float y, float rx, float ry, const Symbol& symbol, float symbolY, float size) {
    const float down = state == kOn ? 1.0f : 0.0f;
    const auto oval = [&](float in) { return Path().Ellipse(x, y + down, rx - in, ry - in); };
    const bool small = ry < 12;
    if (state != kOff) c.Shadow(oval(1.0f).Moved(0.8f, small ? 1.5f : 2.5f), small ? 3.0f : 5.0f, kShadow);
    c.Fill(oval(0), kRim);
    const float edge = small ? 1.4f : 2.0f;
    c.Fill(oval(1.0f), state == kOn ? kGold : state == kUnder ? kEdge : state == kOff ? kFieldLine : kButtonEdge);
    const Colour top = state == kOff ? kButtonOffTop : state == kUnder ? kButtonHoverTop : kButtonTop;
    const Colour bottom = state == kOff ? kButtonOffBottom : state == kUnder ? kButtonHoverBottom : kButtonBottom;
    c.Fill(oval(1.0f + edge), top, bottom, y - ry, y + ry);
    Draw(c, symbol, x, symbolY + down, size, Faded(kOnSelected, state == kOff ? 0.55f : 1.0f), 1.75f);
}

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
void Panel(Canvas& c, int, int) {
    const Path outline = PanelOutline();
    c.Fill(outline, kGlassTop, kGlassBottom, 54, 206);
    c.Line(outline, 4, kEdge);
    c.Line(outline, 2, kRim);
    c.Clip(outline);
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

constexpr std::uint32_t kPictures = 0x46a006b0, kCommon = 0x1abe787d;

}  // namespace

const std::vector<Recipe>& UiLookRecipes() {
    static const std::vector<Recipe> recipes{
        // the lower left panel (script c973b411)
        {kPictures, 0x13d14ca0, 235, 222, 1, 1, true, Panel},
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
    };
    return recipes;
}

// ---- the doors ----------------------------------------------------------------------------------------------------------
namespace {
std::atomic<UiLook> g_look{UiLook::Original};

// The recipe for a picture that the game's own packages give: SimCity_1.dat and its like, right in the game's folder. Any other file
// that has it (a pack in a Plugins folder or next to the packages, a mod, another language) wins, picture and script alike.
const Recipe* Ours(std::uint32_t group, std::uint32_t instance) {
    const auto& all = UiLookRecipes();
    const auto recipe = std::find_if(all.begin(), all.end(), [&](const Recipe& r) { return r.group == group && r.instance == instance; });
    if (recipe == all.end()) return nullptr;
    if (!SL::spRM) return &*recipe;   // early start: only the shipped packages are read (LoadResourceBytes)
    cIGZPersistDBSegment* segment = nullptr;
    if (!SL::spRM->FindDBSegment({0x856ddbac, group, instance}, &segment) || !segment) return nullptr;
    cRZString path;
    segment->GetPath(path);
    segment->Release();
    const std::filesystem::path file(path.ToChar());
    std::string name = file.filename().string();
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const std::set<std::string> kShipped{"simcity_1.dat", "simcity_2.dat", "simcity_3.dat", "simcity_4.dat", "simcity_5.dat", "ep1.dat"};
    return kShipped.contains(name) && file.parent_path() == std::filesystem::path(platform::GameDataDir()).parent_path() ? &*recipe : nullptr;
}
}  // namespace

UiLook SessionUiLook() { return g_look; }
void SetSessionUiLook(UiLook look) { g_look = look; }

cGZBuffer* UiLookPicture(std::uint32_t group, std::uint32_t instance) {
    if (SessionUiLook() == UiLook::Original) return nullptr;
    const Recipe* recipe = Ours(group, instance);
    return recipe ? uikit::MakePicture(*recipe) : nullptr;
}

bool UiLookScript(std::string& text) {
    if (SessionUiLook() == UiLook::Original) return false;
    static const std::string kNo = " winflag_alphablend=no", kImage = " image={";
    bool changed = false;
    // Not the panel and the bubble: their windows hold texts, which are drawn without a share of their own, and blend already or need not.
    for (std::size_t from = 0; from < text.size();) {
        const std::size_t end = std::min(text.find('\n', from), text.size()), image = text.find(kImage, from), flag = text.find(kNo, from);
        unsigned group = 0, instance = 0;
        const Recipe* recipe = image < end && flag < end && std::sscanf(text.c_str() + image + kImage.size(), "%x,%x", &group, &instance) == 2 ? Ours(group, instance) : nullptr;
        if (recipe && !recipe->clickThrough) {
            text.replace(flag, kNo.size(), " winflag_alphablend=yes");
            changed = true;
        }
        from = std::min(text.find('\n', from), text.size()) + 1;
    }
    return changed;
}

}  // namespace native
