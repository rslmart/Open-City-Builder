// cSC4ViewInputControlLabelTool against OpenSC4 view-input-controls.md section 4: placing (the colour / height table), snapping
// to roads and avenues, Home / End turns, Delete, the selection's alpha and the press / drag / release states.
// And its dialog with the simulation thread (platform/ToolEvents.h).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <utility>

#include "gz/Win.h"
#include "platform/ToolEvents.h"
#include "sc4/TextDecalOccupant.h"
#include "sc4/ViewInputControlLabelTool.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {

bool Near(float a, float b) { return std::fabs(a - b) < 0.001f; }

// A W N E S edge word from four side kinds (bytes).
std::uint32_t Edges(std::uint32_t w, std::uint32_t n, std::uint32_t e, std::uint32_t s) { return w | n << 8 | e << 16 | s << 24; }

struct Piece final : ILabelNetworkPiece {
    std::uint32_t flags = 0;   // network flags (type bits)
    std::uint32_t type = 0;    // network type
    std::uint32_t edges = 0;
    bool HasAllNetworkFlags(std::uint32_t f) override { return (flags & f) == f; }
    bool HasAnyNetworkFlag(std::uint32_t f) override { return (flags & f) != 0; }
    bool IsOfType(std::uint32_t t) override { return t == type; }
    std::uint32_t EdgeWord(std::uint32_t t) override { return t == type ? edges : 0; }
};

struct Host : ILabelToolHost {
    std::map<std::pair<int, int>, Piece> pieces;   // by cell
    std::map<std::pair<int, int>, bool> water;
    float hit[3] = {100.0f, 5.0f, 100.0f};
    int rotation = 0;
    cISC4TextDecalOccupant* labelAt = nullptr;
    int removed = 0, added = 0, dialogs = 0;
    bool HasRenderer() override { return true; }
    bool PickTerrain(int, int, float out[3]) override { for (int i = 0; i < 3; ++i) out[i] = hit[i]; return true; }
    int ViewRotation() override { return rotation; }
    void PositionToCell(float x, float z, int& cx, int& cz) override { cx = int(x / 16); cz = int(z / 16); }
    void CellCenter(int cx, int cz, float& x, float& z) override { x = cx * 16 + 8.0f; z = cz * 16 + 8.0f; }
    bool CellHasWater(int cx, int cz) override { return water[{cx, cz}]; }
    ILabelNetworkPiece* NetworkAtCell(int cx, int cz, std::uint32_t mask) override {
        auto it = pieces.find({cx, cz});
        return it != pieces.end() && (it->second.flags & mask) ? &it->second : nullptr;
    }
    ILabelNetworkPiece* NetworkAtPosition(const float* p, std::uint32_t mask) override {
        return NetworkAtCell(int(p[0] / 16), int(p[2] / 16), mask);
    }
    cISC4TextDecalOccupant* LabelAt(float, float) override { if (labelAt) labelAt->AddRef(); return labelAt; }
    cISC4TextDecalOccupant* CreateLabel() override { return nullptr; }
    void AddProp(cISC4Occupant*) override { ++added; }
    void RemoveProp(cISC4Occupant*) override { ++removed; }
    void ShowSignsAndLabels() override {}
    void PlaySound(std::uint32_t, std::uint32_t) override {}
    cIGZWin* View3DWindow() override { return nullptr; }
    cIGZWin* CreateWindowFromScript(std::uint32_t, std::uint32_t, cIGZWin*, std::uint32_t) override { ++dialogs; return nullptr; }
    cIGZWinMgr* WindowManager() override { return nullptr; }
};

using platform::ToolEvent;
using enum platform::ToolEventKind;
std::string g_log;   // with the city lock
const char* Where() { return platform::OnMainThread() ? "/turn " : "/step "; }

