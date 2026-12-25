// The zone tool, the bulldozer, the trees and level terrain with the simulation thread (built-in mod "simthread", platform/ToolEvents.h): a drag whose events that
// thread hands on does what the same drag does on the main thread: the same calls in the same order, the same cells, the same money.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "fake_occupant.h"
#include "gz/Win.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/Lot.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/ViewInputControlDemolish.h"
#include "sc4/ViewInputControlFlora.h"
#include "sc4/ViewInputControlLevelTerrain.h"
#include "sc4/ViewInputControlTerrainScrubber.h"
#include "sc4/ViewInputControlZone.h"
#include "sc4/VisualEffect.h"
#include "sc4/cSC4ZoneManager.h"
#include "sc4/cSTETerrain.h"

using namespace sc4;
void sc4::cSC4Lot::GetBoundingRect(std::int32_t*) const {}   // the test's city has no lots
float sc4::cSTETerrain::GetAltitude(std::int32_t) const { return 0; }   // ... and no terrain: level terrain marks only
void sc4::cSTETerrain::SetAltitude(const TerrainRect&, float, bool, std::uint32_t) {}
void sc4::cSTETerrain::StartAccumulatingTextureUpdates() {}
void sc4::cSTETerrain::StopAccumulatingTextureUpdates() {}
float sc4::cSTETerrain::BrushRadius(std::uint32_t) const { return 32; }
float sc4::cSTETerrain::GetAltitude(float, float) const { return 0; }
std::int64_t sc4::cSTETerrain::GetCostPerBrushApplication(std::uint32_t) const { return 0; }
bool sc4::cSTETerrain::GetUIElementsForBrush(std::uint32_t, TerrainBrushUIElements&) const { return false; }
bool sc4::cSTETerrain::ApplyBrush(std::uint32_t, TerrainBrushParameters&) { return false; }
void sc4::cSTETerrain::BeginBrushScrub(std::uint32_t) {}
void sc4::cSTETerrain::EndBrushScrub(std::uint32_t, std::uint32_t) {}
void sc4::cSC4VisualEffect::SetSourceTransform(const cS3DTransform&) {}
void sc4::cSC4VisualEffect::SetEffectTransform(const cS3DTransform&) {}
void sc4::cSC4VisualEffect::Start(int) {}
void sc4::cSC4VisualEffect::Stop(int) {}
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
std::vector<std::string> g_log;   // with the city lock
template <class... Args>
void Log(const char* format, Args... args) {
    char text[160];
    std::snprintf(text, sizeof text, format, args...);
    g_log.push_back(text);
}
std::int64_t g_funds = 0;

// Ten points of the screen are a cell; left of the screen there is no terrain.
struct View final : cISC4View3DWin {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool PickTerrain(int x, int y, float* out, bool) override {
        out[0] = float(x) * 1.6f; out[1] = 0; out[2] = float(y) * 1.6f;
        return x >= 0;
    }
    void SetCostIndicator(std::uint32_t cost) override { Log("cost %u", cost); }
    void SetCostIndicator(std::uint32_t cost, std::uint32_t) override { Log("cost %u", cost); }
    void ClearCostIndicator(bool paid) override { Log("cost off %d", int(paid)); }
    cSC4ViewInputControl* GetCurrentViewInputControl() override { return current; }
    cSC4ViewInputControl* current = nullptr;
};
View g_view;
struct ScrubberHost final : ITerrainScrubberHost {   // its pointer rests where the tools last heard of it
    cISC4View3DWin* View() override { return &g_view; }
    cSTETerrain* Terrain() override { return nullptr; }
    bool BudgetPresent() override { return false; }
    std::int64_t Funds() override { return 0; }
    bool WithdrawFunds(std::int64_t) override { return false; }
    cIGZMessageServer2* MessageServer() override { return nullptr; }
    void StartTick(cIGZMessageTarget2*, std::uint32_t) override {}
    void StopTick(cIGZMessageTarget2*, std::uint32_t) override {}
    bool CursorPosition(int& x, int& y) override { Log("pointer %s", platform::OnMainThread() ? "main" : "step"); x = 30, y = 20; return true; }
    bool CapsLockOn() override { return false; }
    bool ViewportPointOnPlane(int, int, float, float*) override { return false; }
    cISCPropertyHolder* TuningExemplar() override { return nullptr; }
} g_scrubberHost;

