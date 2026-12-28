// Every tool that an auto save puts aside (cSC4ViewInputControl::CanRestart): Shutdown gives back what Init took, so any number of auto saves leaves
// each count as one Init does.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <utility>

#include "fake_winmgr.h"
#include "sc4/LocalGridHelper.h"
#include "sc4/NetworkToolUI.h"
#include "sc4/ResourceAsFile.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ViewInputControlDemolish.h"
#include "sc4/ViewInputControlFlora.h"
#include "sc4/ViewInputControlLevelTerrain.h"
#include "sc4/ViewInputControlNetworkIntxTool.h"
#include "sc4/ViewInputControlNetworkTool.h"
#include "sc4/ViewInputControlPlaceLot.h"
#include "sc4/ViewInputControlTerrainScrubber.h"
#include "sc4/ViewInputControlZone.h"
#include "sc4/VisualEffect.h"
#include "sc4/cSTETerrain.h"

using namespace sc4;

// What the tools are linked with and nothing here calls: there is no terrain, no brush effect and no resource.
namespace SL {
cIGZPersistResourceManager* spRM = nullptr;
}
namespace sc4 {
bool SC4GetResourceAsFile(const cGZPersistResourceKey&, cIGZFile** out, bool) { return *out = nullptr, false; }
float cSTETerrain::GetAltitude(std::int32_t) const { return 0; }
float cSTETerrain::GetAltitude(float, float) const { return 0; }
void cSTETerrain::SetAltitude(const TerrainRect&, float, bool, std::uint32_t) {}
void cSTETerrain::StartAccumulatingTextureUpdates() {}
void cSTETerrain::StopAccumulatingTextureUpdates() {}
float cSTETerrain::BrushRadius(std::uint32_t) const { return 0; }
std::int64_t cSTETerrain::GetCostPerBrushApplication(std::uint32_t) const { return 0; }
bool cSTETerrain::GetUIElementsForBrush(std::uint32_t, TerrainBrushUIElements&) const { return false; }
bool cSTETerrain::ApplyBrush(std::uint32_t, TerrainBrushParameters&) { return false; }
void cSTETerrain::BeginBrushScrub(std::uint32_t) {}
void cSTETerrain::EndBrushScrub(std::uint32_t, std::uint32_t) {}
void cSC4VisualEffect::SetSourceTransform(const cS3DTransform&) {}
void cSC4VisualEffect::SetEffectTransform(const cS3DTransform&) {}
void cSC4VisualEffect::Start(int) {}
void cSC4VisualEffect::Stop(int) {}
}  // namespace sc4

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
using Counts = std::map<std::string, int>;
Counts g_held;   // references, notifications, marked cells: what is not 0
void Count(const char* what, int by) {
    if ((g_held[what] += by) == 0) g_held.erase(what);
}
// A service whose references are counted under its name.
template <class Interface>
struct Counted : Interface {
    explicit Counted(const char* what) : name(what) {}
    const char* name;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return Count(name, 1), 2; }
    std::uint32_t Release() override { return Count(name, -1), 1; }
};