struct Mgr final : cIGZWinMgr {
    std::uint32_t answer = kLabelDialogOk;
    int RunPopup(cIGZWin*) override {
        g_log += std::string("dialog") + Where();
        CHECK(platform::OwnsCityLock() && platform::CityLockData().asking == platform::CityWorkerExists());
        return static_cast<int>(answer);
    }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    cIGZWin* GetMainWindow() override { return nullptr; }
    void AppendToPlotStrategy(cIGZWin*) override {}
    void Plot() override {}
    void PostMessageToTarget(cIGZWin*, const cGZMessage&) override {}
    void AddWindowToValidList(cIGZWin*) override {}
    void RemoveWindowFromValidList(cIGZWin*) override {}
    void CleanUpWindowReferences(cIGZWin*) override {}
    bool DestroyWindow(cIGZWin*) override { return true; }
    bool IsWindowValid(cIGZWin*) override { return true; }
    cIGZWin* GetWindowFromPoint(int, int) override { return nullptr; }
    void SetCurrentMouseWin(cIGZWin*) override {}
    cIGZWin* GZGetCapture() override { return nullptr; }
    void GZSetCapture(cIGZWin*) override {}
    void GZReleaseCapture(cIGZWin*) override {}
    cIGZCursorManager* GetCursorManager() override { return nullptr; }
    cIGZWin* GZGetFocus() override { return nullptr; }
    void GZSetFocus(cIGZWin*) override {}
    cIGZKeyboard* GetKeyboard() override { return nullptr; }
};
struct DialogHost final : Host {
    Mgr manager;
    cISC4TextDecalOccupant* CreateLabel() override { auto* label = new cSC4TextDecalOccupant(); label->AddRef(); return label; }
    void AddProp(cISC4Occupant*) override { g_log += std::string("made") + Where(); }
    void RemoveProp(cISC4Occupant*) override { g_log += std::string("removed") + Where(); }
    cIGZWinMgr* WindowManager() override { return &manager; }
    cIGZWin* CreateWindowFromScript(std::uint32_t, std::uint32_t, cIGZWin*, std::uint32_t) override {
        g_log += std::string("window") + Where();
        auto* dialog = new cGZWin(&manager);
        dialog->AddRef();
        return dialog;
    }
};
std::deque<std::function<void()>> g_held;   // with the city lock
struct Hooks final : platform::CityWorkerHooks {
    cSC4ViewInputControlLabelTool* tool = nullptr;
    int ticks = 0;
    bool CanTick() override { return true; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { ++ticks; return 0; }
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([](const ToolEvent&) { return true; }, [&](const ToolEvent& e) {
            if (e.kind == DownL) tool->OnMouseDownL(e.x, e.y, e.mods);
            else if (e.kind == UpL) tool->OnMouseUpL(e.x, e.y, e.mods);
            g_log += (e.kind == DownL ? "down" : "up") + std::to_string(e.x) + (tool->Selection() ? "+" : "-") + Where();
        });
    }
} g_hooks;