struct Mgr final : cIGZWinMgr {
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
struct InputHost final : IViewInputHost {
    struct Face final : IViewInputView {
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        void EndInput(int) override {}
        cSC4ViewInputControl* TopControl() override { return top; }
        cSC4ViewInputControl* top = nullptr;
    } view;
    IViewInputView* View3D() override { return &view; }
    cIGZWinMgr* WindowManager() override { return &manager; }
    void PlaySound(int, std::uint32_t id) override { Log("sound %08x", id); }
    Mgr manager;
} g_input;

struct LevelHost final : ILevelTerrainHost {
    cSTETerrain* Terrain() override { return nullptr; }
    bool PickTerrain(int x, int y, float out[3]) override { return g_view.PickTerrain(x, y, out, false); }
    void MarkSelected(const TerrainRect& r) override { Log("mark %d %d %d %d", r.left, r.top, r.right, r.bottom); }
    void ClearSelection() override { Log("%s", "clear"); }
    bool ShowSelection(bool show) override { Log("show %d", int(show)); return true; }
} g_levelHost;

struct City final : ISimGridCity {
    std::int32_t CitySizeXInCells() const override { return 64; }
    std::int32_t CitySizeZInCells() const override { return 64; }
    float CellSizeXMeters() const override { return 16.0f; }
    float CellSizeZMeters() const override { return 16.0f; }
} g_city;
struct ZonesHost final : IZoneManagerHost, ISerializableFactory {
    int CityCellsX() override { return 64; }
    int CityCellsZ() override { return 64; }
    cISCPropertyHolder* GetTunables(const cGZPersistResourceKey&) override { return &tunables; }
    void OnZoneDisplayAlphaChanged() override {}
    cIGZSerializable* CreateSerializable(std::uint32_t) override {
        auto* grid = new cSC4SimGrid<std::int8_t>();
        grid->AddRef();
        return static_cast<cIGZSerializable*>(grid);
    }
    cSCPropertyHolder tunables;
} g_zonesHost;
struct Placement final : IZonePlacementHost {
    std::int64_t Funds() override { return g_funds; }
    bool SpendFunds(std::int64_t cost) override { Log("spend %lld", static_cast<long long>(cost)); g_funds -= cost; return true; }
    int NetworkAt(int x, int z, std::int64_t& street) override { street = 0; return x == 5 && z == 5 ? 2 : 0; }
    bool IsWater(int, int) override { return false; }
    float CellDevelopmentCost(int, int) override { return 0; }
    int LandfillAt(int, int) override { return 0; }
    cSC4Lot* LotAt(int, int) override { return nullptr; }
    void LotCells(cSC4Lot*, int&, int&, int&, int&) override {}
    int LotKind(cSC4Lot*) override { return 0; }
    bool LotCompatibleWithZone(cSC4Lot*, int) override { return true; }
    bool LotIsProtected(cSC4Lot*) override { return false; }
    std::int64_t DemolishCost(const std::vector<cSC4Lot*>&) override { return 0; }
    void DemolishLots(const std::vector<cSC4Lot*>&) override {}
    std::int64_t LandfillCost(const SC4CellRegion<int>&) override { return 0; }
    void ApplyZone(const SC4CellRegion<int>& r, int type, bool) override { Log("zone %d: %d,%d..%d,%d", type, r.bounds.x0, r.bounds.z0, r.bounds.x1, r.bounds.z1); }
    void PostZoneChanged(const SC4CellRegion<int>&, int type, bool) override { Log("zoned %d", type); }
} g_placement;
struct ZoneHost final : IZoneToolHost {
    cSC4ZoneManager* zones = nullptr;
    cISC4View3DWin* View() override { return &g_view; }
    float CellSize() override { return 16.0f; }
    IZoneToolTerrainView* TerrainView() override { return nullptr; }
    cSC4ZoneManager* ZoneManager() override { return zones; }
    cISC4ZoneDeveloper* ZoneDeveloper() override { return nullptr; }
    int CityCellsX() override { return 64; }
    int CityCellsZ() override { return 64; }
    bool CellIsOpenGround(int, int) override { return true; }
    int HighlightLot(cSC4Lot*, int) override { return 0; }
    cIGZMessageServer2* MessageServer() override { return nullptr; }
    void StartTick(cIGZMessageTarget2*, std::uint32_t) override { Log("%s", "ticks"); }
    void StopTick(cIGZMessageTarget2*, std::uint32_t) override { Log("%s", "ticks end"); }
    void PlaySound(std::uint32_t id) override { Log("sound %08x", id); }
    void LoadString(std::uint32_t, std::uint32_t, std::string& out) override { out = "text"; }
} g_zoneHost;
struct DemolishHost final : IDemolishToolHost {
    bool PickCell(int x, int y, int& cellX, int& cellZ, float position[3]) override {
        if (!g_view.PickTerrain(x, y, position, false)) return false;
        cellX = x / 10; cellZ = y / 10;
        return true;
    }
    sc4::cISC4Occupant *under = nullptr, *next = nullptr;   // what a pick finds, and what it finds once a demolition shows
    sc4::cISC4Occupant* PickOccupant(int, int, bool&) override { return under; }
    void ShowDemolished() override { under = next; }
    bool OccupantCells(sc4::cISC4Occupant*, DemolitionCellRect&) override { return false; }
    void OccupantPosition(sc4::cISC4Occupant*, float*) override {}
    cSC4Lot* LotAt(int, int) override { return nullptr; }
    sc4::cISC4Occupant* LotBuilding(cSC4Lot*) override { return nullptr; }
    sc4::cISC4Occupant* NetworkOccupantAt(int, int) override { return nullptr; }
    std::uint32_t Highlight(sc4::cISC4Occupant*) override { return 0; }
    void SetHighlight(sc4::cISC4Occupant*, std::uint32_t) override {}
    bool DemolishRegion(bool commit, const DemolitionRegion& r, std::int64_t* cost, sc4::cISC4Occupant*, int, int) override {
        *cost = 3 * (r.bounds.x1 - r.bounds.x0 + 1) * (r.bounds.z1 - r.bounds.z0 + 1);
        Log("demolish %d: %d,%d..%d,%d", int(commit), r.bounds.x0, r.bounds.z0, r.bounds.x1, r.bounds.z1);
        return true;
    }
    bool DemolishOccupant(bool, sc4::cISC4Occupant*, std::int64_t*) override { return false; }
    void PayFromFunds(std::int64_t cost) override { Log("pay %lld", static_cast<long long>(cost)); g_funds -= cost; }
    void SetCostIndicator(std::int64_t cost) override { Log("cost %lld", static_cast<long long>(cost)); }
    void ClearCostIndicator(bool force) override { Log("cost off %d", int(force)); }
    void MarkCells(const DemolitionRegion& r, bool valid) override { Log("mark %d,%d %d", r.bounds.x1, r.bounds.z1, int(valid)); }
    void ClearMarkedCells() override { Log("%s", "unmark"); }
} g_demolishHost;

struct FloraHost final : IFloraToolHost {
    cISC4View3DWin* View() override { return &g_view; }
    bool FloraSimulatorPresent() override { return true; }
    std::int64_t FloraCost(std::uint32_t) override { return 15000; }
    bool LocationIsOKForNewFlora(std::uint32_t, float x, float z) override { Log("look %.1f,%.1f", double(x), double(z)); return true; }
    bool AddNewFloraOccupant(std::uint32_t, float xyz[3]) override { Log("tree %.1f,%.1f", double(xyz[0]), double(xyz[2])); return true; }
    bool IsWaterTerrain(float, float) override { return false; }
    std::int64_t Funds() override { return g_funds; }
    bool WithdrawFunds(std::int64_t cost) override { Log("pay %lld", static_cast<long long>(cost)); g_funds -= cost; return true; }
    void AddAuraEffect(float, float) override {}
    void PlayPlantSound(const float*) override {}
} g_floraHost;

using platform::ToolEvent;
using enum platform::ToolEventKind;
void Hand(cSC4ViewInputControl& tool, const ToolEvent& e) {
    if (e.kind == Move) tool.OnMouseMove(e.x, e.y, e.mods);
    else if (e.kind == DownL) tool.OnMouseDownL(e.x, e.y, e.mods);
    else tool.OnMouseUpL(e.x, e.y, e.mods);
}
struct Hooks final : platform::CityWorkerHooks {
    cSC4ViewInputControl* tool = nullptr;
    int here = 0;
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([](const ToolEvent&) { return true; }, [&](const ToolEvent& e) { here += !platform::OnMainThread(); Hand(*tool, e); });
    }
} g_hooks;

