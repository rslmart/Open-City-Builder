#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "app/UiPlaces.h"
#include "fake_winmgr2.h"
#include "sc4/DllMods.h"
#include "sc4/Submenus.h"
#include "sc4/WinCatalogView.h"
#include "sc4/WinTertiaryMenuFrame.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {
struct TestFont final : gz::IWinFont {
    int refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    std::uint32_t DefaultTextColor() override { return 0; }
    std::uint32_t DefaultShadowColor() override { return 0; }
    struct Line { int x, y; std::string text; std::uint32_t color; };
    std::vector<Line> lines;   // what is drawn; for the shelf each letter is 7 wide and a line 16 high
    std::int16_t LineHeight(int, int) override { return 16; }
    std::uint32_t WordsToFitInWidth(const char* t, std::uint32_t n, int width, std::uint32_t*, int) override {
        const std::uint32_t fits = std::uint32_t(width) / 7;
        if (n <= fits) return n;
        for (std::uint32_t i = fits; i > 0; --i) if (t[i - 1] == ' ') return i;
        return fits;
    }
    bool FormatForEllipsis(cIGZString& text, const cIGZString& ellipsis, const cRZRect& area, bool) override {
        const std::uint32_t fits = std::uint32_t(area.right - area.left) / 7;
        if (text.Strlen() > fits) text.Resize(fits - ellipsis.Strlen()), text.AppendChars(ellipsis.Data(), ellipsis.Strlen());
        return true;
    }
    int CountLines(const char*, std::uint32_t, int) override { return 0; }
    int WrappedWidth(const char*, std::uint32_t, int) override { return 0; }
    void MeasureText(const char*, std::uint32_t, cRZRect&) override {}
    int TextWidth(const char*, std::uint32_t) override { return 0; }
    void DrawText(IWinBuffer*, int x, int y, const char* t, std::uint32_t n, std::uint32_t c, std::uint32_t, const cRZRect*, int) override { lines.push_back({x, y, std::string(t, n), c}); }
    void DrawTextBox(IWinBuffer*, const cRZRect&, const char*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const cRZRect*, int) override {}
};
struct FontSrc final : gz::IWinFontSource {
    TestFont font; std::uint32_t asked = 0;
    gz::IWinFont* Font(std::uint32_t style) override { asked = style; return &font; }
    bool Available() override { return true; }
};
struct Icon final : IWinBuffer {
    struct Blt_ { cRZRect s, d; }; std::vector<Blt_> blts; int locks = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    const cRZRect* GetBounds() const override { return nullptr; }
    std::uint32_t MakeNativeColor(std::uint8_t, std::uint8_t, std::uint8_t) override { return 0; }
    void NativeToRGB(std::uint32_t, std::uint8_t&, std::uint8_t&, std::uint8_t&) override {}
    void* GetDrawContext() override { return nullptr; }
    bool SetFadeAlpha(std::uint8_t) override { return false; }
};
struct Target final : IWinBuffer {   // the window's draw buffer: records Blt(source) calls
    std::vector<std::pair<IWinBuffer*, std::pair<cRZRect, cRZRect>>> blts; int locks = 0, unlocks = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    const cRZRect* GetBounds() const override { return nullptr; }
    std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return std::uint32_t(r) << 16 | std::uint32_t(g) << 8 | b; }
    void NativeToRGB(std::uint32_t, std::uint8_t&, std::uint8_t&, std::uint8_t&) override {}
    void* GetDrawContext() override { return nullptr; }
    bool SetFadeAlpha(std::uint8_t) override { return false; }
    bool Lock(std::uint32_t f) override { ++locks; return f == 0x8010; }
    void Unlock(std::uint32_t) override { ++unlocks; }
    bool Blt(IWinBuffer* s, const cRZRect& a, const cRZRect& b) override { blts.push_back({s, {a, b}}); return true; }
};
struct Callout final : cISC4WinCalloutBox {
    cGZWin* win; std::string title, text; cRZPoint poi; cRZRect avoid, constraint{1, 2, 3, 4}; int refs = 1;
    explicit Callout(cGZWin* w) : win(w) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    cIGZWin* AsIGZWin() override { return win; }
    void SetBackgroundImage(cIGZBuffer*, int, int) override {}
    cIGZBuffer* GetBackgroundImage() const override { return nullptr; }
    void SetTitle(const cIGZString& t) override { title = t.ToChar(); }
    const cIGZString& GetTitle() const override { static cRZString s; return s; }
    void SetText(const cIGZString& t) override { text = t.ToChar(); }
    const cIGZString& GetText() const override { static cRZString s; return s; }
    void SetTitleFontStyle(std::uint32_t) override {}
    void SetTextFontStyle(std::uint32_t) override {}
    void SetIcon(cIGZBuffer*) override {}
    cIGZBuffer* GetIcon() const override { return nullptr; }
    void SetIconMeter(cIGZBuffer*, std::uint32_t, float) override {}
    void SetPointOfInterest(const cRZPoint& p) override { poi = p; }
    const cRZPoint& GetPointOfInterest() const override { return poi; }
    void SetAvoidanceRect(const cRZRect& r) override { avoid = r; }
    const cRZRect& GetAvoidanceRect() const override { return avoid; }
    void SetConstraintRect(const cRZRect& r) override { constraint = r; }
    const cRZRect& GetConstraintRect() const override { return constraint; }
};
// The real menu frame (the catalog's parent in the game), its EnableScrollArrow recorded.
struct Parent final : sc4::cSC4WinTertiaryMenuFrame {
    bool up = false, down = false; int calls = 0;
    using cSC4WinTertiaryMenuFrame::cSC4WinTertiaryMenuFrame;
    void EnableScrollArrow(bool u, bool d) override { up = u; down = d; ++calls; cSC4WinTertiaryMenuFrame::EnableScrollArrow(u, d); }
};
struct Host final : ICatalogViewHost {
    std::vector<std::uint32_t> sounds;
    std::string MakeMoneyString(std::int64_t v) override { return "$" + std::to_string(v); }
    void PlaySound(std::uint32_t id) override { sounds.push_back(id); }
};
// A notification target that takes the choice of item 101 without the city.
struct Chooser final : cGZWin {
    using cGZWin::cGZWin;
    bool InputFree(const cGZMessage& c) const override { return c.type == kGZMsgCommand && c.param1 == 0x49d993d4 && c.param3 == 101; }
};
struct Toolbar final : cGZWin {
    using cGZWin::cGZWin;
    bool InputFree(const cGZMessage& c) const override { return c.param1 == 0x287259f6 && c.param2 == submenus::kVirtualSubmenuButton && c.param3 == 100; }
};
struct View final : cSC4WinCatalogView {
    using cSC4WinCatalogView::cSC4WinCatalogView;
    void SetDraw(IWinBuffer* b, cRZRect a) { drawBuffer_ = b; drawArea_ = a; }
};
cSC4CatalogItem* MakeItem(const char* name, std::uint32_t id, std::uint32_t cost, Icon* icon = nullptr) {
    auto* i = new cSC4CatalogItem; i->AddRef();
    i->SetName(cRZString(name)); i->SetDescription(cRZString((std::string("desc ") + name).c_str())); i->SetItemID(id); i->SetItemType(7); i->SetCost(cost);
    if (icon) i->SetIcon(icon);
    return i;
}
}