// A click that opens the dialog, and a second one behind it: made on the simulation thread, the dialog on the main thread in a turn, its answer
// before the second click.
void DialogOnSimThread() {
    platform::MarkMainThread();
    DialogHost host;
    SetLabelToolHost(&host);
    auto* tool = new cSC4ViewInputControlLabelTool();
    tool->AddRef();
    g_hooks.tool = tool;
    platform::ToolEventQueue().hold = [](const std::function<void()>& call) { g_held.push_back(call); };
    const std::string plain[2] = {[&] { g_log.clear(); tool->OnMouseDownL(1, 1, 0); const bool kept = tool->Selection(); tool->SetSelection(nullptr); return g_log + (kept ? "+" : "-"); }(),
                                  [&] { g_log.clear(); host.manager.answer = kLabelDialogCancel; tool->OnMouseDownL(1, 1, 0); return g_log + (tool->Selection() ? "+" : "-"); }()};
    CHECK(plain[0] == "made/turn window/turn dialog/turn +" && plain[1] == "made/turn window/turn dialog/turn removed/turn -");
    platform::CityStartWorker(platform::SimThreadMode::Normal, &g_hooks);
    const auto until = [](auto&& done) {   // the main thread's frames: free, then a turn
        for (const double limit = platform::PerfNowMs() + 5000; platform::PerfNowMs() < limit;) {
            { const platform::CityReleaseWindow free; std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
            if (done()) return true;
        }
        return false;
    };
    for (const std::uint32_t answer : {kLabelDialogOk, kLabelDialogCancel}) {
        g_log.clear();
        host.manager.answer = answer;
        platform::ToolEventQueue().Push({DownL, 1, 1});
        platform::ToolEventQueue().Push({UpL, 2, 1});
        platform::ToolEventQueue().Push({DownL, 3, 1});
        CHECK(until([] { return !g_held.empty(); }));
        const int ticks = g_hooks.ticks;
        { const platform::CityReleaseWindow free; std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
        CHECK(g_log == "made/step down1-/step " && g_hooks.ticks == ticks);   // it stands, and the second click waits
        CHECK(platform::ToolEventQueue().HurriesTurn());   // nothing else asks for the turn that shows it
        g_held.front()();
        g_held.pop_front();
        CHECK(g_log == "made/step down1-/step window/turn dialog/turn " && !platform::ToolEventQueue().HurriesTurn());
        CHECK(until([] { return !g_held.empty(); }));
        const std::string first = "made/step down1-/step window/turn dialog/turn ";
        CHECK(g_log == first + (answer == kLabelDialogOk ? "up2+/step made/step down3+/step " : "removed/step up2-/step made/step down3-/step "));
        g_held.front()();
        g_held.pop_front();
        CHECK(until([&] { return g_hooks.ticks > ticks && platform::ToolEventQueue().Empty(); }));
        tool->SetSelection(nullptr);
    }
    // The view goes while one is asked for: no window, no answer.
    g_log.clear();
    platform::ToolEventQueue().Push({DownL, 1, 1});
    CHECK(until([] { return !g_held.empty(); }));
    platform::ToolEventQueue().Drop();
    g_held.front()();
    g_held.clear();
    const int ticks = g_hooks.ticks;
    CHECK(until([&] { return g_hooks.ticks > ticks; }) && g_log == "made/step down1-/step ");
    platform::CityShutdownRelease();
    tool->Release();
}

}  // namespace

int main() {
    Host host;
    SetLabelToolHost(&host);
    auto* tool = new cSC4ViewInputControlLabelTool();
    tool->AddRef();
    auto* label = new cSC4TextDecalOccupant();
    cISC4TextDecalOccupant* view = label;
    view->AddRef();

    auto place = [&](float x, float z) {
        float p[3] = {x, 5.0f, z};
        tool->UpdateTextDecal(p, view);
        return std::make_pair(p[0], p[2]);
    };

    // ---- the colour / height table (4.3)
    place(100, 100);   // no network: green, height 2, the tool's orientation (1), the position kept
    CHECK(Near(label->Color()[0], 0.5f) && Near(label->Color()[1], 1.0f) && Near(label->Color()[2], 0.5f));
    CHECK(Near(label->TextHeight(), 2.0f) && label->Orientation() == 1);
    CHECK(Near(label->PositionX(), 100) && Near(label->PositionZ(), 100));
    host.water[{6, 6}] = true;
    place(100, 100);   // water: blue
    CHECK(Near(label->Color()[0], 0.5f) && Near(label->Color()[1], 0.5f) && Near(label->Color()[2], 1.0f));
    host.water.clear();

    // ---- roads (4.4): a street (type 3) running W-E through the cell: centre, orientation 1, height 0.64
    Piece& street = host.pieces[{6, 6}];
    street.flags = 1u << 3;
    street.type = 3;
    street.edges = Edges(2, 0, 2, 0);
    auto at = place(100, 100);
    CHECK(Near(label->Color()[0], 1.0f) && Near(label->Color()[1], 0.902f) && Near(label->Color()[2], 0.0f));
    CHECK(Near(label->TextHeight(), 0.64f));
    CHECK(Near(at.first, 104) && Near(at.second, 104) && label->Orientation() == 1);
    // a road (type 0, flag bit 0): height 0.8; N-S: orientation 0
    street.flags = 1u;
    street.type = 0;
    street.edges = Edges(0, 2, 0, 2);
    place(100, 100);
    CHECK(Near(label->TextHeight(), 0.8f) && label->Orientation() == 0);
    // one side only: N -> 0, W -> 1
    street.edges = Edges(0, 2, 0, 0);
    place(100, 100);
    CHECK(label->Orientation() == 0);
    street.edges = Edges(2, 0, 0, 0);
    place(100, 100);
    CHECK(label->Orientation() == 1);
    // the diagonal bends: W + N (N diagonal) -> 2 at (-4, -4); E + S (S diagonal) -> 2 at (4, 4);
    // W + S (S diagonal) -> 3 at (-4, 4); N + E (E diagonal) -> 3 at (4, -4)
    street.edges = Edges(2, 1, 0, 0);
    at = place(100, 100);
    CHECK(label->Orientation() == 2 && Near(at.first, 100) && Near(at.second, 100));
    street.edges = Edges(0, 0, 2, 3);
    at = place(100, 100);
    CHECK(label->Orientation() == 2 && Near(at.first, 108) && Near(at.second, 108));
    street.edges = Edges(2, 0, 0, 1);
    at = place(100, 100);
    CHECK(label->Orientation() == 3 && Near(at.first, 100) && Near(at.second, 108));
    street.edges = Edges(0, 2, 3, 0);
    at = place(100, 100);
    CHECK(label->Orientation() == 3 && Near(at.first, 108) && Near(at.second, 100));
    // rail wins over the other types for the edge word (type 1)
    street.flags = 1u << 1;
    street.type = 1;
    street.edges = Edges(0, 2, 0, 2);
    place(100, 100);
    CHECK(label->Orientation() == 0 && Near(label->TextHeight(), 0.8f));

    // ---- avenues (4.4): height 2, avenue edge word (type 6, 2 bits a side, bit 2 = inner)
    Piece& avenue = host.pieces[{6, 6}];
    avenue.flags = 1u << 6;
    avenue.type = 6;
    avenue.edges = Edges(2 | 4, 0, 2, 0);   // W-E, the inner side W: 8 m west of the centre, orientation 1
    at = place(100, 100);
    CHECK(Near(label->TextHeight(), 2.0f) && label->Orientation() == 1 && Near(at.first, 96) && Near(at.second, 104));
    avenue.edges = Edges(0, 2, 0, 2 | 4);   // N-S, inner S: 8 m south, orientation 0
    at = place(100, 100);
    CHECK(label->Orientation() == 0 && Near(at.first, 104) && Near(at.second, 112));
    avenue.edges = Edges(1, 1, 1, 1);       // four diagonal sides, W kind 1: orientation 2, no offset
    at = place(100, 100);
    CHECK(label->Orientation() == 2 && Near(at.first, 104) && Near(at.second, 104));
    avenue.edges = Edges(3, 0, 3, 0);       // diagonals only, W kind 3: orientation 3 at (-8, 8)
    at = place(100, 100);
    CHECK(label->Orientation() == 3 && Near(at.first, 96) && Near(at.second, 112));
    avenue.edges = Edges(2, 1, 1, 2);       // two diagonal of four, W orthogonal, S orthogonal: 2 at (-8, 8)
    at = place(100, 100);
    CHECK(label->Orientation() == 2 && Near(at.first, 96) && Near(at.second, 112));
    host.pieces.clear();

    // ---- Home / End turn the tool's orientation (Home 0 -> 3 -> 1 -> 2 -> 0) and re-place the selection
    tool->SetSelection(view);
    CHECK(Near(label->Alpha(), 0.7f));
    CHECK(tool->Orientation() == 1);
    CHECK(!tool->OnKeyDown(0x24, 0));   // Home: 1 -> 2
    CHECK(tool->Orientation() == 2 && label->Orientation() == 2);
    CHECK(!tool->OnKeyDown(0x23, 0));   // End: 2 -> 1
    CHECK(tool->Orientation() == 1);
    tool->OnKeyDown(0x23, 0);           // End: 1 -> 3
    CHECK(tool->Orientation() == 3);

    // ---- press on a label grabs it; moving drags it (dynamic); release ends the drag
    host.labelAt = view;
    host.hit[0] = 150.0f;
    host.hit[2] = 160.0f;
    CHECK(tool->OnMouseDownL(10, 10, 0));
    CHECK(tool->GetState() == cSC4ViewInputControlLabelTool::kPressed && tool->Selection() == view);
    tool->OnMouseMove(12, 12, 0);
    CHECK(tool->GetState() == cSC4ViewInputControlLabelTool::kDragging && label->Dynamic());
    CHECK(Near(label->PositionX(), 150) && Near(label->PositionZ(), 160));   // the raw hit (the press offset is unused)
    tool->OnMouseUpL(12, 12, 0);
    CHECK(tool->GetState() == cSC4ViewInputControlLabelTool::kIdle && !label->Dynamic());

    // ---- Delete while idle removes the selection without touching its alpha
    CHECK(tool->TakesKeyOnSimThread(0x2e, 0) && !tool->TakesKeyOnSimThread(0x24, 0));   // Home also goes on to the windows
    CHECK(tool->OnKeyDown(0x2e, 0));
    CHECK(!tool->TakesKeyOnSimThread(0x2e, 0));
    CHECK(host.removed == 1 && tool->Selection() == nullptr);
    CHECK(Near(label->Alpha(), 0.7f));

    // ---- hovering selects the label under the cursor (0.7) and leaving it puts it back (0.5)
    tool->OnMouseMove(5, 5, 0);
    CHECK(tool->Selection() == view && Near(label->Alpha(), 0.7f));
    host.labelAt = nullptr;
    tool->OnMouseMove(6, 6, 0);
    CHECK(tool->Selection() == nullptr && Near(label->Alpha(), 0.5f));

    tool->Release();
    view->Release();
    DialogOnSimThread();
    SetLabelToolHost(nullptr);
    if (failures == 0) std::printf("sc4_viewinputcontrol_labeltool: all passed\n");
    return failures == 0 ? 0 : 1;
}