// Hovers, drags over cells and the terrain's edge, lets go; a second drag is ended by Escape and its release does nothing; a click.
std::vector<ToolEvent> Events() {
    std::vector<ToolEvent> events{{Move, 12, 12}, {DownL, 25, 25, 0x10}};
    for (int x = 25; x <= 95; x += 7) events.push_back({Move, x, 25 + x / 3, 0x10});
    events.insert(events.end(), {{Move, -5, 40, 0x10}, {UpL, 92, 58}, {Move, 92, 58}, {DownL, 205, 205, 0x10}, {Move, 251, 215, 0x11}});
    return events;
}
const std::vector<ToolEvent> kAfterEscape{{Move, 262, 215, 0x10}, {UpL, 262, 215}, {DownL, 305, 305, 0x10}, {UpL, 305, 305}};

struct Outcome { std::vector<std::string> log; std::int64_t funds = 0; std::vector<int> zones; };
template <class Run>
Outcome Try(const std::function<cSC4ViewInputControl*()>& make, Run&& run) {
    g_log.clear();
    g_funds = 100000;
    cSC4ZoneManager zones(&g_zonesHost);
    zones.Init();
    zones.SetPlacementHost(&g_placement);
    g_zoneHost.zones = &zones;
    cSC4ViewInputControl* tool = make();
    tool->AddRef();
    tool->Init();
    g_input.view.top = g_hooks.tool = tool;
    run(*tool, Events());
    CHECK(tool->StacksOnSimThread() && tool->KeysOnSimThread());
    if (tool->GetID() == 0x46ddb5f1u) CHECK(tool->TakesKeyOnSimThread(0x1b, 0));   // the bulldozer in its drag
    tool->OnKeyDown(0x1b, 0);
    CHECK(!tool->TakesKeyOnSimThread(0x1b, 0));
    run(*tool, kAfterEscape);
    tool->Shutdown();
    tool->Release();
    Outcome out{g_log, g_funds, {}};
    for (int z = 0; z < 64; ++z)
        for (int x = 0; x < 64; ++x) out.zones.push_back(zones.GetZoneType(x, z));
    return out;
}
}  // namespace

