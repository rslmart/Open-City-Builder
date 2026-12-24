// The bulldozer's services on the native application (cSC4ViewInputControlDemolish's IDemolishToolHost): the terrain and
// occupant picks of the city view, the lot map, the demolition utility (NativeDemolition.cpp), the budget, and the marked
// cells drawn through the zone overlay's highlight cells in the draw context's highlight colours 9 (can go) and 10 (cannot).
#include "app/NativeDemolishTool.h"
#include "platform/ToolEvents.h"
#include "platform/Unwired.h"

#include "sc4/NetworkOccupant.h"
#include "sc4/PropOccupant.h"
#include "sc4/DrawContext.h"
#include "sc4/PackedRenderState.h"
#include "sc4/Render3D.h"
#include "app/NativeCity.h"
#include "app/NativeCityView.h"
#include "app/NativeDemolition.h"
#include "app/NativeZoneDeveloperHost.h"
#include "s3d/ModelInstance.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/Lot.h"
#include "sc4/OccupantManager.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewInputControlDemolish.h"
#include "sc4/WinMapView.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"
#include "sc4/cSC4City.h"

namespace native {
extern sc4::cSTETerrainView3D* g_terrainView;                 // app/NativeTerrainView.cpp
sc4::IWinMapViewMarkedCells* NativeCreateMarkedCells();          // app/NativeMarkedCells.cpp
bool NativeAddMarkedCells(sc4::IWinMapViewMarkedCells* cells);
bool NativeRemoveMarkedCells(sc4::IWinMapViewMarkedCells* cells);
namespace {
using namespace sc4;

constexpr std::uint32_t kIIDOccupant = 0x26bb767e;      // cISC4Occupant
constexpr std::uint32_t kIIDSignpost = 0x4b44fbe2;
constexpr std::uint32_t kIIDPowerPole = 0xa8c86142;

cSC4View3DWin* g_view = nullptr;

cIGZUnknown* Component(CityComponent c) {
    cSC4City* city = HostCity();
    return city ? city->GetComponent(c) : nullptr;
}
cISC4OccupantManager* Occupants() {
    cIGZUnknown* object = Component(CityComponent::OccupantManager);
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
    auto* manager = static_cast<cISC4OccupantManager*>(raw);
    manager->Release();
    return manager;
}
cSC4BudgetSimulator* Budget() {
    cIGZUnknown* object = Component(CityComponent::BudgetSimulator);
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    auto* out = serializable->GetGZCLSID() == kGZCLSID_cSC4BudgetSimulator ? static_cast<cSC4BudgetSimulator*>(serializable) : nullptr;
    serializable->Release();
    return out;
}
sc4::cISC4Occupant* AsOccupant(cIGZUnknown* object) {   // one reference
    void* raw = nullptr;
    return object && object->QueryInterface(kIIDOccupant, &raw) ? static_cast<sc4::cISC4Occupant*>(raw) : nullptr;
}
// The city's terrain (component Terrain, interface 0xab953253).
cSTETerrain* NativeCityTerrain() {
    cIGZUnknown* object = Component(CityComponent::Terrain);
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* terrain = static_cast<cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
    static_cast<cIGZSerializable*>(raw)->Release();
    return terrain;
}

// cSC4DemolishableOccupantFilter (bulldozer-tool.md 1.1, Mac i386 0x006fa8d4): flora, buildings, power poles and network
// pieces that CanRemove(2) allows (at view level 3 not the surface networks, flags 0x1f4f); props only when they are signposts.
class DemolishableFilter final : public sc4::cSC4OccupantFilter {
public:
    bool IsOccupantIncluded(sc4::cISC4Occupant* occupant) override {
        const std::uint32_t type = occupant->GetType();
        if (type == 0xa823821eu) {
            void* raw = nullptr;
            if (!occupant->QueryInterface(sc4::kGZIID_cISC4PropOccupant, &raw) || !raw) return false;
            auto* prop = static_cast<sc4::cISC4PropOccupant*>(raw);
            const bool signpost = prop->GetPropType() == 0xab72fbb3u;
            prop->Release();
            return signpost;
        }
        if (type != 0x74758926u && type != 0x278128a0u && type != 0x2890d4deu && type != 0xc772bf98u) return false;
        bool allowed = true;
        if (g_view && g_view->GetCurrentViewLevel() == 3) {   // spView3D vslot 0x58 (i386)
            auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);   // the original asks for 0xa821ef94
            if (network && (network->GetNetworkFlag() & 0x1f4fu) != 0) allowed = false;
        }
        return occupant->CanRemove(2) && allowed;
    }
};

}  // namespace