// The shelf (look "Modern") at each size of the screen: the entries, their order and what a click does are the list's; the mouse finds an entry
// exactly where it is drawn; every text stays inside its entry, a name too long for two lines ends in an ellipsis and is whole in the callout.
static void TestShelf(FakeMgr2& m, Host& host, TestFont& font) {
    namespace lowbar = native::lowbar;
    Icon icon;
    const std::string longest = "Instalaciones de tratamiento de aguas residuales y Donaudampfschifffahrtsgesellschaft";
    const auto name = [&](int i) { return i % 5 == 2 ? longest : i % 5 == 1 ? std::string("Large Elementary School") : "Park " + std::to_string(i); };
    for (const auto& [screenW, screenH, columns] : {std::tuple{1280, 720, 3}, {1440, 900, 4}, {1920, 1080, 7}})
        for (const int count : {20, 5000}) {
            const lowbar::Shelf shelf = lowbar::ShelfFor(screenW, screenH);
            CHECK(shelf.columns == columns);
            auto* parent = new Parent(&m); parent->AddRef();
            parent->LayShelf({shelf.left, shelf.top, shelf.right, shelf.bottom}, lowbar::kEdge, lowbar::kScrollWidth, nullptr, nullptr, nullptr);
            auto* v = new View(&m); v->AddRef();
            auto* old = new View(&m); old->AddRef();   // the original's list of the same catalogue
            cRZRect list; parent->GetContentRect(list);
            for (View* one : {v, old}) {
                one->SetItemSize(44, 44, 5);
                one->SetArea(list);
                for (int i = 0; i < count; ++i) {
                    cSC4CatalogItem* item = MakeItem(name(i).c_str(), 1000 + i, 100 * i, &icon);
                    if (i % 7 == 3) item->SetEnabled(false), item->SetDescription(cRZString("Not yet earned."));
                    one->AddItem(item);
                    item->Release();
                }
            }
            v->SetShelf({columns, lowbar::kEntryHeight, lowbar::kEdge + lowbar::kGroupsHeight, {}, {}});
            parent->ChildAdd(v);
            v->Init(); old->Init();
            auto* cw = new cGZWin(&m); cw->AddRef();
            auto* oldCw = new cGZWin(&m); oldCw->AddRef();
            Callout callout(cw), oldCallout(oldCw);
            v->SetCalloutBox(&callout); old->SetCalloutBox(&oldCallout);
            Target target;
            v->SetDraw(&target, cRZRect{100, 50, 100 + list.right - list.left, 50 + list.bottom - list.top});
            const int last = (count - 1) / columns + 1 - lowbar::kShelfRows;   // the last position
            for (const int scroll : {0, last / 2, last}) {
                v->SetScrollPosition(scroll);
                CHECK(v->GetScrollPosition() == scroll && parent->up == (scroll > 0) && parent->down == (scroll < last));
                target.blts.clear(); font.lines.clear();
                v->GZPaint();
                const int first = scroll * columns, shown = std::min(count - first, columns * lowbar::kShelfRows);
                CHECK(static_cast<int>(target.blts.size()) == shown);
                std::size_t line = 0;
                for (int i = 0; i < shown; ++i) {
                    const int index = first + i;
                    const cRZRect at = v->EntryRect(index), icon = target.blts[i].second.second;
                    CHECK(at.left >= 0 && at.top >= 0 && at.right <= list.right - list.left && at.bottom <= list.bottom - list.top);
                    CHECK(icon.left - 100 >= at.left && icon.right - 100 <= at.right && icon.top - 50 >= at.top && icon.bottom - 50 <= at.bottom);
                    CHECK(icon.right - icon.left == 44 && icon.bottom - icon.top == 44 && target.blts[i].second.first.right - target.blts[i].second.first.left == 44);
                    CHECK((target.blts[i].second.first.left == 0) == (index % 7 == 3));   // grey
                    std::string drawn;
                    for (; line < font.lines.size() && font.lines[line].x - 100 < at.right && font.lines[line].x - 100 > at.left && font.lines[line].y - 50 < at.bottom; ++line) {
                        const TestFont::Line& l = font.lines[line];
                        CHECK(l.x >= icon.right && l.x - 100 + int(l.text.size()) * 7 <= at.right && l.y - 50 >= at.top && l.y - 50 + 16 <= at.bottom);
                        CHECK((l.color == 0x17283b) == (index % 7 != 3));
                        drawn += l.text + "|";
                    }
                    const std::string price = index ? "$" + std::to_string(100 * index) + "|" : "";
                    if (index % 5 == 2) CHECK(drawn.find("...|" + price) != std::string::npos && drawn.compare(0, 14, "Instalaciones ") == 0);
                    else if (index % 5 == 0) CHECK(drawn == name(index) + "|" + price);
                    if (i != 0 && i != shown / 2 && i != shown - 1) continue;
                    // the mouse: the corners of the drawn entry are its own, a step further is not
                    for (const auto& [x, y, inside] : {std::tuple{at.left, at.top, true}, {at.right - 1, at.bottom - 1, true}, {at.right, at.top, false}, {at.left, at.bottom, false}}) {
                        v->GZOnMouseMove(x, y, 0);
                        CHECK((v->HighlightedIndex() == index) == inside);
                    }
                    v->GZOnMouseMove(at.left, at.top, 0);
                    old->SetHighlightedItem(index);
                    CHECK(callout.title == oldCallout.title && callout.text == oldCallout.text && callout.title.compare(0, name(index).size(), name(index)) == 0);
                    CHECK(at.top + callout.avoid.top == -(lowbar::kEdge + lowbar::kGroupsHeight));   // above the groups, on none of them
                    const int now = old->SelectedIndex();
                    m.posted.clear(); host.sounds.clear();
                    v->GZOnMouseUpL(at.left, at.top, 0); old->GZOnMouseUpL(0, 0, 0);
                    const bool enabled = index % 7 != 3;
                    CHECK(m.posted.size() == (enabled ? 2u : 0u) && host.sounds.size() == 2 && host.sounds[0] == host.sounds[1]);
                    if (enabled) CHECK(m.posted[0].param1 == m.posted[1].param1 && m.posted[0].param2 == m.posted[1].param2 && m.posted[0].param3 == 1000u + index && m.posted[1].param3 == 1000u + index);
                    CHECK(v->SelectedIndex() == (enabled ? index : now));
                    v->GZOnMouseExit(nullptr);
                }
                CHECK(line == font.lines.size());
            }
            v->SetScrollPosition(last);   // a notch of the wheel is a row, either way
            v->GZOnMouseWheel(5, 5, 0, 120); CHECK(v->GetScrollPosition() == std::max(0, last - 1));
            v->GZOnMouseWheel(5, 5, 0, -120); CHECK(v->GetScrollPosition() == last);
            v->GZOnMouseMove(v->EntryRect(count - 1).right + 1, v->EntryRect(count - 1).top, 0);   // beside the last one
            CHECK(v->HighlightedIndex() == -1 || (count - 1) % columns == columns - 1);
            v->MakeItemVisible(1000); CHECK(v->GetScrollPosition() == 0);
            v->MakeItemVisible(1000 + count - 1); CHECK(v->GetScrollPosition() == last);
            if (count == 5000) {   // neither a drawing nor a step looks at more than the shown entries
                const auto time = [](const auto& run) {
                    const auto start = std::chrono::steady_clock::now();
                    for (int i = 0; i < 200; ++i) run(i);
                    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 200;
                };
                const double paint = time([&](int) { v->GZPaint(); });
                const double step = time([&](int i) { v->GZOnMouseWheel(5, 5, 0, i % 2 ? 120 : -120); });
                std::printf("shelf %dx%d, %d entries: a drawing %.1f us, a scroll step %.1f us\n", screenW, screenH, count, paint, step);
                CHECK(paint < 5000 && step < 5000);
            }
            v->SetCalloutBox(nullptr); old->SetCalloutBox(nullptr);
            cw->Release(); oldCw->Release();
            old->Shutdown(); old->Release();
            v->Release();
            parent->Release();
        }
}