int main() {
    platform::MarkMainThread();
    SetSimGridCity(&g_city);
    SetSerializableFactory(&g_zonesHost);
    cSCPropertyHelp::SetPropertyValue(&g_zonesHost.tunables, 0xe94825b2, std::vector<std::uint32_t>(16, 1));
    cSCPropertyHelp::SetPropertyValue(&g_zonesHost.tunables, 0xe94825b3, std::vector<std::uint32_t>(16, 60));
    cSCPropertyHelp::SetPropertyValue(&g_zonesHost.tunables, 0xe94825b5, std::vector<std::int64_t>(16, 10));
    SetViewInputHost(&g_input);
    SetZoneToolHost(&g_zoneHost);
    SetDemolishToolHost(&g_demolishHost);
    SetFloraToolHost(&g_floraHost);
    SetLevelTerrainHost(&g_levelHost);

    const std::function<cSC4ViewInputControl*()> tools[] = {[] { return new cSC4ViewInputControlZone(1); }, [] { return new cSC4ViewInputControlDemolish(); },
                                                             [] { return new cSC4ViewInputControlFlora(7); },   // its money ends in the drag: a tree for every move
                                                             [] { return new cSC4ViewInputControlLevelTerrain(); }};
    const auto direct = [](cSC4ViewInputControl& tool, const std::vector<ToolEvent>& events) {
        for (const ToolEvent& e : events) Hand(tool, e);
    };
    const auto threaded = [](cSC4ViewInputControl&, const std::vector<ToolEvent>& events) {
        const platform::CityReleaseWindow free;
        for (const ToolEvent& e : events) platform::ToolEventQueue().Push(e);
        for (const double limit = platform::PerfNowMs() + 5000; !platform::ToolEventQueue().Empty() && platform::PerfNowMs() < limit;)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    std::vector<Outcome> expected;
    for (const auto& make : tools) expected.push_back(Try(make, direct));
    platform::CityStartWorker(platform::SimThreadMode::Normal, &g_hooks);
    for (std::size_t i = 0; i < std::size(tools); ++i) {
        g_hooks.here = 0;
        const Outcome got = Try(tools[i], threaded);
        CHECK(g_hooks.here == static_cast<int>(Events().size() + kAfterEscape.size()));
        CHECK(got.log == expected[i].log && got.funds == expected[i].funds && got.zones == expected[i].zones);
        CHECK(i == 3 ? got.log.size() > 5 : got.funds < 100000 && got.log.size() > 20);
        std::printf("tool %zu: %zu calls, funds %lld\n", i, got.log.size(), static_cast<long long>(got.funds));
    }
    {   // the bulldozer's mark under a resting pointer: the move behind the release finds what is there now
        FakeOccupant gone, behind;
        g_demolishHost.under = &gone;
        g_demolishHost.next = &behind;
        g_log.clear();
        auto* tool = new cSC4ViewInputControlDemolish();
        tool->AddRef();
        tool->Init();
        g_input.view.top = g_hooks.tool = tool;
        threaded(*tool, {{Move, 12, 12}, {DownL, 12, 12, 0x10}, {UpL, 12, 12}, {Move, 12, 12}});
        std::size_t paid = 0;
        while (paid < g_log.size() && g_log[paid].rfind("demolish 1", 0) != 0) ++paid;
        CHECK(paid < g_log.size() && std::any_of(g_log.begin() + paid, g_log.end(), [](const std::string& call) { return call.rfind("mark ", 0) == 0; }));
        tool->Shutdown();
        tool->Release();
        g_demolishHost.under = g_demolishHost.next = nullptr;
    }
    {   // the terrain brush is put under the resting pointer again in the step that has moved or turned the view: no turn, no window asked
        SetTerrainScrubberHost(&g_scrubberHost);
        auto* tool = new cSC4ViewInputControlTerrainScrubber(1, false);
        tool->AddRef();
        tool->Init();
        g_view.current = tool;
        g_log.clear();
        for (const std::uint32_t type : kTerrainScrubberMsgViewChanged) {
            cRZMessage2Standard message;
            message.SetType(type);
            CHECK(tool->Needs(&message) == platform::TurnNeeds::Need::City);
            std::thread([&] { tool->DoMessage(&message); }).join();
        }
        CHECK((g_log == std::vector<std::string>{"pointer step", "pointer step"}));
        g_view.current = nullptr;
        tool->Shutdown();
        tool->Release();
        SetTerrainScrubberHost(nullptr);
    }
    platform::CityShutdownRelease();
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "all tool thread tests passed", failures);
    return failures ? 1 : 0;
}
