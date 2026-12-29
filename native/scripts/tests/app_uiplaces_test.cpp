// The low bar's places (app/UiPlaces.h) on the game's own window texts, read from the player's files (SC4_TEST_GAME_DIR), as the
// windows stand on the screen by their anchors: every part of the bar's windows has a place and keeps its id; the bar's windows cover
// it from edge to edge, so no click falls through, and nothing in them lies on another part; a text keeps the room it is shipped with,
// so every language fits as before; menus and big windows stand on the bar, on the screen; and who gets the bar.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "app/NativeCheetahSpeed.h"
#include "app/NativeFigures.h"
#include "app/NativeSearch.h"
#include "app/UiLook.h"
#include "app/UiPlaces.h"
#include "app/UiScriptText.h"
#include "dbpf/DBPFReader.h"
#include "gz/LowBar.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// app_uilook checks these two; here a pack can bring one script
static native::UiLook g_look = native::UiLook::Modern;
static std::uint32_t g_packs = 0, g_variant = 0;   // ... for every size of the screen, or for 1920x1080 alone
namespace native {
UiLook SessionUiLook() { return g_look; }
bool UiLookShipped(std::uint32_t, std::uint32_t, std::uint32_t instance) { return instance != g_packs; }
bool LoadResourceBytes(std::uint32_t, std::uint32_t group, std::uint32_t instance, std::vector<std::uint8_t>&) { return group == 0x19201080 && instance == g_variant; }
}  // namespace native