sc4::cSC4OccupantFilter* NativeDemolishableFilter() {
    auto* filter = new DemolishableFilter();
    filter->AddRef();
    return filter;
}

namespace {

class Host final : public IDemolishToolHost {
public:
    bool PickCell(int x, int y, int& cellX, int& cellZ, float position[3]) override {
        cSC4City* city = HostCity();
        if (!g_view || !city || !g_view->PickTerrain(x, y, position, false)) return false;
        city->PositionToCell(position[0], position[2], cellX, cellZ);
        return true;
    }
    // i386 0x002e34a6: the renderer's pick with the tool's cSC4DemolishableOccupantFilter.
    sc4::cISC4Occupant* PickOccupant(int x, int y, bool& signpost) override {
        signpost = false;
        s3d::cIS3DModelInstance* model = nullptr;
        sc4::cSC43DRender* render = CityRenderer();
        sc4::cSC4OccupantFilter* filter = NativeDemolishableFilter();
        const bool hit = render && render->Pick(x, y, filter, model) && model;
        filter->Release();
        if (!hit) return nullptr;
        sc4::cISC4Occupant* occupant = AsOccupant(model->GetOwner());
        model->Release();
        if (!occupant) return nullptr;
        void* raw = nullptr;
        if (occupant->QueryInterface(kIIDSignpost, &raw) && raw) {
            signpost = true;
            static_cast<cIGZUnknown*>(raw)->Release();
        }
        return occupant;
    }
    // Port (built-in mod "simthread"): a click from the tools' queue is followed by its move at once, before a step has taken the demolished
    // models out of the renderer's grid: the move's pick would find them, and a resting pointer would mark nothing anew.
    void ShowDemolished() override {
        sc4::cSC43DRender* render = CityRenderer();
        if (render && platform::ToolEventQueue().Handling()) render->RemoveBeforePick();
    }
    bool OccupantCells(sc4::cISC4Occupant* occupant, DemolitionCellRect& out) override {
        void* raw = nullptr;
        if (occupant->QueryInterface(kIIDPowerPole, &raw) && raw) {   // a power pole takes its own cell
            static_cast<cIGZUnknown*>(raw)->Release();
            float p[3] = {};
            occupant->GetPosition(p);
            out = DemolitionCellRect{static_cast<int>(p[0] / 16.0f), static_cast<int>(p[2] / 16.0f), static_cast<int>(p[0] / 16.0f), static_cast<int>(p[2] / 16.0f)};
            return true;
        }
        SC4CellRect cells{};
        occupant->GetBoundingCityCells(cells);   // occupant vslot 0x2c
        out = DemolitionCellRect{cells.x0, cells.z0, cells.x1, cells.z1};
        return true;
    }
    void OccupantPosition(sc4::cISC4Occupant* occupant, float out[3]) override { occupant->GetPosition(out); }
    cSC4Lot* LotAt(int x, int z) override { return NativeLotAtCell(x, z, false); }
    sc4::cISC4Occupant* LotBuilding(cSC4Lot* lot) override { return AsOccupant(lot->GetBuilding()); }
    sc4::cISC4Occupant* NetworkOccupantAt(int x, int z) override {
        cISC4OccupantManager* occupants = Occupants();
        sc4::cISC4Occupant* occupant = nullptr;
        return occupants && occupants->GetFirstOccupantByStandardCityCell(occupant, x, z, 0xc772bf98u) ? occupant : nullptr;
    }
    std::uint32_t Highlight(sc4::cISC4Occupant* occupant) override { return occupant->GetHighlight(); }
    void SetHighlight(sc4::cISC4Occupant* occupant, std::uint32_t highlight) override { occupant->SetHighlight(static_cast<int>(highlight), false); }
    bool DemolishRegion(bool commit, const DemolitionRegion& region, std::int64_t* cost, sc4::cISC4Occupant* clicked, int x, int y) override {
        return native::DemolishRegion(commit, region, 1, 1, false, cost, clicked, x, y);
    }
    bool DemolishOccupant(bool commit, sc4::cISC4Occupant* occupant, std::int64_t* cost) override { return native::DemolishOccupant(commit, occupant, 1, cost); }
    void PayFromFunds(std::int64_t cost) override {
        if (cSC4BudgetSimulator* budget = Budget()) budget->SetTotalFunds(budget->GetTotalFunds() - cost);
    }
    void SetCostIndicator(std::int64_t cost) override { if (g_view) g_view->SetCostIndicator(static_cast<std::uint32_t>(cost)); }
    void ClearCostIndicator(bool force) override { if (g_view) g_view->ClearCostIndicator(force); }
    // The control's SC4MarkedCellView (Windows 0x004b8ab0 / 0x004b93b0 / 0x004b8f30).
    void CreateMarkedCells() override {
        if (marked_) return;
        marked_ = NativeCreateMarkedCells();
        marked_->SetShouldIgnoreDepthBuffer(false);
        cSTETerrain* terrain = NativeCityTerrain();
        marked_->SetShouldUseWaterAltitude(terrain && terrain->GetWaterSurfaceDisplayState());   // terrain vslot 0x14c
        marked_->Init();
        marked_->SetCellSize(16.0f, 16.0f);
        NativeAddMarkedCells(marked_);
        if (g_terrainView) g_terrainView->SetAutomaticCellCursorUpdateStatus(false);   // terrain view vslot 0x28
        // the draw context's highlight colours 5, 6, 9 and 10 (control +0x98 / +0xa8 / +0xb8 / +0xc8)
        sc4::cSC43DRender* render = CityRenderer();
        const SC4DrawContext* context = render ? render->GetDrawContext() : nullptr;
        static constexpr int kIndex[4] = {5, 6, 9, 10};
        for (int i = 0; i < 4; ++i) {
            const bool have = context && context->HighlightColors().size() > static_cast<std::size_t>(kIndex[i]);
            colors_[i] = have ? context->HighlightColors()[static_cast<std::size_t>(kIndex[i])] : cS3DVector4{1.0f, 1.0f, 1.0f, 1.0f};
        }
    }
    void DestroyMarkedCells() override {
        if (!marked_) return;
        NativeRemoveMarkedCells(marked_);
        marked_->Shutdown();
        delete marked_;
        marked_ = nullptr;
    }
    void MarkCells(const DemolitionRegion& region, bool valid) override {
        if (!marked_) return;
        marked_->SetCellColor(&colors_[valid ? 2 : 3].x);
        marked_->SetCellColorDepthInvert(&colors_[valid ? 0 : 1].x);
        marked_->ClearMarkedCells();
        for (int x = region.bounds.x0; x <= region.bounds.x1; ++x)
            for (int z = region.bounds.z0; z <= region.bounds.z1; ++z)
                if (region.Contains(x, z)) marked_->AddMarkedCell(x, z);
    }
    void ClearMarkedCells() override {
        if (!marked_) return;
        marked_->ClearMarkedCells();
    }

private:
    sc4::IWinMapViewMarkedCells* marked_ = nullptr;
    cS3DVector4 colors_[4];   // hidden-part colours for a possible / impossible demolition, then the two cell colours
} g_host;

}  // namespace

void InstallDemolishTool(cSC4View3DWin& view) {
    g_view = &view;
    SetDemolishToolHost(&g_host);
}

cSC4ViewInputControl* CreateDemolishTool() { return new cSC4ViewInputControlDemolish(); }

}  // namespace native
