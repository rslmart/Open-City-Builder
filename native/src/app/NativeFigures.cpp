// The "Figures" panel (ours). A child of the city view that does not stop the city; a timer of the main thread's brings it up to date
// ten times a second and writes a line only when its text changed. A button swaps the chosen lines for all figures with a tick each.
#include "app/NativeFigures.h"
#include "app/NativePanel.h"
#include "app/UiScriptText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "gz/LowBar.h"
#include "gz/WinBtn.h"
#include "gz/WinMgrBase.h"
#include "rz/cRZCallbackTimer.h"

namespace native {
namespace {

constexpr int kPad = 20, kTop = 36, kRow = 20, kButtonWidth = 100, kButtonHeight = 30;
constexpr int kListHeight = kTop + kFigureCount * kRow + 4 + kButtonHeight + 14;

// The game's names of the demands ("Low Wealth Residential (R-§)"), in the list's order.
struct DemandName { std::uint32_t demand, text; };
constexpr DemandName kDemandNames[] = {{0x1010, 0xcc05b999}, {0x1020, 0xcc05b99a}, {0x1030, 0xcc05b99b}, {0x3110, 0xcc05b99c},
                                       {0x3120, 0xcc05b99d}, {0x3130, 0xcc05b99e}, {0x3320, 0xcc05b99f}, {0x3330, 0xcc05b9a0},
                                       {0x4200, 0xcc05b9a2}, {0x4300, 0xcc05b9a3}, {0x4400, 0xcc05b9a4}};
static_assert(std::size(kDemandNames) == std::size(kShownDemands));
// The frame: a border and a body and nothing else, in thirds (the game's Exit to Region questions have it). The chooser's own has its
// list box and ferry drawn into the picture at a fixed height.
constexpr const char* kFrameImage = "{46a006b0,144161e4}";
constexpr std::uint32_t kTextGroup = 0x6a231eaa, kDemandTextGroup = 0x6a3ff01c;
constexpr std::uint32_t kDateText = 0xea946efc, kPeopleText = 0x8a8b9b26, kMoneyText = 0x6a551dfc, kRatingText = 0x6a551c4d;

// A figure's name; `brief` as the panel writes it: a demand by what its name has in brackets.
std::string FigureName(FiguresHost& host, int figure, bool brief) {
    if (figure == 0) {   // "Date:  %s"
        std::string text = host.Text(kTextGroup, kDateText);
        text.resize(std::min(text.find("%s"), text.size()));
        while (text.ends_with(' ') || text.ends_with(':')) text.pop_back();
        return text;
    }
    if (figure < 4) return host.Text(kTextGroup, figure == 1 ? kPeopleText : figure == 2 ? kMoneyText : kRatingText);
    const bool work = figure >= kFirstWorkFigure;   // the wealth in the words of the residents' demand: "Out of work (R-$)"
    const std::string name = host.Text(kDemandTextGroup, kDemandNames[work ? figure - kFirstWorkFigure : figure - 4].text);
    const std::size_t open = name.rfind('('), close = name.rfind(')');
    const std::string wealth = open != std::string::npos && close != std::string::npos && close > open ? name.substr(open + 1, close - open - 1) : name;
    if (work) return "Out of work (" + wealth + ")";
    return brief ? wealth : name;
}

std::string FigureText(FiguresHost& host, int figure, const CityFigures& now) {
    switch (figure) {
        case 0: return now.simulator ? host.Date(now.day, now.month, sc4::cSC4View3DWin::ClockYear(now.year, now.startYear)) : std::string();
        case 1: return host.Number(now.population);
        case 2: return host.Money(now.funds);
        case 3: return host.Number(now.mayorRating);
        default: {
            if (figure >= kFirstWorkFigure) {
                const int percent = now.outOfWork[figure - kFirstWorkFigure];
                return percent < 0 ? std::string("-") : host.Number(percent) + " %";
            }
            const auto* const at = std::find(std::begin(kShownDemands), std::end(kShownDemands), kDemandNames[figure - 4].demand);
            return host.Number(std::llround(now.demands[at - std::begin(kShownDemands)].value));
        }
    }
}

class FiguresProc final : public PanelProc {
public:
    FiguresProc(sc4::cSC4View3DWin& view, cIGZWin& window, FiguresHost& host)
        : PanelProc(window), view_(view), host_(host), choice_(ParseFigures(host.LoadSettings())) {
        timer_.SetCallbackFunction([](void* proc) { static_cast<FiguresProc*>(proc)->Tick(); }, this);
    }

    void Start() {
        Layout();
        timer_.StartPeriodic(100, nullptr);
    }

