#include "app/UiPlaces.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <vector>

#include "app/NativeFigures.h"
#include "app/NativeSearch.h"
#include "app/NativeUi.h"
#include "app/UiLook.h"
#include "app/UiScriptText.h"
#include "gz/LowBar.h"

namespace native {

namespace {
using namespace uiscript;
using namespace lowbar;

constexpr std::uint32_t kGroup = 0x96a006b0, kNews = 0x2a2aed99, kBudget = 0xcbc3c2b9, kTaxes = 0xca4c332d;
constexpr const char* kAnchor = "id=0x0000aaaa";
int g_width = 0;          // the screen's
std::uint32_t g_sizeGroup = 0;   // where the script service looks first: texts for this very size of the screen. The game has none from 1280 x 720 up

// ---- the bar's windows, from left to right: the panel; the tools of the mode, in the middle or up to the right edge; the figures ----
enum class Span { Panel, Tools, Rest, Figures };
struct BarWindow { std::uint32_t script, root; Span span; int content; };   // content: its row's width, centred between panel and figures
constexpr BarWindow kWindows[] = {
    {0xc973b411, 0x0987b48f, Span::Panel, 0},
    {0x2bc90671, 0x69e40a1f, Span::Tools, 422},    // the mayor's
    {0x2bc90671, 0xe9889775, Span::Figures, 0},
    {0x69e3d347, 0xc991eda8, Span::Rest, 374},     // God's, before the city is founded
    {0xaa53e3ea, 0x0a78827a, Span::Rest, 374},     // and after
    {0xaa1f1f57, 0xabb26b0e, Span::Tools, 152},    // My Sims
    {0xaa1f1f57, 0x698894d3, Span::Figures, 0},    // behind their pages: here the bar's end
    {0x49889894, 0xc98f49f1, Span::Rest, 390},     // the options
};

// One part's place in its window. `key` finds its line: the id, or for a part without one the area it is shipped with. Without w and h
// it keeps its size; w < 0: the part goes (the old ground, which has the ring round an old button in it). y counts from the bar's top.
struct Part { std::uint32_t root; const char* key; int l, t, w = 0, h = 0; std::uint32_t picture = 0; };
constexpr Part kParts[] = {
    // the panel: the map in its round frame, turn and zoom around it
    {0x0987b48f, "area=(0,1,235,223)", 0, -kRise, kPanelWidth, kRise + kHeight, kPanel},
    {0x0987b48f, "id=0x0bc3b559", 36, -80, 128, 128},
    {0x0987b48f, "id=0x2a4fbb08", 12, -26},
    {0x0987b48f, "id=0x8a4fbaea", 169, -26},
    {0x0987b48f, "id=0x4992046a", 89, -105},
    {0x0987b48f, "id=0xe9920494", 90, 54},
    // name, date, hour, hide; the speed's four buttons, or the selector of the mod "fastcheetah"
    {0x0987b48f, "area=(42,182,189,204)", 204, 5, 0, 0, kPanel},
    {0x0987b48f, "area=(98,140,170,155)", 206, 33, 0, 0, kPanel},
    {0x0987b48f, "id=0xaa75ca06", 206, 31},
    {0x0987b48f, "id=0xaa771fd7", 281, 30},
    {0x0987b48f, "id=0x00000044", 331, 30},
    {0x0987b48f, "id=0xc998bb81", 233, 60},
    {0x0987b48f, "id=0x6a4fbb31", 252, 60},
    {0x0987b48f, "id=0x4a4fbb60", 272, 60},
    {0x0987b48f, "id=0x8998bbdf", 297, 60},
    {0x0987b48f, "id=0x0cbc4f11", 223, 61},
    {0x0987b48f, "id=0x0cbc4f15", 234, 57},
    {0x0987b48f, "id=0x0cbc4f13", 325, 61},
    // the modes; query, routes, options
    {0x0987b48f, "id=0x2988bc85", 358, 1, 46, 42, kGod},
    {0x0987b48f, "id=0xc988bc79", 405, 1, 46, 42, kMayor},
    {0x0987b48f, "id=0x4988bc6a", 452, 1, 46, 42, kSims},
    {0x0987b48f, "id=0x99887766", 359, 45, 44, 36, kAsk},
    {0x0987b48f, "id=0x8b96b73e", 406, 45, 44, 36, kTrips},
    {0x0987b48f, "id=0x8988bc94", 453, 45, 44, 36, kMore},
    // the tools. A menu finds its button by the first window that has the id: the three in both of God's rows stand alike
    {0x69e40a1f, "area=(1,0,158,489)", 0, 0, -1},
    {0x69e40a1f, "id=0x8991ee08", 0, 17},
    {0x69e40a1f, "id=0x0991ee13", 64, 17},
    {0x69e40a1f, "id=0xa994824d", 128, 17},
    {0x69e40a1f, "id=0xe991ee2f", 192, 17},
    {0x69e40a1f, "id=0x0991ee39", 256, 17},
    {0x69e40a1f, "id=0xe999c820", 325, 23},
    {0x69e40a1f, "id=0x6991ee42", 374, 23},
    {0xc991eda8, "id=0x00000001", 0, 0, -1},
    {0xc991eda8, "id=0x49e95d2b", 0, 13},
    {0xc991eda8, "id=0x8a32dddb", 75, 13},
    {0xc991eda8, "id=0x4a551a6b", 150, 13},
    {0xc991eda8, "id=0x69b9324a", 225, 13},
    {0xc991eda8, "id=0xa9ed5617", 300, 13},
    {0x0a78827a, "id=0x00000001", 0, 0, -1},
    {0x0a78827a, "id=0xaa5543a1", 75, 13},
    {0x0a78827a, "id=0x4a551a6b", 150, 13},
    {0x0a78827a, "id=0x69b9324a", 225, 13},
    {0x0a78827a, "id=0xa9ed5617", 300, 13},
    {0xabb26b0e, "id=0x0bb26b19", 0, 0, -1},
    {0xabb26b0e, "id=0xebf9e342", 0, 13},
    {0xabb26b0e, "id=0xabb27a7a", 78, 13},
    {0x698894d3, "id=0x00000002", 0, 0, -1},
    {0x698894d3, "area=(60,0,880,182)", 0, 0, -1},
    {0xc98f49f1, "id=0x26c10a3d", 0, 24},
    {0xc98f49f1, "id=0xc98f4f48", 50, 24},
    {0xc98f49f1, "id=0x26c10a3e", 100, 24},
    {0xc98f49f1, "id=0x8a1da655", 150, 24},
    {0xc98f49f1, "id=0xca1da670", 200, 24},
    {0xc98f49f1, "id=0x098f4f6c", 250, 24},
    {0xc98f49f1, "id=0xa98f4f88", 300, 24},
    {0xc98f49f1, "id=0xca58ebb7", 350, 24},
};

// The figures' parts: rating with its meter and arrows, funds, people, demand, six buttons.
std::vector<Part> FigureParts(const Figures& f) {
    constexpr std::uint32_t kRoot = 0xe9889775;
    const int meter = f.ratingX + 32, bars = f.demandX + 7, x = f.buttonsX;
    return {{kRoot, "area=(2,0,880,182)", 0, 0, f.width, kHeight, f.ground},
            {kRoot, "area=(84,28,249,52)", f.ratingX, f.ratingY, 0, 0, f.ground},
            {kRoot, "id=0x8a517556", meter, f.meterY},
            {kRoot, "id=0x00008a50", meter - 2, f.meterY - 1},
            {kRoot, "id=0xca5a415e", meter - 22, f.meterY + 1},
            {kRoot, "id=0x6a5a4156", meter + 105, f.meterY + 1},
            {kRoot, "area=(100,85,242,104)", f.fundsX, f.fundsY, 0, 0, f.ground},
            {kRoot, "area=(110,112,238,130)", f.peopleX, f.peopleY, 0, 0, f.ground},
            {kRoot, "area=(255,28,295,52)", f.demandX + 1, 1, 0, 0, f.ground},
            {kRoot, "id=0xaa9211b3", f.demandX, 0, 42, kHeight, kDemand},
            {kRoot, "id=0x09d27eb0", bars, kBarsTop, 8, kBarsHeight},
            {kRoot, "id=0xea5650c7", 0, 0, 8, kBarsHeight},   // in each bar a button without a picture, for its tip
            {kRoot, "id=0x29d27ec0", bars + 10, kBarsTop, 8, kBarsHeight},
            {kRoot, "id=0xea5650ca", 0, 0, 8, kBarsHeight},
            {kRoot, "id=0x49d27ed0", bars + 20, kBarsTop, 8, kBarsHeight},
            {kRoot, "id=0xea5650cd", 0, 0, 8, kBarsHeight},
            {kRoot, "id=0x2bc8b116", 0, 0, -1},
            {kRoot, "id=0xabc54125", x, 6},
            {kRoot, "id=0x49edf9b7", x + 36, 6},
            {kRoot, "id=0x00000041", x + 72, 6},
            {kRoot, "id=0x99887755", x, 43},
            {kRoot, "id=0x15200002", x + 36, 43},
            {kRoot, "id=0x15200003", x + 72, 43},
            {kRoot, "id=0xaa6767aa", 0, 0, 1, 1}};
}

// ---- what stands on the bar ----
// The menus of the tools: a column over its button, on a ground of its own. `width` and `top` are the button's; none: beside it (the
// signs, from a button of the landscape menu). `groups`: its buttons open lists of buildings and lie in a row (lowbar::Shelf).
struct Menu { std::uint32_t script; int width, top; bool groups = false; };
constexpr Menu kMenus[] = {
    {0x09923283, 64, 17}, {0xe9949936, 64, 17}, {0xe99237ff, 64, 17, true}, {0x4992f764, 64, 17, true}, {0xc9930681, 64, 17, true}, {0x899302fc, 48, 23},
    {0xe9923283, 74, 13}, {0xaaa44448, 74, 13}, {0xaa356502, 74, 13}, {0x6bb27447, 74, 13}, {0xcb95403e, 0, 0},
};
// The windows of the figures' buttons and of My Sims: at the right. All windows of a script were laid against one button, and some are
// shown together, so they keep to that point, and it moves: `right` and `bottom` are how far their pictures reach from it.
struct Above { std::uint32_t script; int right, bottom; };
constexpr Above kAbove[] = {
    {0x2bc9060f, 575, 108}, {0x4bc906b5, 546, 38}, {0x6bc9065a, 576, 73}, {0x6bc61f19, 573, 108}, {0xcbc905cd, 603, 73}, {kBudget, 573, 38}, {0xaa1f1f57, 868, 67},
};

template <class Row, std::size_t kCount>
const Row* Find(const Row (&rows)[kCount], std::uint32_t script) {
    const auto it = std::find_if(std::begin(rows), std::end(rows), [&](const Row& r) { return r.script == script; });
    return it == std::end(rows) ? nullptr : it;
}
struct Box { int l = 0, t = 0, r = 0, b = 0; };
Box AreaOf(const std::string& line) {
    Box a;
    const std::size_t at = line.find(" area=(");
    if (at != std::string::npos) std::sscanf(line.c_str() + at, " area=(%d,%d,%d,%d)", &a.l, &a.t, &a.r, &a.b);
    return a;
}
// A window's line begins at the left edge; its parts follow, indented, up to the next window's.
bool IsRoot(const std::string& line) { return line.starts_with("<LEGACY "); }
bool Has(const std::string& line, const char* key) { return line.find(std::string(" ") + key + " ") != std::string::npos; }
std::string At(const std::string& line, int l, int t, int w, int h) { return SetKey(line, "area", Area(l, t, l + w, t + h)); }
std::string Pictured(const std::string& line, std::uint32_t picture) {
    char text[32];
    std::snprintf(text, sizeof text, "{%08x,%08x}", lowbar::kPictures, picture);
    return SetKey(line, "image", text);
}
// The window draws `picture` as its own ground, frame and middle, and all of it takes the mouse.
std::string Grounded(const std::string& line, std::uint32_t picture) {
    return SetKey(SetKey(SetKey(SetKey(Pictured(line, picture), "clsid", "GZWinGen"), "blttype", "edge"), "fill", "yes"), "winflag_alphablend", "yes");
}
// The anchor's point (x, y) of its window comes to lie on an edge or corner of the screen.
std::string Anchored(const std::string& line, const char* corner, int x, int y) { return SetKey(At(line, x, y, 1, 1), "caption", Quoted(corner)); }

// A menu from a player's pack keeps its size, buttons and pictures: only its anchor moves, so that it stands on the bar as well.
void PlaceMenu(const Menu& menu, bool shipped, std::vector<std::string>& lines) {
    const bool row = shipped && menu.groups;
    const auto laid = [row](const Box& a) { return row ? Box{a.t, a.l, a.t + a.r - a.l, a.l + a.b - a.t} : a; };   // the column on its side
    int left = INT_MAX, top = row ? INT_MAX : kEdge, right = 0, bottom = 0;
    const auto button = [shipped](const std::string& line) { return shipped && Has(line, "clsid=GZWinBtn") && !Has(line, kAnchor); };
    for (const std::string& line : lines) {
        if (!button(line)) continue;
        const Box a = laid(AreaOf(line));
        left = std::min(left, a.l), top = std::min(top, a.t), right = std::max(right, a.r), bottom = std::max(bottom, a.b);
    }
    int width = right - left + 2 * kEdge, height = bottom - top + 2 * kEdge;
    if (shipped && !row) std::erase_if(lines, [](const std::string& line) { return Has(line, "clsid=GZWinBMP"); });   // the old ground, with the ring
    for (std::string& line : lines) {
        const Box a = AreaOf(line), to = laid(a);
        if (IsRoot(line) && !shipped) width = a.r - a.l, height = a.b - a.t;
        else if (IsRoot(line)) line = At(Grounded(line, kBox), a.l, a.t, width, height);
        else if (button(line)) line = At(line, to.l - left + kEdge, to.t - top + kEdge, a.r - a.l, a.b - a.t);
        else if (row && Has(line, "clsid=GZWinBMP")) {   // the old ground becomes the mark, behind the buttons as before
            line = SetKey(At(DropKey(Pictured(line, kMarked), "imagerect"), 0, 0, 1, 1), "id", Hex(kMark));
            for (const char* key : {"edgeimage", "transparentbkg", "winflag_alphablend", "winflag_ignoremouse"}) line = SetKey(line, key, "yes");
            for (const char* key : {"winflag_visible", "winflag_pbuff"}) line = SetKey(line, key, "no");
        } else if (Has(line, kAnchor)) line = menu.width ? At(line, (width - menu.width) / 2, height + kGap + menu.top, 1, 1) : At(line, -59, height - 45, 1, 1);
    }
}
}  // namespace

int StartLowBar(int width, int height, bool tutorial) {
    char size[32];
    std::snprintf(size, sizeof size, "%.4d%.4d", width, height);
    g_sizeGroup = static_cast<std::uint32_t>(std::strtoul(size, nullptr, 16));
    std::vector<std::uint8_t> packs;
    const bool own = SessionUiLook() == UiLook::Modern && width >= kMinWidth && height >= kMinHeight && !tutorial &&
                     std::all_of(std::begin(kWindows), std::end(kWindows), [&](const BarWindow& w) {
                         return !LoadResourceBytes(0, g_sizeGroup, w.script, packs) && UiLookShipped(0, kGroup, w.script);
                     });
    g_width = width;
    gz::g_lowBar = gz::g_lowBarShown = own ? kHeight : 0;
    return gz::g_lowBar;
}

bool UiPlaces(std::uint32_t group, std::uint32_t script, std::string& text) {
    if (!gz::g_lowBar || (group != kGroup && group != g_sizeGroup)) return false;
    const Menu* const menu = Find(kMenus, script);
    const Above* const above = Find(kAbove, script);
    const bool ours = script == kSearchScript || script == kFiguresScript;
    if (!menu && !above && !ours && script != kNews && !Find(kWindows, script)) return false;
    std::vector<std::string> lines = Lines(text), out;
    if (menu) {
        PlaceMenu(*menu, UiLookShipped(0, group, script), lines);
        text = Join(lines);
        return true;
    }
    const Figures& figures = FiguresFor(g_width);
    const int middle = g_width - kPanelWidth - figures.width;
    const std::vector<Part> parts = FigureParts(figures);
    const BarWindow* window = nullptr;
    std::uint32_t root = 0;
    for (std::string& line : lines) {
        if (IsRoot(line)) {
            root = static_cast<std::uint32_t>(std::strtoul(line.c_str() + std::min(line.find(" id=") + 4, line.size()), nullptr, 16));
            const auto it = std::find_if(std::begin(kWindows), std::end(kWindows), [&](const BarWindow& w) { return w.script == script && w.root == root; });
            window = it == std::end(kWindows) ? nullptr : it;
            if (window && window->span == Span::Panel) line = At(line, 0, 0, kPanelWidth, kRise + kHeight);   // V3D puts it into the corner
            else if (window) line = At(line, 0, 0, window->span == Span::Tools ? middle : window->span == Span::Rest ? middle + figures.width : figures.width, kHeight);
            if (window && window->span != Span::Panel && root != parts.front().root) line = SetKey(Grounded(line, kGround), "winflag_pbuff", "no");   // its own buffer (the options have one) is cut at half the screen at scale 2
            if (ours) line = Grounded(line, kBox);
            const Box a = AreaOf(line);
            if (script == kBudget && root == kTaxes) line = At(line, 3, 165, a.r - a.l, a.b - a.t);   // has no anchor: above the map
        } else if (Has(line, kAnchor)) {
            const Box a = AreaOf(line);
            if (window) line = Anchored(line, "-bl", window->span == Span::Figures ? figures.width - g_width : -kPanelWidth, kHeight - 1);
            else if (above) line = Anchored(line, "-br", above->right + kGap + a.l - 1, kHeight + kGap + above->bottom + a.t - 1);
            else if (script == kNews) line = Anchored(line, "-tl", -90, -8);   // beside the compass
        } else if (window) {
            const auto mine = [&](const Part& p) { return p.root == root && Has(line, p.key); };
            const auto fixed = std::find_if(std::begin(kParts), std::end(kParts), mine);
            const auto figure = std::find_if(parts.begin(), parts.end(), mine);
            const Part* const part = fixed != std::end(kParts) ? fixed : figure != parts.end() ? &*figure : nullptr;
            if (part && part->w < 0) continue;
            if (part) {
                const Box a = AreaOf(line);
                const int l = part->l + (window->content ? (middle - window->content) / 2 : 0), t = part->t + (window->span == Span::Panel ? kRise : 0);
                line = At(line, l, t, part->w ? part->w : a.r - a.l, part->h ? part->h : a.b - a.t);
                if (part->picture) line = Pictured(line, part->picture);
                // a text stands on its own piece of the ground
                if (part->picture == kPanel) line = SetKey(line, "imagerect", Area(l, t, kPanelWidth, kRise + kHeight));
                if (part->picture == figures.ground) line = SetKey(line, "imagerect", Area(l, t, figures.width, kHeight));
            }
        }
        out.push_back(line);
    }
    text = Join(out);
    return true;
}

}  // namespace native
