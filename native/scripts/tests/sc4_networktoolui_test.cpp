// cSC4NetworkToolUI::DoWinProcMessage (Windows 0x00647000): commands are handled only from the button and slider senders. And the drag of
// its input control with the simulation thread (built-in mod "simthread"): what that thread does, what waits for a turn.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "gz/Win.h"
#include "gz/WinInterfaces.h"
#include "platform/ToolEvents.h"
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
    bool DestroyWindow(cIGZWin*) override { return true; }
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
    sc4::cISC4View3DWin* View() override { return nullptr; }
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
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([&](const ToolEvent& e) { return platform::OnMainThread() || tool->TakesOnSimThread(e); }, [&](const ToolEvent& e) {
            if (e.kind == Move) tool->OnMouseMove(e.x, e.y, e.mods);
            else if (e.kind == DownL) tool->OnMouseDownL(e.x, e.y, e.mods);
            else tool->OnMouseUpL(e.x, e.y, e.mods);
        });
    }
} g_hooks;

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
    const auto waits = [](std::initializer_list<ToolEvent> events) {
        const platform::CityReleaseWindow free;
        for (const ToolEvent& e : events) platform::ToolEventQueue().Push(e);
        for (const double limit = platform::PerfNowMs() + 5000; !platform::ToolEventQueue().WaitsForTurn() && platform::PerfNowMs() < limit;)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return platform::ToolEventQueue().WaitsForTurn();
    };
    // The release may ask something: it waits, and what follows it.
    CHECK(waits({{Move, 1, 1}, {DownL, 1, 1, 0x10}, {Move, 9, 1, 0x10}, {UpL, 9, 1}, {Move, 9, 2}}));
    CHECK(g_ui.log == "move/step down/step+ move/step+ ");
    g_hooks.HandleToolEvents();
    CHECK(g_ui.log == "move/step down/step+ move/step+ up/turn move/turn " && platform::ToolEventQueue().Empty());
    // While the bridges are asked for a press closes their window: it waits as well.
    g_ui.active = true;
    g_ui.log.clear();
    CHECK(waits({{Move, 1, 1}, {DownL, 1, 1, 0x10}}) && g_ui.log == "move/step ");
    g_hooks.HandleToolEvents();
    CHECK(g_ui.log == "move/step down/turn+ ");
    platform::CityShutdownRelease();
    control->Shutdown();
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