    bool DoWinProcMessage(cIGZWin*, cGZMessage& m) override {   // the frame's own: the panel's window alone has this procedure
        const int x = static_cast<std::int16_t>(m.param1), y = static_cast<std::int16_t>(m.param2);
        switch (m.type) {
            case kGZMsgCommand:
                if (m.param1 != gz::kBtnCmdActivated) return false;
                if (m.param2 == kFiguresButton) {
                    list_ = !list_;
                    Layout();
                } else if (m.param2 >= kFigureTick && m.param2 < kFigureTick + kFigureCount) {
                    const std::uint32_t bit = 1u << (m.param2 - kFigureTick);
                    auto* const box = As<gz::cIGZWinBtn>(static_cast<std::uint32_t>(m.param2), gz::kGZIID_cIGZWinBtn);
                    if (box) choice_.ticks = box->IsOn() ? choice_.ticks | bit : choice_.ticks & ~bit;
                    Save();
                }
                return true;
            // the frame, and the texts that leave the mouse to it, drag the panel
            case kGZMsgMouseDownL:
                dragging_ = true, grabX_ = x, grabY_ = y;
                window_.GetWindowManager()->GZSetCapture(&window_);
                return true;
            case kGZMsgMouseMove:
                if (!dragging_) return false;
                choice_.x = std::clamp(window_.GetL() + x - grabX_, 0, Room(true));
                choice_.y = std::clamp(window_.GetT() + y - grabY_, 0, Room(false));
                Place();
                return true;
            case kGZMsgMouseUpL:
                if (!dragging_) return false;
                dragging_ = false;
                window_.GetWindowManager()->GZReleaseCapture(&window_);
                Save();
                return true;
            case kGZMsgCaptureChanged: dragging_ = dragging_ && reinterpret_cast<cIGZWin*>(m.param2) == &window_; return false;
            default: return false;
        }
    }

private:
    int Room(bool across) const {   // the furthest it may stand
        cIGZWin* const view = view_.AsIGZWin();
        return std::max(0, across ? view->GetW() - width_ : view->GetH() - gz::g_lowBarShown - height_);
    }
    // Where the player put it, or as near to there as the view has room for.
    void Place() {
        cIGZWin* const mission = gz::g_lowBar ? view_.AsIGZWin()->GetChildWindowFromID(sc4::kMissionPanelId) : nullptr;   // a drive's, in the same corner
        const int x = std::clamp(choice_.x < 0 ? (mission ? mission->GetL() - width_ : Room(true)) - 8 : choice_.x, 0, Room(true));
        const int y = std::clamp(choice_.y < 0 ? 60 : choice_.y, 0, Room(false));
        if (x == window_.GetL() && y == window_.GetT() && width_ == window_.GetW() && height_ == window_.GetH()) return;
        view_.AsIGZWin()->InvalidateSelfAndParents();   // where it was
        window_.SetArea(x, y, x + width_, y + height_);
        window_.InvalidateSelfAndParents();
    }
    void Save() { host_.SaveSettings(FormatFigures(choice_)); }

    void Put(std::uint32_t id, bool show, int l, int t, int r, int b) {
        Show(id, show);
        if (cIGZWin* const child = Child(id); child && show) child->SetArea(l, t, r, b);
    }
    // Either the ticked figures, name and number, or all of them with their ticks.
    void Layout() {
        width_ = list_ ? kFiguresListWidth : kFiguresWidth;
        int row = kTop;
        for (int i = 0; i < kFigureCount; ++i) {
            const bool there = work_ || i < kFirstWorkFigure;   // "Out of work" with the mod "realistic" only
            const bool ticked = there && (choice_.ticks >> i & 1) != 0, shown = there && (list_ || ticked);
            Put(kFigureTick + i, there && list_, kPad, row + 2, kPad + 16, row + 18);
            Put(kFigureName + i, shown, list_ ? kPad + 24 : kPad, row, width_ - kPad, row + kRow);
            Put(kFigureValue + i, !list_ && ticked, kPad, row, width_ - kPad, row + kRow);
            if (auto* box = As<gz::cIGZWinBtn>(kFigureTick + i, gz::kGZIID_cIGZWinBtn)) ticked ? box->ToggleOn() : box->ToggleOff();
            if (shown) Say(kFigureName + i, Caption(i), Ink());
            if (shown) row += kRow;
        }
        height_ = row + 4 + kButtonHeight + 14;
        Put(kFiguresButton, true, width_ - kPad - kButtonWidth, row + 4, width_ - kPad, row + 4 + kButtonHeight);
        if (cIGZWin* const button = Child(kFiguresButton)) button->SetCaption(cRZString(list_ ? "Back" : "Choose"));
        Tick();
        window_.InvalidateSelfAndParents();
    }
    std::string Caption(int figure) const { return uiscript::Spaced(FigureName(host_, figure, !list_)); }
    std::uint32_t Ink() const { return window_.MakeFillColor(63, 73, 103); }

    void Tick() {
        const CityFigures now = host_.Shown();
        if (const bool work = now.outOfWork[0] != -2; work != work_) {
            work_ = work;
            return Layout();   // which comes here again
        }
        if (now.established != window_.IsVisible()) {
            now.established ? window_.ShowWindow() : window_.HideWindow();
            window_.InvalidateSelfAndParents();
        }
        Place();   // the view may have become smaller
        if (list_) return;
        for (int i = 0; i < kFigureCount; ++i) {
            if (!(choice_.ticks >> i & 1) || (i >= kFirstWorkFigure && !work_)) continue;
            std::string text = FigureText(host_, i, now);
            const std::uint32_t color = i == 2 && now.funds < 0 ? window_.MakeFillColor(0x77, 0, 0) : Ink();
            if (text == written_[i] && color == colors_[i]) continue;
            Say(kFigureValue + i, text, color);
            written_[i] = std::move(text), colors_[i] = color;
        }
    }

