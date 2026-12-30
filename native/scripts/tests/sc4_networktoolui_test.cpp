// cSC4NetworkToolUI::DoWinProcMessage (Windows 0x00647000): commands are handled only from the button and slider senders. And the drag of
// its input control with the simulation thread (built-in mod "simthread"): what that thread does, what waits for a turn.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <utility>

#include "app/NativeZoneTool.h"
#include "city_owner.h"
#include "gz/Win.h"
#include "gz/WinInterfaces.h"
#include "gz/WinSlider.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/NetworkToolUI.h"
#include "sc4/ResourceAsFile.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ViewInputControlNetworkTool.h"

// The link set's resource seams (the bridge type loader), unused here.
namespace SL {
cIGZPersistResourceManager* spRM = nullptr;
}
namespace sc4 {
bool SC4GetResourceAsFile(const cGZPersistResourceKey&, cIGZFile** out, bool) {
    *out = nullptr;
    return false;
}
}  // namespace sc4

// A tool whose dragged cells the test sets.
struct DragTool final : sc4::cSC4NetworkTool {
    DragTool() : sc4::cSC4NetworkTool(0) {}
    std::vector<sc4::SC4PointU> dragged;
    void GetDraggedCells(std::vector<sc4::SC4PointU>& out) override { out = dragged; }
};

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
using platform::ToolEvent;
using enum platform::ToolEventKind;

struct Mgr final : cIGZWinMgr {
    cIGZWin* captured = nullptr;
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
    bool DestroyWindow(cIGZWin* window) override {
        if (cIGZWin* parent = window->GetParentWin()) parent->ChildRemove(window);   // a parent that goes empties its list by this
        return true;
    }
    bool IsWindowValid(cIGZWin*) override { return true; }
    cIGZWin* GetWindowFromPoint(int, int) override { return nullptr; }
    void SetCurrentMouseWin(cIGZWin*) override {}
    cIGZWin* GZGetCapture() override { return captured; }
    void GZSetCapture(cIGZWin* window) override { captured = window; }
    void GZReleaseCapture(cIGZWin*) override { captured = nullptr; }
    cIGZCursorManager* GetCursorManager() override { return nullptr; }
    cIGZWin* GZGetFocus() override { return nullptr; }
    void GZSetFocus(cIGZWin*) override {}
    cIGZKeyboard* GetKeyboard() override { return nullptr; }
};
struct InputHost final : sc4::IViewInputHost {
    Mgr manager;
    sc4::IViewInputView* View3D() override { return nullptr; }
    cIGZWinMgr* WindowManager() override { return &manager; }
    void PlaySound(int, std::uint32_t) override {}
} g_input;