namespace {
constexpr std::uint32_t kGroup = 0x96a006b0, kPanelScript = 0xc973b411, kNews = 0x2a2aed99;
constexpr std::uint32_t kPanel = 0x0987b48f, kMayor = 0x69e40a1f, kFigures = 0xe9889775, kFounding = 0xc991eda8, kGod = 0x0a78827a, kSims = 0xabb26b0e,
                        kSimsEnd = 0x698894d3, kOptions = 0xc98f49f1, kMap = 0x0bc3b559;
constexpr std::uint32_t kBar[] = {kPanelScript, 0x2bc90671, 0x69e3d347, 0xaa53e3ea, 0xaa1f1f57, 0x49889894};
// the menus and the buttons that open them (View3DWin.cpp); a menu whose text names no window is laid on its button
struct Menu { std::uint32_t script, button; };
constexpr Menu kMenus[] = {{0x09923283, 0x8991ee08}, {0xe9949936, 0x0991ee13}, {0xe99237ff, 0xa994824d}, {0x4992f764, 0xe991ee2f}, {0xc9930681, 0x0991ee39}, {0x899302fc, 0x6991ee42},
                           {0xe9923283, 0x49e95d2b}, {0xaaa44448, 0x8a32dddb}, {0xaa356502, 0xa9ed5617}, {0x6bb27447, 0xabb27a7a}, {0xcb95403e, 0xab9537b7}};
constexpr std::uint32_t kGroups[] = {0xe99237ff, 0x4992f764, 0xc9930681};   // their buttons open lists of buildings
constexpr std::uint32_t kBig[] = {0x2bc9060f, 0x4bc906b5, 0x6bc9065a, 0x6bc61f19, 0xcbc905cd, 0xcbc3c2b9, 0xaa1f1f57, kNews};

struct Box {
    int l = 0, t = 0, r = 0, b = 0;
    Box On(int x, int y) const { return {l + x, t + y, r + x, b + y}; }
    bool Meets(const Box& o) const { return l < o.r && o.l < r && t < o.b && o.t < b; }
    bool In(const Box& o) const { return l >= o.l && t >= o.t && r <= o.r && b <= o.b; }
    int W() const { return r - l; }
    int H() const { return b - t; }
};
std::string Key(const std::string& line, const char* key) {
    const std::string tag = std::string(" ") + key + "=";
    const std::size_t at = line.find(tag);
    if (at == std::string::npos) return {};
    const std::size_t from = at + tag.size(), end = line[from] == '"' ? line.find('"', from + 1) + 1 : line[from] == '(' ? line.find(')', from) + 1 : line.find_first_of(" >", from);
    return line.substr(from, end - from);
}
struct Part {
    std::uint32_t id = 0, script = 0;
    int depth = 0;   // 0: a window
    Box at;          // in its window's coordinates
    bool shown = true, inside = true;   // in its parent
    std::string line;
    bool Is(const char* cls) const { return Key(line, "clsid") == cls; }
};
struct Window : Part { std::vector<Part> parts; };

std::map<std::string, std::pair<int, int>> g_pictures;   // how large the game's pictures are: a picture window draws no more

std::vector<Window> Read(std::uint32_t script, const std::string& text) {
    std::vector<Window> windows;
    std::vector<Part> open;   // the parents at hand
    for (const std::string& line : native::uiscript::Lines(text)) {
        const std::size_t indent = line.find('<');
        if (indent == std::string::npos || line.compare(indent, 8, "<LEGACY ") != 0) continue;
        Part p{static_cast<std::uint32_t>(std::strtoul(Key(line, "id").c_str(), nullptr, 16)), script, int(indent) / 3, {}, Key(line, "winflag_visible") != "no", true, line};
        CHECK(std::sscanf(Key(line, "area").c_str(), "(%d,%d,%d,%d)", &p.at.l, &p.at.t, &p.at.r, &p.at.b) == 4);
        open.resize(std::min(open.size(), std::size_t(p.depth)));
        if (p.depth > 1) {
            p.inside = p.at.In({0, 0, open.back().at.W(), open.back().at.H()});
            p.at = p.at.On(open.back().at.l, open.back().at.t), p.shown &= open.back().shown;
        }
        if (const auto size = g_pictures.find(Key(line, "image")); p.Is("GZWinBMP") && size != g_pictures.end())
            p.at.r = std::min(p.at.r, p.at.l + size->second.first), p.at.b = std::min(p.at.b, p.at.t + size->second.second);
        open.push_back(p);
        if (p.depth == 0) windows.push_back(Window{p, {}});
        else windows.back().parts.push_back(p);
    }
    return windows;
}

std::map<std::uint32_t, std::string> g_shipped;   // the game's texts

// All placed windows at one size of the screen.
struct Screen {
    int width, height;
    std::map<std::uint32_t, std::vector<Window>> scripts, shipped;
    Box bar() const { return {0, height - native::lowbar::kHeight, width, height}; }
    const Window& Get(std::uint32_t root) const {
        for (const auto& [script, windows] : scripts)
            for (const Window& w : windows) if (w.id == root) return w;
        std::printf("no window %08x\n", root);
        std::exit(1);
    }
    // Where a window stands, as the game lays it out: its anchor on the window that the caption names, or on a corner of the screen.
    Box Place(const Window& w) const {
        if (w.id == kPanel) return Box{0, 0, w.at.W(), w.at.H()}.On(0, height - w.at.H());   // by the city view
        for (const Part& p : w.parts) {
            if (p.id != 0xaaaa) continue;
            const std::string to = Key(p.line, "caption");
            int x = 0, y = 0;
            if (to == "\"-tl\"") {}
            else if (to == "\"-bl\"") y = height - 1;
            else if (to == "\"-br\"") x = width - 1, y = height - 1;
            else {
                std::uint32_t id = to.empty() ? 0 : static_cast<std::uint32_t>(std::strtoul(to.c_str() + 1, nullptr, 16));
                for (const Menu& menu : kMenus) if (!id && menu.script == w.script) id = menu.button;
                bool found = false;
                for (const auto& [script, windows] : scripts)
                    for (const Window& other : windows)
                        for (const Part& button : other.parts)
                            if (!found && button.id == id && button.depth == 1 && &other != &w) {
                                const Box at = Place(other);
                                x = at.l + button.at.l, y = at.t + button.at.t, found = true;
                            }
                if (!found) { std::printf("%08x: no anchor %s\n", w.id, to.c_str()); CHECK(false); }
            }
            return Box{0, 0, w.at.W(), w.at.H()}.On(x - p.at.l, y - p.at.t);
        }
        return w.at;
    }
};

Screen At(int width, int height, bool selector) {
    Screen screen{width, height, {}, {}};
    CHECK(native::StartLowBar(width, height, false) == native::lowbar::kHeight);
    for (const auto& [script, game] : g_shipped) {
        std::string text = game;
        if (selector && script == kPanelScript) CHECK(native::PatchSpeedSelectorScript(text));
        const std::vector<Window>& before = screen.shipped[script] = Read(script, text);
        CHECK(native::UiPlaces(kGroup, script, text));
        screen.scripts[script] = Read(script, text);
        // nothing with an id has gone but the old grounds
        std::vector<std::uint32_t> ids, left;
        for (const Window& w : before) for (const Part& p : w.parts) if (p.id && !p.Is("GZWinBMP")) ids.push_back(p.id);
        for (const Window& w : screen.scripts[script]) for (const Part& p : w.parts) if (p.id && !p.Is("GZWinBMP")) left.push_back(p.id);
        if (ids != left) { std::printf("%08x has lost or gained a part\n", script); CHECK(false); }
    }
    return screen;
}

// One window of the bar: each part has got a place, inside, on no other, and no text has less room than it is shipped with.
void CheckParts(const Screen& screen, const Window& w, const std::vector<Window>& shipped) {
    const Box all{0, 0, w.at.W(), w.at.H()};
    const auto old = std::find_if(shipped.begin(), shipped.end(), [&](const Window& s) { return s.id == w.id; });
    std::vector<const Part*> seen;
    for (const Part& p : w.parts) {
        const auto same = [&](const Part& o) { return o.id == p.id && !o.inside; };   // the text of the people sticks out as shipped
        if (!p.inside && (old == shipped.end() || std::none_of(old->parts.begin(), old->parts.end(), same))) { std::printf("%08x: %08x is higher or wider than its parent\n", w.id, p.id); CHECK(false); }
        if (p.id == 0xaaaa || p.depth != 1) continue;
        const bool ground = p.at.W() == all.r;
        if (ground || p.at.W() <= 1) continue;
        if (!p.at.In(all)) { std::printf("%dx%d %08x: %08x is outside: %d,%d,%d,%d\n", screen.width, screen.height, w.id, p.id, p.at.l, p.at.t, p.at.r, p.at.b); CHECK(false); }
        const bool placed = std::none_of(old->parts.begin(), old->parts.end(), [&](const Part& o) { return p.id && o.id == p.id && Key(o.line, "area") == Key(p.line, "area"); });
        if (!placed) { std::printf("%08x: %08x has no place\n", w.id, p.id); CHECK(false); }
        for (const Part* other : seen) {
            // the demand's bars and letters are on their button; the date changes to the hour under the mouse
            const auto on = [&](std::uint32_t id) { return p.id == id || other->id == id; };
            if (on(0xaa9211b3) || on(0xaa75ca06) || (on(0x00008a50) && on(0x8a517556))) continue;
            if (p.at.Meets(other->at)) {
                std::printf("%dx%d %08x: %08x (%d,%d,%d,%d) lies on %08x (%d,%d,%d,%d)\n", screen.width, screen.height, w.id, p.id, p.at.l, p.at.t, p.at.r, p.at.b,
                            other->id, other->at.l, other->at.t, other->at.r, other->at.b);
                CHECK(false);
            }
        }
        seen.push_back(&p);
    }
    std::vector<int> room, had;   // of the texts, in their order
    for (const Part& p : w.parts) if (!Key(p.line, "font").empty()) room.push_back(p.at.W());
    for (const Part& p : old->parts) if (!Key(p.line, "font").empty()) had.push_back(p.at.W());
    if (room != had) { std::printf("%08x: a text has less room\n", w.id); CHECK(false); }
}

// The shelf with the groups on it, at its highest.
Box Shelf(const Screen& screen) {
    const native::lowbar::Shelf s = native::lowbar::ShelfFor(screen.width, screen.height);
    return {s.left, s.top - native::lowbar::kGroupsHeight, s.right, s.bottom};
}

// The groups of a tool: in one row in the order of the old column, at their size, none on another, and the row is as wide as the shelf at most.
void CheckGroups(const Screen& screen, const Window& row) {
    const auto buttons = [](const Window& w, int Box::*along) {
        std::vector<Part> all;
        for (const Part& p : w.parts) if (p.Is("GZWinBtn") && p.id != 0xaaaa) all.push_back(p);
        std::sort(all.begin(), all.end(), [&](const Part& a, const Part& b) { return a.at.*along < b.at.*along; });
        return all;
    };
    const std::vector<Part> now = buttons(row, &Box::l), old = buttons(screen.shipped.at(row.script).front(), &Box::t);
    CHECK(now.size() == old.size() && now.size() >= 3);
    for (std::size_t i = 0; i < std::min(now.size(), old.size()); ++i) {
        CHECK(now[i].id == old[i].id && now[i].at.W() == old[i].at.W() && now[i].at.H() == old[i].at.H());
        CHECK(i == 0 || now[i].at.l >= now[i - 1].at.r + 2);
    }
    CHECK(row.at.W() <= Shelf(screen).W() && row.at.H() <= native::lowbar::kGroupsHeight);
    CHECK(row.parts.front().id == native::lowbar::kMark && !row.parts.front().shown);   // behind them all
}

void CheckScreen(const Screen& screen) {
    const Box bar = screen.bar(), above{0, 0, screen.width, bar.t};
    // the panel, a mode's tools and what is right of them: together the whole bar, once
    const std::vector<std::vector<std::uint32_t>> modes{{kPanel, kMayor, kFigures}, {kPanel, kFounding}, {kPanel, kGod}, {kPanel, kSims, kSimsEnd}, {kPanel, kOptions}};
    for (const auto& mode : modes) {
        int x = 0;
        for (const std::uint32_t root : mode) {
            const Window& w = screen.Get(root);
            const Box at = screen.Place(w);
            CHECK(at.l == x && at.b == bar.b && (root == kPanel ? at.t == bar.t - native::lowbar::kRise : at.t == bar.t));
            CHECK(root == kPanel || w.Is("GZWinGen"));   // takes the mouse everywhere
            CHECK(Key(w.line, "winflag_pbuff") == "no");  // draws on the screen: a buffer of its own is cut at scale 2
            x = at.r;
            CheckParts(screen, w, screen.shipped.at(w.script));
        }
        CHECK(x == bar.r);
    }
    for (const auto& [script, button] : kMenus) {
        const Window& w = screen.scripts.at(script).front();
        const Box at = screen.Place(w);
        if (!at.In(above)) { std::printf("%dx%d menu %08x stands at %d,%d,%d,%d\n", screen.width, screen.height, script, at.l, at.t, at.r, at.b); CHECK(false); }
        for (const Part& p : w.parts)
            if (p.id != 0xaaaa) CHECK(p.at.In({0, 0, w.at.W(), w.at.H()}) && (!p.Is("GZWinBMP") || p.id == native::lowbar::kMark));
        const bool groups = std::find(std::begin(kGroups), std::end(kGroups), script) != std::end(kGroups);
        CHECK(groups == std::any_of(w.parts.begin(), w.parts.end(), [](const Part& p) { return p.id == native::lowbar::kMark; }));
        if (groups) CheckGroups(screen, w);
    }
    for (const std::uint32_t script : kBig)
        for (const Window& w : screen.scripts.at(script)) {
            // My Sims have no shelf; the budget's taxes and its other page left of it have no room beside one at 720
            const bool free = script == 0xaa1f1f57 || (screen.height == 720 && (w.id == 0xaa3ac002 || w.id == 0xca4c332d));
            const bool barred = std::any_of(modes.begin(), modes.end(), [&](const auto& m) { return std::find(m.begin(), m.end(), w.id) != m.end(); });
            if (barred) continue;
            const Box at = screen.Place(w);
            for (const Part& p : w.parts) {   // the window itself is often larger than what it shows
                if (p.id == 0xaaaa || !p.shown || p.Is("0x89e1567c") || p.at.W() <= 1) continue;
                const Box on = p.at.On(at.l, at.t);
                if (!on.In(above)) {
                    std::printf("%dx%d %08x %08x: %08x stands at %d,%d,%d,%d\n", screen.width, screen.height, script, w.id, p.id, on.l, on.t, on.r, on.b);
                    CHECK(false);
                }
                if (!free && on.Meets(Shelf(screen))) { std::printf("%dx%d %08x %08x: %08x at %d,%d,%d,%d lies on the shelf\n", screen.width, screen.height, script, w.id, p.id, on.l, on.t, on.r, on.b); CHECK(false); }
            }
        }
    // the panel's map and what is round it end left of the shelf; Search and Figures are clear of it
    const Window& panel = screen.Get(kPanel);
    for (const Part& p : panel.parts)
        if (p.depth == 1 && p.at.t < native::lowbar::kRise && p.at.W() < native::lowbar::kPanelWidth) CHECK(!p.at.On(0, bar.b - panel.at.H()).Meets(Shelf(screen)));
    CHECK(Shelf(screen).t >= native::kSearchHeight && Shelf(screen).r <= screen.width - native::kFiguresWidth - 8);
}

// A pack's own menu, for this size of the screen alone: it stands on the bar, and nothing but its anchor has changed.
void CheckPacksMenu(Screen screen) {
    const std::uint32_t script = g_packs = 0xe99237ff;
    const std::string& before = g_shipped.at(script);
    std::string text = before;
    CHECK(native::UiPlaces(0x19201080, script, text));
    g_packs = 0;
    const std::vector<std::string> was = native::uiscript::Lines(before), now = native::uiscript::Lines(text);
    CHECK(was.size() == now.size());
    for (std::size_t i = 0; i < std::min(was.size(), now.size()); ++i) CHECK((was[i] == now[i]) == (Key(was[i], "id") != "0x0000aaaa"));
    screen.scripts[script] = Read(script, text);
    CHECK(screen.Place(screen.scripts[script].front()).b == screen.bar().t - 4);
}

// The map is twice as wide as before and square: in its corners a click must still be the map's, and the buttons round it their own.
void CheckMap(const Screen& screen) {
    const Window& panel = screen.Get(kPanel);
    const auto map = std::find_if(panel.parts.begin(), panel.parts.end(), [](const Part& p) { return p.id == kMap; });
    CHECK(map != panel.parts.end() && map->at.W() == 128 && map->at.H() == 128);
    for (const auto& [x, y] : {std::pair{map->at.l, map->at.t}, {map->at.r - 1, map->at.t}, {map->at.l, map->at.b - 1}, {map->at.r - 1, map->at.b - 1}})
        for (const Part& p : panel.parts)
            if (p.id != kMap && p.depth == 1 && (p.Is("GZWinBtn") || !Key(p.line, "font").empty())) CHECK(!p.at.Meets({x, y, x + 1, y + 1}));
}
}  // namespace