    sc4::cSC4View3DWin& view_;
    FiguresHost& host_;
    FiguresChoice choice_;
    cRZCallbackTimer timer_;
    bool list_ = false, dragging_ = false, work_ = false;
    int width_ = kFiguresWidth, height_ = 0, grabX_ = 0, grabY_ = 0;
    std::string written_[kFigureCount];   // the numbers as the lines have them
    std::uint32_t colors_[kFigureCount] = {};
};

void Open(sc4::cSC4View3DWin& view, FiguresHost& host) {
    cIGZWin* const window = host.NewWindow(view);
    if (!window) return;
    auto* const proc = new FiguresProc(view, *window, host);
    proc->AddRef();
    SetPanelProc(window, proc);
    for (std::uint32_t id = kFigureTick; id < kFigureTick + kFigureCount; ++id)
        if (cIGZWin* box = window->GetChildWindowFromIDRecursive(id)) box->SetNotificationTarget(window);
    if (cIGZWin* button = window->GetChildWindowFromIDRecursive(kFiguresButton)) button->SetNotificationTarget(window);
    proc->Start();
    proc->Release();
    window->Release();
}

}  // namespace

cIGZWin* FiguresHost::NewWindow(sc4::cSC4View3DWin& view) { return NewPanelWindow(view, kFiguresScript, kFiguresWindow); }

// A build from before the "Out of work" lines reads at most seven ticks: once one of those is unticked, it drops the whole saved line.
FiguresChoice ParseFigures(const std::string& line) {
    FiguresChoice choice;
    int open = 0, x = 0, y = 0, used = 0;
    unsigned ticks = 0;
    if (std::sscanf(line.c_str(), "%d %d %d %x%n", &open, &x, &y, &ticks, &used) != 4 || static_cast<std::size_t>(used) != line.size() ||
        (open != 0 && open != 1) || ticks >= 1u << kFigureCount)
        return choice;
    return {open == 1, x, y, ticks ^ kWorkTicks};
}

std::string FormatFigures(const FiguresChoice& choice) {
    char line[64];
    std::snprintf(line, sizeof line, "%d %d %d %x", choice.open ? 1 : 0, choice.x, choice.y, choice.ticks ^ kWorkTicks);
    return line;
}

bool FiguresScript(const std::string& chooser, const std::string& options, std::string& out) {
    using namespace uiscript;
    const std::vector<std::string> from = Lines(chooser), other = Lines(options);
    std::vector<std::string> lines = PanelLines(from, kFiguresWindow, "Figures", kFiguresListWidth, kListHeight);
    const std::string word = Model(other, "caption=\"Expanded Tooltips\""), box = Model(other, "id=0x4a7f19f6"),
                      button = Model(from, "id=0x00002000");
    if (lines.empty() || word.empty() || box.empty() || button.empty()) return false;
    // the panel moves itself (within the picture), and nothing in it takes the keyboard
    lines.front() = SetKey(SetKey(SetKey(lines.front(), "moveable", "no"), "winflag_moveable", "no"), "image", kFrameImage);
    const auto put = [&lines](const std::string& line, std::uint32_t id, bool mouse) {
        lines.push_back(Control(SetKey(line, "winflag_acceptfocus", "no"), id, 0, 0, 16, 16, mouse));
    };
    lines.front() = SetKey(lines.front(), "winflag_acceptfocus", "no");
    const std::string text = SetKey(SetKey(word, "caption", "\"\""), "wrapped", "no");
    for (int i = 0; i < kFigureCount; ++i) {
        put(text, kFigureName + i, false);
        put(SetKey(text, "align", "righttop"), kFigureValue + i, false);
        put(box, kFigureTick + i, true);
    }
    put(button, kFiguresButton, true);
    lines.push_back("</CHILDREN>");
    out = "# Generated by UI editor\n" + Join(lines);
    return true;
}

void ToggleFigures(sc4::cSC4View3DWin& view, FiguresHost& host) {
    if (!host.Shown().established) return;
    FiguresChoice choice = ParseFigures(host.LoadSettings());
    cIGZWin* const window = view.AsIGZWin()->GetChildWindowFromID(kFiguresWindow);
    choice.open = !window;
    host.SaveSettings(FormatFigures(choice));
    if (!window) return Open(view, host);
    view.AsIGZWin()->ChildDelete(window);
}

void RestoreFigures(sc4::cSC4View3DWin& view, FiguresHost& host) {
    if (ParseFigures(host.LoadSettings()).open && !view.AsIGZWin()->GetChildWindowFromID(kFiguresWindow)) Open(view, host);
}

}  // namespace native