int main() {
    FakeMgr2 m; Host host; SetCatalogViewHost(&host); FontSrc fonts; gz::SetWinFontSource(&fonts);
    auto* parent = new Parent(&m); parent->AddRef();
    auto* v = new View(&m); v->AddRef();
    v->SetArea(0, 0, 40, 100);
    v->SetItemSize(32, 20, 4);
    parent->ChildAdd(v);
    v->Init();
    CHECK(fonts.asked == 0x68963c4c && fonts.font.refs == 2);
    CHECK(parent->calls >= 1 && !parent->up);

    CHECK(v->CalcPreferredSize(0).y == 0 && v->CalcPreferredSize(0).x == 32);
    CHECK(v->CalcPreferredSize(3).y == 3 * 24 - 4);

    Icon icon;
    cSC4CatalogItem* items[6];
    for (int i = 0; i < 6; ++i) items[i] = MakeItem(i == 1 ? "Park" : "Road", 100 + i, i == 1 ? 250 : 0, &icon);
    for (auto* it : items) v->AddItem(it);
    CHECK(v->GetItemCount() == 6);

    CHECK(v->GetItem(0) == nullptr);
    CHECK(v->GetItemByID(103) == items[3] && v->GetItemByID(5) == nullptr);
    // visible rows: (100 + 4) / 24 = 4; max scroll 2
    v->SetScrollPosition(5);
    CHECK(v->GetScrollPosition() == 2 && parent->up && !parent->down);
    v->SetScrollPosition(-3);
    CHECK(v->GetScrollPosition() == 0 && !parent->up && parent->down);
    v->ChangeScrollPos(1);
    CHECK(v->GetScrollPosition() == 1 && host.sounds.size() == 1 && host.sounds[0] == 0x2a5c322b);
    v->ChangeScrollPos(0);
    CHECK(host.sounds.size() == 1);

    // wheel: one notch of 120 scrolls... delta 600 -> -2 rows; delta -300 -> +1
    v->SetScrollPosition(2);
    v->GZOnMouseWheel(0, 0, 0, 600);
    CHECK(v->GetScrollPosition() == 0);
    v->GZOnMouseWheel(0, 0, 0, -300);
    CHECK(v->GetScrollPosition() == 1);
    v->SetScrollPosition(0);

    // item queries
    int x = 0, y = 0;
    CHECK(v->GetItemPositionByID(102, x, y) && x == 0x30 && y == 10 + 24 * 2);
    CHECK(!v->GetItemPositionByID(999, x, y));
    CHECK(v->SetEnabledAllItemsExceptItemWithID(104, false));
    CHECK(!items[0]->GetEnabled() && items[4]->GetEnabled());
    CHECK(!v->SetEnabledAllItemsExceptItemWithID(999, true) && items[0]->GetEnabled());
    v->SetSelectedItemByID(103); CHECK(v->GetSelectedItem() == items[3] && v->GetSelectedItemID() == 103);
    v->SetSelectedItemByID(999); CHECK(v->GetSelectedItem() == nullptr && v->GetSelectedItemID() == 0);

    // make visible
    v->MakeItemVisible(105); CHECK(v->GetScrollPosition() == 2);   // 1 - 4 + 5
    v->MakeItemVisible(100); CHECK(v->GetScrollPosition() == 0);
    v->MakeItemVisible(102); CHECK(v->GetScrollPosition() == 0);
    CHECK(!v->MakeItemVisible(7));

    // callout
    auto* cw = new cGZWin(&m); cw->AddRef();
    Callout callout(cw);
    v->GZOnMouseExit(nullptr);
    v->SetCalloutBox(&callout);
    CHECK(callout.refs == 2 && cw->GetParentWin() == v);
    CHECK(v->GZOnMouseMove(5, 30, 0));      // row (30 - 2)/24 = 1
    CHECK(v->HighlightedIndex() == 1 && v->GetHighlightedItem() == items[1]);
    CHECK(callout.title == "Park - $250" && callout.text == "desc Park");
    CHECK(callout.poi.x == 0x30 && callout.poi.y == 10 + 24);
    CHECK(callout.constraint.left == 0x30 && callout.constraint.top == 2 && callout.constraint.right == 3);
    CHECK(callout.avoid.left == 0 && callout.avoid.right == 0 && cw->IsVisible());
    v->GZOnMouseMove(5, 4, 0);   // row 0
    CHECK(callout.title == "Road");
    v->GZOnMouseMove(5, 99999, 0); CHECK(v->HighlightedIndex() == -1 && !cw->IsVisible());
    v->GZOnMouseMove(5, 4, 0);
    v->GZOnMouseExit(nullptr); CHECK(v->HighlightedIndex() == -1);

    // click: enabled item posts the command, disabled plays the error sound
    m.posted.clear(); host.sounds.clear();
    v->GZOnMouseMove(5, 30, 0);
    v->GZOnMouseUpL(5, 30, 0);
    CHECK(m.posted.size() == 1 && m.posted[0].type == 3 && m.posted[0].param1 == 0x49d993d4 && m.posted[0].param2 == 7 && m.posted[0].param3 == 101);
    CHECK(v->SelectedIndex() == 1 && host.sounds.size() == 1 && host.sounds[0] == 0x2a5c322b);
    items[2]->SetEnabled(false);
    v->GZOnMouseMove(5, 60, 0); v->GZOnMouseUpL(5, 60, 0);
    CHECK(m.posted.size() == 1 && host.sounds.back() == 0xaa62c9d5 && v->SelectedIndex() == 1);

    // port (mod "simthread"): a click is as free as what its target does with the item; on a disabled one nothing is chosen
    auto* chooser = new Chooser(&m); chooser->AddRef();
    v->SetNotificationTarget(chooser);
    const cGZMessage up{kGZMsgMouseUpL, 5, 30, 0};
    v->GZOnMouseMove(5, 30, 0); CHECK(v->InputFree(up));    // item 101
    CHECK(v->InputFree(cGZMessage{kCatalogMsgScroll, 1, 0, 0}) && v->InputFree(cGZMessage{kCatalogMsgFlashTick, 0, 0, 0}) && !v->InputFree(cGZMessage{0x77, 0, 0, 0}));   // what is posted to it
    v->GZOnMouseMove(5, 4, 0); CHECK(!v->InputFree(up));    // item 100
    v->GZOnMouseMove(5, 60, 0); CHECK(v->InputFree(up));    // item 102, disabled
    v->SetNotificationTarget(parent);
    chooser->Release();
    {   // ... and a submenu's button as free as its toolbar window takes it
        static native::DllMods mods;
        mods.submenus = true;
        native::g_dllModsHook = [] { return static_cast<const native::DllMods*>(&mods); };
        items[0]->SetItemType(submenus::kSubmenuItemType);
        auto* toolbar = new Toolbar(&m); toolbar->AddRef();
        submenus::Current().lastTarget = toolbar;
        v->GZOnMouseMove(5, 4, 0); CHECK(v->InputFree(up));
        submenus::Current().lastTarget = parent; CHECK(!v->InputFree(up));
        submenus::Current().lastTarget = nullptr;
        native::g_dllModsHook = nullptr;
        items[0]->SetItemType(7);
        toolbar->Release();
    }

    // paint: frames 0 disabled, 1 normal, 2 selected, 3 highlighted
    Target target; v->SetDraw(&target, cRZRect{10, 5, 42, 105});
    v->GZOnMouseMove(5, 4, 0);   // highlight row 0
    v->GZPaint();
    CHECK(target.blts.size() == 4);
    CHECK(target.blts[0].second.first.left == 96 && target.blts[0].second.first.right == 128 && target.blts[0].second.first.bottom == 20);
    CHECK(target.blts[0].second.second.left == 10 && target.blts[0].second.second.top == 5 && target.blts[0].second.second.right == 42 && target.blts[0].second.second.bottom == 25);
    CHECK(target.blts[1].second.first.left == 64);    // selected
    CHECK(target.blts[2].second.first.left == 0);     // disabled
    CHECK(target.blts[3].second.first.left == 32);    // normal
    CHECK(target.blts[3].second.second.top == 5 + 24 * 3);
    CHECK(target.blts[0].first == &icon);

    // flash: item 3 is lit while the countdown is odd
    CHECK(v->FlashItemByID(103, 3, 50) && v->FlashTimer().IsRunning());
    target.blts.clear();
    v->GZOnMouseExit(nullptr);
    v->GZPaint();
    CHECK(target.blts[3].second.first.left == 96);
    cGZMessage tick; tick.type = 0xaa5187a4;
    v->DoMessage(tick); CHECK(v->FlashCountdown() == 2);
    v->DoMessage(tick); v->DoMessage(tick); CHECK(v->FlashCountdown() == 0 && v->FlashTimer().IsRunning());
    v->DoMessage(tick); CHECK(!v->FlashTimer().IsRunning());
    CHECK(!v->FlashItemByID(777, 1, 10));
    CHECK(!v->FlashItemByID(0xffffffff, 5, 10) && v->FlashCountdown() == 5);
    cSC4WinCatalogView::FlashTimerCallback(v);   // posts the tick to itself
    CHECK(m.posted.back().type == 0xaa5187a4);

    // scroll message
    cGZMessage scroll; scroll.type = 0xca35e4ba; scroll.param1 = 1;
    CHECK(v->DoMessage(scroll) && v->GetScrollPosition() == 1);

    // QueryInterface
    void* p = nullptr;
    CHECK(v->QueryInterface(0x49d98264, &p) && p == static_cast<cISC4WinCatalogView*>(v));
    v->Release();
    CHECK(v->AsIGZWin() == static_cast<cIGZWin*>(static_cast<cGZWin*>(v)));

    v->SetCalloutBox(nullptr);
    CHECK(callout.refs == 1);
    cw->Release();   // the test's own reference; the view dropped its child reference
    v->Clear();
    CHECK(v->GetItemCount() == 0);
    for (auto* it : items) it->Release();   // the reference MakeItem took; AddItem took its own
    v->Shutdown();
    CHECK(fonts.font.refs == 1);
    parent->Release();
    TestShelf(m, host, fonts.font);
    CHECK(fonts.font.refs == 1);
    SetCatalogViewHost(nullptr);
    gz::SetWinFontSource(nullptr);
    if (!failures) std::printf("wincatalogview OK\n");
    return failures;
}