// The tool's own UI: what it hears, on which thread, with the mouse captured or not.
struct FakeUi final : sc4::cISC4NetworkToolUI {
    std::string log;   // with the city lock
    sc4::cSC4ViewInputControl* control = nullptr;
    bool active = false;
    bool Hear(const char* what) {
        log += std::string(what) + (platform::OnMainThread() ? "/turn" : "/step") + (control->AmCapturing() ? "+ " : " ");
        return true;
    }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Shutdown() override { return true; }
    std::uint32_t ViewInputControlId() override { return 1; }
    std::uint32_t CursorId() override { return 0; }
    void PenWidth(int& x, int& z) override { x = z = 1; }
    void EnterUI() override {}
    void LeaveUI() override {}
    bool OnMouseDownL(int, int, std::uint32_t) override { return Hear("down"); }
    bool OnMouseUpL(int, int, std::uint32_t) override { return Hear("up"); }
    bool OnMouseMove(int, int, std::uint32_t) override { return Hear("move"); }
    void CancelInput() override {}
    bool IsActive() override { return active; }
    std::uint32_t DirectionalCursorBase() override { return 0; }
    int LastDragDirection() override { return -1; }
    void AttachToView(sc4::cISC4View3DWin*) override {}
} g_ui;
struct UiTool final : sc4::cSC4NetworkTool {
    UiTool() : sc4::cSC4NetworkTool(0) {}
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool GetUITool(sc4::cISC4NetworkToolUI** out) override { *out = &g_ui; return true; }
};
struct ControlHost final : sc4::INetworkInputToolHost {
    sc4::cISC4View3DWin* view = nullptr;
    sc4::cISC4View3DWin* View() override { return view; }
    sc4::cISC4NetworkTool* CreateNetworkTool(std::uint32_t) override { auto* tool = new UiTool(); tool->AddRef(); return tool; }
    cIGZMessageServer2* MessageServer() override { return nullptr; }
    float CellSize() override { return 16.0f; }
    sc4::INetworkInputToolTerrainView* TerrainView() override { return nullptr; }
    int ViewRotation() override { return 0; }
} g_controlHost;
struct Hooks final : platform::CityWorkerHooks {
    sc4::cSC4ViewInputControl* tool = nullptr;
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    std::atomic<bool> stepping{false};   // the tools' ticks of a step (app/NativeSimThread.cpp), and how many were made
    std::atomic<int> steps{0};
    void Step() override {
        if (!stepping) return;
        native::PumpStepTicks(16);
        ++steps;
    }
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([&](const ToolEvent& e) {
            if (e.kind == Call) e.call();
            else if (e.kind == Move) tool->OnMouseMove(e.x, e.y, e.mods);
            else if (e.kind == DownL) tool->OnMouseDownL(e.x, e.y, e.mods);
            else tool->OnMouseUpL(e.x, e.y, e.mods);
        });
    }
} g_hooks;