struct InputView final : Counted<IViewInputView> {
    using Counted::Counted;
    void EndInput(int) override {}
    cSC4ViewInputControl* TopControl() override { return nullptr; }
} g_view{"view"};
Counted<cIGZCursor> g_cursor{"cursor"};
struct Cursors final : Counted<cIGZCursorManager> {
    using Counted::Counted;
    cIGZCursor* LoadCursor(std::uint32_t) override { return &g_cursor; }
    void SetCursor(cIGZCursor*) override {}
} g_cursors{"cursor manager"};
struct Manager final : FakeMgr {
    std::uint32_t AddRef() override { return Count("window manager", 1), 2; }
    std::uint32_t Release() override { return Count("window manager", -1), 1; }
} g_manager;
struct InputHost final : IViewInputHost {
    IViewInputView* View3D() override { return &g_view; }
    cIGZWinMgr* WindowManager() override { return &g_manager; }
    void PlaySound(int, std::uint32_t) override {}
} g_input;
struct Server final : Counted<cIGZMessageServer2> {
    using Counted::Counted;
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t) override { return Count("notification", 1), true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override { return Count("notification", -1), true; }
    bool MessageSend(cIGZMessage2*) override { return true; }
    bool MessagePost(cIGZMessage2*, bool) override { return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2*, cIGZMessageTarget2*) override { return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 1; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
} g_server{"message server"};

struct GridEffect final : Counted<ILocalGridEffect> {
    using Counted::Counted;
    void Start(int) override {}
    void Stop(int) override {}
    bool IsStarted() override { return false; }
    void SetEffectTransform(const cS3DTransform&) override {}
} g_effect{"effect"};
struct Grid final : ILocalGridHost, ILocalGridEffects {
    ILocalGridEffects* Effects() override { return this; }
    ILocalGridTerrain* Terrain() override { return nullptr; }
    ILocalGridEffect* Create(const char*) override { return g_effect.AddRef(), &g_effect; }
} g_grid;
struct ZoneOutline final : Counted<IZoneToolEffect> {
    using Counted::Counted;
    void Start(int) override {}
    void Stop(int) override {}
    bool IsStarted() override { return false; }
    void SetTransform(const float[3], float) override {}
} g_zoneOutline{"effect"};
struct ZoneTerrainView final : Counted<IZoneToolTerrainView> {
    using Counted::Counted;
    void HighlightCell(int, int, const cGZPersistResourceKey&, std::uint32_t) override {}
    void HighlightRegionError(const SC4Rect<int>&) override {}
    void ClearHighlight() override {}
    bool SetAutomaticCellCursorUpdate(bool) override { return true; }
    bool DisplayGridShown() override { return false; }
} g_zoneTerrain{"terrain view"};
struct ZoneHost final : IZoneToolHost {
    cISC4View3DWin* View() override { return nullptr; }
    float CellSize() override { return 16; }
    IZoneToolTerrainView* TerrainView() override { return &g_zoneTerrain; }
    cSC4ZoneManager* ZoneManager() override { return nullptr; }
    cISC4ZoneDeveloper* ZoneDeveloper() override { return nullptr; }
    int CityCellsX() override { return 64; }
    int CityCellsZ() override { return 64; }
    bool CellIsOpenGround(int, int) override { return true; }
    int HighlightLot(cSC4Lot*, int) override { return 0; }
    cIGZMessageServer2* MessageServer() override { return &g_server; }
    void StartTick(cIGZMessageTarget2*, std::uint32_t) override { Count("tick", 1); }
    void StopTick(cIGZMessageTarget2*, std::uint32_t) override { Count("tick", -1); }
    void PlaySound(std::uint32_t) override {}
    void LoadString(std::uint32_t, std::uint32_t, std::string&) override {}
    IZoneToolEffect* CreateTileOutlineEffect() override { return g_zoneOutline.AddRef(), &g_zoneOutline; }
} g_zoneHost;

struct TerrainView final : Counted<INetworkInputToolTerrainView> {
    using Counted::Counted;
    bool GridShown() override { return false; }
} g_terrainView{"terrain view"};
struct NetworkUi final : Counted<cISC4NetworkToolUI> {
    using Counted::Counted;
    bool Shutdown() override { return true; }
    std::uint32_t ViewInputControlId() override { return 1; }
    std::uint32_t CursorId() override { return 1; }
    void PenWidth(int& x, int& z) override { x = z = 1; }
    void EnterUI() override { Count("network UI entered", 1); }
    void LeaveUI() override { Count("network UI entered", -1); }
    bool OnMouseDownL(int, int, std::uint32_t) override { return true; }
    bool OnMouseUpL(int, int, std::uint32_t) override { return true; }
    bool OnMouseMove(int, int, std::uint32_t) override { return true; }
    void CancelInput() override {}
    bool IsActive() override { return false; }
    std::uint32_t DirectionalCursorBase() override { return 0; }
    int LastDragDirection() override { return -1; }
    void AttachToView(cISC4View3DWin*) override {}
} g_networkUi{"network UI"};
struct Network final : cSC4NetworkTool {
    Network() : cSC4NetworkTool(0) { Count("network tool", 1); }
    ~Network() override { Count("network tool", -1); }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool GetUITool(cISC4NetworkToolUI** out) override { return g_networkUi.AddRef(), *out = &g_networkUi, true; }
};
struct NetworkHost final : INetworkInputToolHost {
    cISC4View3DWin* View() override { return nullptr; }
    cISC4NetworkTool* CreateNetworkTool(std::uint32_t) override { auto* tool = new Network(); return tool->AddRef(), tool; }
    cIGZMessageServer2* MessageServer() override { return &g_server; }
    float CellSize() override { return 16; }
    INetworkInputToolTerrainView* TerrainView() override { return &g_terrainView; }
    int ViewRotation() override { return 0; }
} g_networkHost;
struct IntersectionHost final : INetworkIntxToolHost {
    cISC4View3DWin* View() override { return nullptr; }
    float CellSize() override { return 16; }
    INetworkInputToolTerrainView* TerrainView() override { return &g_terrainView; }
    int TerrainCellsX() override { return 64; }
    int TerrainCellsZ() override { return 64; }
    float TerrainAltitude(float, float) override { return 0; }
    std::uint32_t CityCellsX() override { return 64; }
    std::uint32_t CityCellsZ() override { return 64; }
    cSC4NetworkTool* HighwayTool() override { return nullptr; }
    std::int64_t Funds() override { return 0; }
    void SpendFunds(std::int64_t) override {}
    void PlaySound(std::uint32_t) override {}
    bool LoadString(std::uint32_t, std::uint32_t, cIGZString&) override { return false; }
    bool CursorPosition(int&, int&) override { return false; }
    void FlushInputMessageQueue() override {}
} g_intersectionHost;

struct BrushHost final : ITerrainScrubberHost {
    cISC4View3DWin* View() override { return nullptr; }
    cSTETerrain* Terrain() override { return nullptr; }
    bool BudgetPresent() override { return false; }
    std::int64_t Funds() override { return 0; }
    bool WithdrawFunds(std::int64_t) override { return false; }
    cIGZMessageServer2* MessageServer() override { return &g_server; }
    void StartTick(cIGZMessageTarget2*, std::uint32_t) override { Count("tick", 1); }
    void StopTick(cIGZMessageTarget2*, std::uint32_t) override { Count("tick", -1); }
    bool CursorPosition(int&, int&) override { return false; }
    bool CapsLockOn() override { return false; }
    bool ViewportPointOnPlane(int, int, float, float[3]) override { return false; }
    cISCPropertyHolder* TuningExemplar() override { return nullptr; }
} g_brushHost;
struct DemolishHost final : IDemolishToolHost {
    bool PickCell(int, int, int&, int&, float[3]) override { return false; }
    sc4::cISC4Occupant* PickOccupant(int, int, bool&) override { return nullptr; }
    bool OccupantCells(sc4::cISC4Occupant*, DemolitionCellRect&) override { return false; }
    void OccupantPosition(sc4::cISC4Occupant*, float[3]) override {}
    cSC4Lot* LotAt(int, int) override { return nullptr; }
    sc4::cISC4Occupant* LotBuilding(cSC4Lot*) override { return nullptr; }
    sc4::cISC4Occupant* NetworkOccupantAt(int, int) override { return nullptr; }
    std::uint32_t Highlight(sc4::cISC4Occupant*) override { return 0; }
    void SetHighlight(sc4::cISC4Occupant*, std::uint32_t) override {}
    bool DemolishRegion(bool, const DemolitionRegion&, std::int64_t*, sc4::cISC4Occupant*, int, int) override { return false; }
    bool DemolishOccupant(bool, sc4::cISC4Occupant*, std::int64_t*) override { return false; }
    void PayFromFunds(std::int64_t) override {}
    void SetCostIndicator(std::int64_t) override {}
    void ClearCostIndicator(bool) override {}
    void MarkCells(const DemolitionRegion&, bool) override {}
    void ClearMarkedCells() override {}
    void CreateMarkedCells() override { Count("marked cells", 1); }
    void DestroyMarkedCells() override { Count("marked cells", -1); }
} g_demolishHost;
}  // namespace