int main() {
    using native::StartLowBar;
    // who gets the bar: nobody but Modern, not on a small screen, not in a tutorial, not with a pack's panel; and Modern comes back
    std::string text = "<LEGACY id=0x0987b48f area=(0,0,1,1) >\n";
    const std::string same = text;
    for (const native::UiLook look : {native::UiLook::Original, native::UiLook::Faithful}) {
        g_look = look;
        CHECK(StartLowBar(1920, 1080, false) == 0 && gz::g_lowBar == 0 && !native::UiPlaces(kGroup, kPanelScript, text) && text == same);
    }
    g_look = native::UiLook::Modern;
    CHECK(StartLowBar(1280, 720, false) && !StartLowBar(1279, 720, false) && !StartLowBar(1280, 719, false));
    CHECK(!StartLowBar(1920, 1080, true) && !native::UiPlaces(kGroup, kPanelScript, text) && text == same && StartLowBar(1920, 1080, false));
    for (const std::uint32_t script : kBar) {
        g_packs = script;
        CHECK(!StartLowBar(1920, 1080, false));
        g_packs = 0, g_variant = script;
        CHECK(!StartLowBar(1920, 1080, false) && StartLowBar(1600, 900, false));
        g_variant = 0;
    }
    g_packs = 0x09923283;   // a pack's own tool menu: the bar stays
    CHECK(StartLowBar(1920, 1080, false));
    g_packs = 0;
    CHECK(!native::UiPlaces(0x08000600, kPanelScript, text) && !native::UiPlaces(kGroup, 0x1, text) && text == same);

    const char* dir = std::getenv("SC4_TEST_GAME_DIR");
    if (!dir) {
        std::printf("app_uiplaces: SC4_TEST_GAME_DIR not set, the places were not checked against the game's windows\n");
        return failures ? 1 : 0;
    }
    dbpf::Package game;
    CHECK(game.Open(std::string(dir) + "/SimCity_1.dat", false));
    const auto load = [&](std::uint32_t script) {
        const dbpf::Entry* entry = game.Find(0, kGroup, script);
        std::vector<std::uint8_t> bytes;
        CHECK(entry && game.Read(*entry, bytes));
        g_shipped[script] = std::string(bytes.begin(), bytes.end());
    };
    for (const dbpf::Entry& entry : game.Entries()) {   // a PNG's size
        std::vector<std::uint8_t> png;
        char key[32];
        if (entry.id.type != 0x856ddbac || entry.id.group != 0x46a006b0 || !game.Read(entry, png) || png.size() < 24) continue;
        std::snprintf(key, sizeof key, "{%08x,%08x}", entry.id.group, entry.id.instance);
        g_pictures[key] = {png[18] << 8 | png[19], png[22] << 8 | png[23]};
    }
    for (const std::uint32_t script : kBar) load(script);
    for (const Menu& menu : kMenus) load(menu.script);
    for (const std::uint32_t script : kBig) load(script);
    for (const auto& [width, height] : {std::pair{1280, 720}, {1440, 900}, {1600, 900}, {1920, 1080}, {2560, 1440}})
        for (const bool selector : {false, true}) {
            const Screen screen = At(width, height, selector);
            CheckScreen(screen);
            CheckMap(screen);
            if (width == 1920) CheckPacksMenu(screen);
        }
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("app_uiplaces: all checks passed (%zu window texts)\n", g_shipped.size());
    return failures ? 1 : 0;
}