// The main thread's frames until the events are handled: free, then with the city, where it shows what is asked.
bool Finish(std::initializer_list<ToolEvent> events) {
    for (const ToolEvent& e : events) platform::ToolEventQueue().Push(e);
    for (const double limit = platform::PerfNowMs() + 5000; platform::PerfNowMs() < limit;) {
        {
            const WithoutCity free;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (platform::ToolEventQueue().Empty() && !platform::CityLockData().asking) return true;
        if (platform::CityLockData().asking) platform::ToolEventQueue().ShowAsked();
    }
    return false;
}

// The tool's own UI (cSC4NetworkToolUI): a drag to the city's edge whose release asks about the neighbour, then about an intersection.
std::string g_calls, g_windows;   // what is done, and which of it on the main thread
void Note(const std::string& what) {
    g_calls += what + " ";
    if (platform::OnMainThread()) g_windows += what + " ";
}
struct AskTool : sc4::cSC4NetworkTool {
    AskTool() : sc4::cSC4NetworkTool(0) {}
    bool potential = false;
    void Reset() override { Note("reset"); }
    void ForceReload() override {}
    bool diagonals = true;
    bool DrawNetworkLine(sc4::SC4PointU&, sc4::SC4PointU&, bool allow, std::uint32_t) override { diagonals = allow; return true; }
    void PlaceAllSegments(bool place, bool allow, bool connect, std::uint32_t) override { Note(std::string(place ? "place" : "try") + (connect ? "+" : "")); potential = place; diagonals = allow; }
    bool GetFailureState() override { return false; }
    void GetFailureReasonString(cIGZString&) override {}
    int GetCostOfSolution() override { return 40; }
    bool GetPossibleBridges(std::vector<int>&) override { return false; }
    bool GetPossibleNeighborConnection(sc4::NeighborConnectionInfo& info) override { info.x = 9; return true; }
    bool HasPotentialIntersections() const override { return potential; }
    void QueryUserForPotentialIntersections() override { Note("intersection"); potential = false; }
    void ClearCellPreviews() override {}
    void ClearOccupantHighlights() override {}
};
struct UiHost : sc4::INetworkToolUIHost {
    bool answer = true;
    std::uint32_t sound = 0;
    void PlaySound(std::uint32_t id) override { sound = id; }
    void StartTick(cIGZMessageTarget2*) override {}
    void StopTick(cIGZMessageTarget2*) override {}
    void EnterToolView(std::uint32_t) override {}
    void LeaveToolView(std::uint32_t) override {}
    bool SetCellCursorAutoUpdate(bool) override { return true; }
    void ClearTerrainHighlight() override {}
    void BeginNetworkDrag() override { Note("begin"); }
    void EndNetworkDrag() override { Note("end"); }
    std::int64_t Funds() override { return 1000; }
    bool SpendFunds(std::uint32_t cost) override { Note("spend" + std::to_string(cost)); return true; }
    float CellSize() override { return 16.0f; }
    int CellCountX() override { return 64; }
    int CellCountZ() override { return 64; }
    float SeaLevel() override { return 0; }
    int ZoomLevel() override { return 0; }
    bool IntersectViewportWithPlane(int, int, float, float*) override { return false; }
    bool ConfirmNeighborConnection(const sc4::NeighborConnectionInfo& info) override { Note("neighbour" + std::to_string(info.x)); return answer; }
    void FlushInputMessageQueue() override {}
} g_uiHost;
struct View final : sc4::cISC4View3DWin {
    cIGZWin* window = nullptr;
    cIGZWin* AsIGZWin() override { return window; }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool PickTerrain(int x, int y, float* out, bool) override { out[0] = float(x) * 16; out[1] = 0; out[2] = float(y) * 16; return true; }
    std::string text = "none";   // at the pointer
    void SetCursorText(std::uint32_t, std::uint32_t, const cIGZString*, const cIGZString* line, int icon) override { text = line->Data() + std::string(icon ? "!" : ""); }
    void ClearCursorText(std::uint32_t) override { text = "none"; }
} g_uiView;
struct UiControl final : sc4::cSC4ViewInputControl {   // hands its UI the events
    sc4::cSC4NetworkToolUI* ui = nullptr;
    bool OnMouseDownL(int x, int y, std::uint32_t mods) override { return ui->OnMouseDownL(x, y, mods); }
    bool OnMouseUpL(int x, int y, std::uint32_t mods) override { return ui->OnMouseUpL(x, y, mods); }
    bool OnMouseMove(int x, int y, std::uint32_t mods) override { return ui->OnMouseMove(x, y, mods); }
};
void ReleaseAsks() {
    sc4::SetNetworkToolUIHost(&g_uiHost);
    auto* tool = new AskTool();
    tool->AddRef();
    auto* ui = new sc4::cSC4NetworkToolUI();
    ui->AddRef();
    ui->Init(tool, 0);
    ui->AttachToView(&g_uiView);
    auto* control = new UiControl();
    control->AddRef();
    control->ui = ui;
    sc4::cSC4ViewInputControl* before = std::exchange(g_hooks.tool, control);
    for (const bool answer : {true, false}) {
        g_uiHost.answer = answer;
        g_calls.clear();
        ui->OnMouseDownL(1, 1, 0);   // as without the thread
        ui->OnMouseMove(9, 1, 0);
        ui->OnMouseUpL(9, 1, 0);
        ui->OnMouseDownL(3, 3, 0);
        ui->AbortPlacement();
        const std::string plain = std::exchange(g_calls, "");
        CHECK(plain.find(answer ? "neighbour9 reset place+ intersection reset end begin" : "neighbour9 reset place intersection reset end begin") != std::string::npos);
        g_windows.clear();
        CHECK(Finish({{DownL, 1, 1, 0x10}, {Move, 9, 1, 0x10}, {UpL, 9, 1}, {DownL, 3, 3, 0x10}}));   // the second press waits for both answers
        CHECK(g_windows == "neighbour9 intersection ");
        ui->AbortPlacement();
        CHECK(g_calls == plain);
    }
    g_hooks.tool = before;
    control->Release();
    ui->Shutdown();
    ui->Release();
    tool->Release();
    sc4::SetNetworkToolUIHost(nullptr);
}

// The release of a tunnel drag (mod "roadtunnels"): solved again and compared, built, and charged only when the pair stands.
void TunnelRelease() {
    struct Tool final : AskTool {
        sc4::tTunnelQuote quote{1, 2, 100.0f, 100.0f, 40};
        bool stands = true;
        bool TunnelDrag() const override { return true; }
        bool TunnelQuote(sc4::tTunnelQuote& out) override { out = quote; return true; }
        bool TunnelStands(const sc4::tTunnelQuote&) override { return stands; }
    };
    sc4::SetNetworkToolUIHost(&g_uiHost);
    auto* tool = new Tool();
    tool->AddRef();
    auto* ui = new sc4::cSC4NetworkToolUI();
    ui->AddRef();
    ui->Init(tool, 0);
    ui->AttachToView(&g_uiView);
    const auto release = [&](const std::function<void()>& after) {   // press, drag, what changes before the button goes up
        tool->quote = {1, 2, 100.0f, 100.0f, 40};
        tool->stands = true;
        ui->OnMouseDownL(1, 1, 0);
        ui->OnMouseMove(9, 1, 0);
        after();
        g_calls.clear();
        ui->OnMouseUpL(9, 1, 0);
        return std::exchange(g_calls, "");
    };
    CHECK(release([] {}) == "reset try reset place spend40 reset end ");
    CHECK(release([&] { tool->quote.cost = 41; }) == "reset try reset end ");            // not what was shown
    CHECK(release([&] { tool->quote.end = 3; }) == "reset try reset end ");
    CHECK(release([&] { tool->stands = false; }) == "reset try reset place reset end ");   // no pair: no charge
    const auto dear = [&] {   // more than the city has
        tool->quote.cost = 2000;
        ui->OnMouseMove(10, 1, 0);
    };
    CHECK(release(dear) == "reset try reset end ");
    ui->Shutdown();
    ui->Release();
    tool->Release();
    sc4::SetNetworkToolUIHost(nullptr);
}

// The traffic circle's click (mod "realistic"): Ctrl with the road, street or one-way road tool asks the tool and begins no drag.
struct CircleTool final : AskTool {
    bool can = true;
    bool ToggleTrafficCircle(const sc4::SC4PointU& cell) override { Note("circle" + std::to_string(cell.x) + "," + std::to_string(cell.z)); return can; }
};
// The mods "realistic" and "roadstyles".
struct RoadMods final : sc4::INetworkOccupantHost {
    bool on = true;
    void PostMessage(std::uint32_t, sc4::cISC4Occupant*, std::uint32_t) override {}
    void RegisterWithNetworkManager(sc4::cISC4Occupant*) override {}
    bool IntersectionPieceId(std::uint32_t) override { return false; }
    void ReadPersistRef(cIGZIStream&, std::uint32_t, cIGZUnknown*&) override {}
    void WritePersistRef(cIGZOStream&, cIGZUnknown*) override {}
    bool TrafficCircles() override { return on; }
    bool RoadVariants() override { return true; }
};
void CircleClick() {
    RoadMods mod;
    sc4::SetNetworkOccupantHost(&mod);
    sc4::SetNetworkToolUIHost(&g_uiHost);
    auto* tool = new CircleTool();
    tool->AddRef();
    const auto click = [&](std::uint32_t type, std::uint32_t modifiers) {   // press, drag and let go
        auto* ui = new sc4::cSC4NetworkToolUI();
        ui->AddRef();
        ui->Init(tool, type);
        ui->AttachToView(&g_uiView);
        g_calls.clear();
        g_uiHost.sound = 0;
        ui->OnMouseDownL(4, 6, modifiers);
        const std::uint32_t sound = g_uiHost.sound;
        ui->OnMouseMove(9, 6, modifiers);
        ui->OnMouseUpL(9, 6, modifiers);
        const std::string calls = std::exchange(g_calls, "");
        ui->AbortPlacement();
        ui->Shutdown();
        ui->Release();
        g_uiHost.sound = sound;
        return calls;
    };
    CHECK(click(0, 2) == "circle4,6 " && g_uiHost.sound == 0x6a5ec1d8);   // nothing laid on letting go; the road's own sound
    tool->can = false;
    CHECK(click(3, 2) == "circle4,6 " && g_uiHost.sound == 0xaa62c9d5);   // refused: the error sound
    CHECK(click(10, 2) == "circle4,6 ");
    CHECK(click(0, 0).starts_with("begin "));   // no Ctrl: the drag
    CHECK(click(6, 2).starts_with("begin "));   // the avenue tool
    mod.on = false;
    CHECK(click(0, 2).starts_with("begin "));   // the mod off: Ctrl is nothing
    tool->Release();
    sc4::SetNetworkToolUIHost(nullptr);
    sc4::SetNetworkOccupantHost(nullptr);
}

// Tab with the road tool (mod "roadstyles"): the pointer names the next road, and in a drag the one that is no ordinary road unless
// the drag fails; in a drag the key does nothing.
void NextRoad() {
    RoadMods mod;
    struct RoadTool final : AskTool {
        const char* why = "";
        void GetFailureReasonString(cIGZString& out) override { out.AssignFromCString(why); }
    };
    sc4::SetNetworkOccupantHost(&mod);
    sc4::SetNetworkToolUIHost(&g_uiHost);
    auto* tool = new RoadTool();
    tool->AddRef();
    auto* ui = new sc4::cSC4NetworkToolUI();
    ui->AddRef();
    ui->Init(tool, 0);
    ui->AttachToView(&g_uiView);
    CHECK(ui->NextRoadVariant() && g_uiView.text == "Road with turning lane");
    CHECK(ui->NextRoadVariant() && g_uiView.text == "Road");
    ui->NextRoadVariant();
    ui->OnMouseDownL(1, 1, 0);
    CHECK(!ui->NextRoadVariant() && tool->RoadVariantName() && g_uiView.text == "Road with turning lane");
    tool->why = "steep";
    ui->OnMouseMove(5, 1, 0);
    CHECK(g_uiView.text == "steep!");
    ui->AbortPlacement();
    CHECK(g_uiView.text == "none" && ui->NextRoadVariant() && !tool->RoadVariantName());
    ui->Shutdown();
    ui->Release();
    tool->Release();
    sc4::SetNetworkToolUIHost(nullptr);
    sc4::SetNetworkOccupantHost(nullptr);
}

// A drag across water: the bridge chooser is open and its altitude slider marks the preview, which the tool's tick makes.
struct BridgeTool final : AskTool {
    int cost = 40;                // with the city lock
    float height = 0;             // a bridge that the slider raised costs 20 more, once it is solved
    int raised = 0;
    int previews = 0, inTurn = 0;
    bool DrawNetworkLine(sc4::SC4PointU&, sc4::SC4PointU&, bool, std::uint32_t) override { return true; }
    void PlaceAllSegments(bool, bool, bool, std::uint32_t) override {
        ++previews;
        inTurn += platform::OnMainThread();
        raised = height > 0 ? 20 : 0;
    }
    int GetCostOfSolution() override { return cost + raised; }
    bool GetPossibleBridges(std::vector<int>& out) override { out = {1}; return true; }
    int GetMajorBridge() override { return -1; }
    bool IsMajorBridgeLandBridge() override { return false; }
    bool GetMajorBridgeAltitude(float& altitude) override { altitude = 100; return true; }
    void GetBridgeName(cIGZString&, int) override {}
    bool GetPossibleNeighborConnection(sc4::NeighborConnectionInfo&) override { return false; }
    void SetPreferredBridge(int) override {}
    void SetBridgeAltitudeOverride(float altitude) override { height = altitude; }
};
struct Slider final : cGZWin, gz::cIGZWinSlider {
    using cGZWin::cGZWin;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != gz::kGZIID_cIGZWinSlider) return cGZWin::QueryInterface(iid, out);
        *out = static_cast<gz::cIGZWinSlider*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }
    std::uint32_t Release() override { return cGZWin::Release(); }
    cIGZWin* AsIGZWin() override { return this; }
    int GetValue() const override { return 50; }
    bool SetValue(int) override { return true; }
    void SetMinimumValue(int) override {}
    int GetMinimumValue() const override { return 0; }
    void SetMaximumValue(int) override {}
    int GetMaximumValue() const override { return 100; }
    void SetDirection(gz::tSliderWindowDirection) override {}
    void GetDirection(gz::tSliderWindowDirection&) const override {}
    bool SetImage(cIGZBuffer*, const cRZRect*) override { return false; }
    bool GetImage(cIGZBuffer*&, cRZRect&) const override { return false; }
};
struct BridgeHost final : UiHost {
    cGZWin *chooser = nullptr, *cost = nullptr, *above = nullptr, *place = nullptr;
    void StartTick(cIGZMessageTarget2* target) override { native::StartStepTick(target, 0xff); }   // as app/NativeNetworkTool.cpp has it
    void StopTick(cIGZMessageTarget2* target) override { native::StopStepTick(target); }
    int rows = 0, choosers = 0;
    cIGZWin* CreateWindowFromScript(std::uint32_t, cIGZWin* parent, std::uint32_t id) override {
        CHECK(platform::OnMainThread());
        if (id != 0x0c525b9e) {
            auto* row = new cGZWin(&g_input.manager);
            row->SetID(id);
            row->AddRef();
            parent->ChildAdd(row);
            ++rows;
            return row;
        }
        ++choosers;
        const auto child = [this](cGZWin* window, std::uint32_t childId) {
            window->SetID(childId);
            chooser->ChildAdd(window);
            return window;
        };
        chooser = new cGZWin(&g_input.manager);
        chooser->SetID(id);
        chooser->AddRef();   // the tool's
        cost = child(new cGZWin(&g_input.manager), 0x3003);
        above = child(new cGZWin(&g_input.manager), 0x4000);
        place = child(new cGZWin(&g_input.manager), 0x2000);
        child(new Slider(&g_input.manager), 0x3000);
        auto* list = new cGZWin(&g_input.manager);
        list->SetID(0x1001);
        child(new cGZWin(&g_input.manager), 0x1000)->ChildAdd(list);
        parent->ChildAdd(chooser);
        return chooser;
    }
} g_bridgeHost;
// The tick is the simulation thread's, the chooser the main thread's.
void BridgePreview() {
    sc4::SetNetworkToolUIHost(&g_bridgeHost);
    cGZWin viewWindow(&g_input.manager);
    g_uiView.window = &viewWindow;
    auto* tool = new BridgeTool();
    tool->AddRef();
    auto* ui = new sc4::cSC4NetworkToolUI();
    ui->AddRef();
    ui->Init(tool, 0);
    ui->AttachToView(&g_uiView);
    const auto openChooser = [&] {
        ui->OnMouseDownL(1, 1, 0);
        ui->OnMouseMove(9, 1, 0);
        ui->OnMouseUpL(9, 1, 0);
    };
    cGZMessage slide;
    slide.type = kGZMsgCommand;
    slide.param1 = 0x887113a3;   // the sliders' commands
    slide.param2 = 0x3000;       // the altitude's
    const auto steps = [&](int count) {   // the city is the simulation thread's until it has made so many: this thread never takes it
        const int from = g_hooks.steps;
        CHECK(LetTheOwner([&] { return g_hooks.steps >= from + count; }));
    };
    const auto preview = [&] {   // the slider moves: the next steps make the preview
        tool->previews = tool->inTurn = 0;
        CHECK(ui->DoWinProcMessage(nullptr, slide));
        g_hooks.stepping = true;
        steps(3);
        g_hooks.stepping = false;
        CHECK(tool->previews >= 1 && tool->inTurn == 0);
    };
    openChooser();
    CHECK(g_bridgeHost.cost != nullptr);
    g_bridgeHost.cost->SetCaption(cRZString("old"));   // (no language in a test: the preview's price is an empty text)
    g_bridgeHost.above->SetFlag(1, false);
    g_bridgeHost.place->SetFlag(2, false);
    tool->cost = 60;
    preview();
    CHECK(g_bridgeHost.cost->GetCaption().Strlen() == 3 && !g_bridgeHost.above->GetFlag(1) && !g_bridgeHost.place->GetFlag(2));   // not yet
    platform::ToolReplyQueue().Run();
    CHECK(g_bridgeHost.cost->GetCaption().Strlen() == 0 && g_bridgeHost.above->GetFlag(1) && g_bridgeHost.place->GetFlag(2));
    preview();
    ui->AbortPlacement();   // the chooser closes before the main thread hears of that preview
    platform::ToolReplyQueue().Run();
    ui->Shutdown();
    ui->Release();
    tool->Release();
    g_uiView.window = nullptr;
    sc4::SetNetworkToolUIHost(nullptr);
}