int main() {
    g_manager.cursors = &g_cursors;
    SetViewInputHost(&g_input);
    SetLocalGridHost(&g_grid);
    SetZoneToolHost(&g_zoneHost);
    SetNetworkInputToolHost(&g_networkHost);
    SetNetworkIntxToolHost(&g_intersectionHost);
    SetTerrainScrubberHost(&g_brushHost);
    SetDemolishToolHost(&g_demolishHost);
    const std::pair<const char*, std::function<cSC4ViewInputControl*()>> tools[] = {
        {"zone", [] { return new cSC4ViewInputControlZone(1); }},
        {"network", [] { return new cSC4ViewInputControlNetworkTool(0); }},
        {"intersection", [] { return new cSC4ViewInputControlNetworkIntxTool(1); }},
        {"lot", [] { return new cSC4ViewInputControlPlaceLot(0, 1, 0, false); }},   // the lot's own effects and props: sc4_viewinputcontrolplacelot_test.cpp
        {"trees", [] { return new cSC4ViewInputControlFlora(1); }},
        {"level terrain", [] { return new cSC4ViewInputControlLevelTerrain(); }},
        {"terrain brush", [] { return new cSC4ViewInputControlTerrainScrubber(1, false); }},
        {"bulldozer", [] { return new cSC4ViewInputControlDemolish(); }},
    };
    for (const auto& [name, make] : tools) {
        cSC4ViewInputControl* const tool = make();
        tool->AddRef();
        CHECK(g_held.empty() && tool->CanRestart() && tool->Init());
        const Counts once = g_held;
        CHECK(once.count("view") && once.count("window manager"));
        for (int save = 0; save < 2; ++save) {
            tool->OnMouseExit();
            tool->Deactivate();
            tool->Shutdown();
            CHECK(tool->Init());
            tool->Activate();
        }
        const bool same = g_held == once;
        tool->Shutdown();
        tool->Release();
        if (!same || !g_held.empty()) std::printf("the %s tool\n", name);
        CHECK(same && g_held.empty());
        for (const auto& [what, count] : std::exchange(g_held, {})) std::printf("  %s: %d too many\n", what.c_str(), count);
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "all tool restart tests passed", failures);
    return failures ? 1 : 0;
}