// The chooser with neither thread waiting for the other: the drag's release asks, the main thread makes the window in its next frame, without
// the city; what is clicked in it is called for the city, and the window goes by a reply too.
void ChooserInFreeFrames() {
    sc4::SetNetworkToolUIHost(&g_bridgeHost);
    cGZWin viewWindow(&g_input.manager);
    g_uiView.window = &viewWindow;
    const cRZAutoRefCount<BridgeTool> tool(new BridgeTool());
    const cRZAutoRefCount<sc4::cSC4NetworkToolUI> ui(new sc4::cSC4NetworkToolUI());
    ui->Init(tool.get(), 0);
    ui->AttachToView(&g_uiView);
    const cRZAutoRefCount<UiControl> control(new UiControl());
    control->ui = ui.get();
    sc4::cSC4ViewInputControl* before = std::exchange(g_hooks.tool, control.get());
    g_bridgeHost.rows = g_bridgeHost.choosers = 0;
    g_calls.clear();
    g_windows.clear();
    {
        const WithoutCity free;
        const auto handled = [](std::initializer_list<ToolEvent> events) {
            for (const ToolEvent& e : events) platform::ToolEventQueue().Push(e);
            std::atomic<bool> done{false};
            platform::CityCall([&] { done = true; });   // (one of a dialog's would never come: nothing is asked here)
            for (int i = 0; i < 5000 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(done && !platform::OwnsCityLock());
            return done.load();
        };
        const auto command = [&](std::uint32_t sender, std::uint32_t id) {
            cGZMessage message;
            message.type = kGZMsgCommand;
            message.param1 = sender;
            message.param2 = id;
            CHECK(ui->HearsFree(message) && ui->DoWinProcMessage(nullptr, message));
        };
        const auto shown = [&] { platform::ToolReplyQueue().Run(); return viewWindow.GetChildWindowFromID(0x0c525b9e) != nullptr; };
        const std::initializer_list<ToolEvent> drag = {{DownL, 1, 1}, {Move, 9, 1}, {UpL, 9, 1}};
        CHECK(handled(drag) && g_bridgeHost.choosers == 0);
        CHECK(shown() && g_bridgeHost.choosers == 1 && g_bridgeHost.rows == 1);
        // Place, and the next drag asks again before this thread has shown the first answer: what is still clicked in the old window counts no more
        command(0x887113a3, 0x3000);
        command(0x287259f6, 0x2000);
        CHECK(handled(drag) && g_calls.find("spend60") != std::string::npos);   // the price of the height that the slider was moved to
        command(0x287259f6, 0x2001);
        CHECK(handled({}));
        CHECK(shown() && g_bridgeHost.choosers == 2);
        CHECK(handled({{DownL, 3, 3}}));   // a press closes it: a new drag
        CHECK(viewWindow.GetChildWindowFromID(0x0c525b9e) && !shown());
        CHECK(handled({{Move, 9, 3}, {UpL, 9, 3}}) && shown());
        command(0x287259f6, 0x2001);   // Cancel
        CHECK(handled({}) && !shown());
        CHECK(tool->inTurn == 0 && g_windows.empty());
    }
    CHECK(!ui->IsActive());
    g_hooks.tool = before;
    ui->Shutdown();
    g_uiView.window = nullptr;
    sc4::SetNetworkToolUIHost(nullptr);
}

void DragOnSimThread() {
    platform::MarkMainThread();
    sc4::SetViewInputHost(&g_input);
    sc4::SetNetworkInputToolHost(&g_controlHost);
    cGZWin window(&g_input.manager);
    auto* control = new sc4::cSC4ViewInputControlNetworkTool(0);
    control->AddRef();
    control->SetWindow(&window);
    CHECK(control->Init());
    g_ui.control = g_hooks.tool = control;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &g_hooks);
    g_ui.active = true;   // also a press while the bridges are asked for, which closes their window
    CHECK(Finish({{Move, 1, 1}, {DownL, 1, 1, 0x10}}) && g_ui.log == "move/step down/step+ ");
    g_ui.active = false;
    control->OnMouseUpL(1, 1, 0);
    g_ui.log.clear();
    CHECK(Finish({{Move, 1, 1}, {DownL, 1, 1, 0x10}, {Move, 9, 1, 0x10}, {UpL, 9, 1}, {Move, 9, 2}}));
    CHECK(g_ui.log == "move/step down/step+ move/step+ up/step move/step ");
    {   // a pan has ended over a drag (Windows 0x00662010): the capture comes back if the events the tool heard have the button down. The
        // keyboard may be ahead of them: here it says that the button is up all the time
        const auto back = [&](std::initializer_list<ToolEvent> events) {
            CHECK(Finish(events));
            bool captured = false;
            Finish({{.kind = platform::ToolEventKind::Call, .call = [&] {
                platform::ToolEventQueue().SetCaptured(false);   // the pan's marker went
                cRZMessage2Standard top;
                top.AddRef();
                top.SetType(0x09c8b8ea);
                top.SetVoid2(static_cast<sc4::cSC4ViewInputControl*>(control));
                control->DoMessage(&top);
                captured = platform::ToolEventQueue().Captured();
            }}});
            return captured;
        };
        CHECK(back({{DownL, 1, 1, 0x10}}) && !back({{UpL, 1, 1}}));
        // The button went up outside the window: the first move without it ends the hold, which a pan over the drag does not
        g_controlHost.view = &g_uiView;
        CHECK(back({{DownL, 1, 1, 0x10}, {Move, 5, 1, 0x30}}) && !back({{Move, 9, 1}}));
        g_controlHost.view = nullptr;
    }
    ReleaseAsks();
    TunnelRelease();
    CircleClick();
    NextRoad();
    BridgePreview();
    ChooserInFreeFrames();
    platform::CityShutdownRelease();
    control->Shutdown();
    CHECK(control->CanRestart() && control->Init());   // around an auto save (cSC4View3DWin::ResumeViewInputControls)
    CHECK(control->OnMouseMove(1, 1, 0) && control->Shutdown());
    control->Release();
}
}  // namespace

int main() {
    DragOnSimThread();
    sc4::cSC4NetworkToolUI ui;
    cGZMessage message;
    message.type = kGZMsgKeyDown;
    CHECK(!ui.DoWinProcMessage(nullptr, message));
    message.type = kGZMsgCommand;
    message.param1 = 0x12345678;                      // another sender's command
    CHECK(!ui.DoWinProcMessage(nullptr, message));
    message.param1 = 0x887113a3;                      // the bridge chooser's sliders, no chooser open
    message.param2 = 0x3000;
    CHECK(ui.DoWinProcMessage(nullptr, message));
    {
        // LastDragDirection (Windows 0x00645be0): the octant of the last dragged cell against the cell two before it
        // (0 = -z, clockwise in eighths); fewer than three cells, or no movement between those two, answer -1.
        auto* tool = new DragTool();
        tool->AddRef();
        sc4::cSC4NetworkToolUI dragUi;
        dragUi.Init(tool, 0);
        tool->dragged = {{5, 5}, {6, 5}};
        CHECK(dragUi.LastDragDirection() == -1);
        tool->dragged = {{5, 5}, {6, 5}, {7, 5}};          // +x
        CHECK(dragUi.LastDragDirection() == 2);
        tool->dragged = {{5, 5}, {5, 6}, {6, 6}};          // a corner: (+1, +1) over the last two steps, not the last +x step
        CHECK(dragUi.LastDragDirection() == 3);
        tool->dragged = {{5, 5}, {5, 4}, {5, 3}};          // -z
        CHECK(dragUi.LastDragDirection() == 0);
        tool->dragged = {{5, 5}, {6, 5}, {5, 5}};          // back where it was two cells ago
        CHECK(dragUi.LastDragDirection() == -1);
        dragUi.Shutdown();
        tool->Release();
    }
    std::printf(failures ? "sc4_networktoolui FAILED\n" : "sc4_networktoolui ok\n");
    return failures != 0;
}
