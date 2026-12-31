// The native IRender3DHost (started from scripts/gen_stub_hosts.py's neutral host, now hand edited and skipped by the
// generator): the renderer listens on the game's message server for the camera's zoom / rotation changes, and picks the
// terrain through the city's terrain view. The lighting manager, the render properties and the settings are still the
// renderer's own defaults.
#include <string>
#include <vector>
#include "app/CalloutView.h"
#include "app/NativeCity.h"
#include "app/NativeGroundScene.h"
#include "app/NativeLighting.h"
#include "app/NativeModelMaker.h"
#include "app/NativeTerrainView.h"
#include "sc4/Exemplar.h"
#include "sc4/ModelMaker.h"
#include "sc4/Render3D.h"
#include "sc4/RenderProperties.h"
#include "sc4/ServiceLocator.h"
#include "sc4/TerrainWalks.h"
#include "sc4/WinMiniMap.h"
#include "sc4/WinProcs.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"
#include "render/scene/CityBase.h"

namespace native {
// ReadProperties (Windows 0x007c5f40), for the city and the region renderer alike: SL::spRM GetResource({0x6534284a,
// 0x690f693f, 0x4a639ef2}, 0xa52160f5), the exemplar's property holder with the highlight colors 0xea639fb1.. (kept for
// the process, as the resource cache keeps it).
sc4::cISCPropertyHolder* RenderHighlightProperties() {
    static sc4::cISCResExemplar* exemplar = nullptr;
    if (!exemplar) {
        void* raw = nullptr;
        const cGZPersistResourceKey key{0x6534284a, 0x690f693f, 0x4a639ef2};
        if (!SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        exemplar = static_cast<sc4::cISCResExemplar*>(raw);
    }
    return exemplar->AsISCPropertyHolder();
}
extern sc4::cSTETerrainView3D* g_terrainView;   // NativeTerrainView.cpp
namespace {
using namespace sc4;
struct StubRender3D final : IRender3DHost {
    void RegisterStaticShutdown(bool (*function)(void*), void* context) override {}
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    sc4::cISCPropertyHolder* RenderPropertyHolder() override { return RenderHighlightProperties(); }
    IS4LightingManager* CreateLightingManager() override { return CreateNativeLightingManager(); }
    IRender3DSettings* Settings() override { return {}; }
    // SL::spRenderProperties: the application's render property set; Init takes its own reference
    sc4::cSC4RenderProperties* RenderProperties() override { return dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties); }
    bool PickTerrainView(const float* origin, const float* direction, float* out, bool includeWater) override {
        const auto live = [&](float* at) { return !GroundIsAway() && g_terrainView && g_terrainView->Pick(origin, direction, at, includeWater); };
        const auto painted = PaintedGround();
        if (!painted) return live(out);
        int cell[2];
        const bool hit = PickCells(*painted, origin, direction, out, includeWater, cell);
        CheckPick(hit, out, live);
        return hit;
    }
    bool ReadyTerrainForPicture(sc4::cSC43DRender& render) override { CalloutView::FollowView(render.ViewPlace()); return ReadyTerrainView(render); }
    void FollowGroundCopy() override { if (!sc4::cSTETerrainView3D::Follows()) FollowStepGround(); }
    void FollowDrawnView(sc4::cSC43DRender& render) override { CalloutView::FollowView(render.ViewPlace()); native::FollowDrawnView(render); }
    void BuildDrawnGround() override { native::BuildDrawnGround(); }
    void DrawnViewChanged() override {
        sc4::cSC4CompassWinProc::RefreshShown();
        sc4::cSC4WinMiniMap::RefreshShown();
    }
    void GroundChanges(scene::CityBase& base) override {
        if (g_terrainView && g_terrainView->Terrain()) g_terrainView->CompareGround(base.ground, [&base](int x, int z) { base.GroundChanged(x, z); });
    }
    void FinishViewModels() override { NativeModelLoaderFinishView(); }
    void FinishModelWalks() override { native::FinishModelWalks(); }
    bool ViewModelsIn() override { return NativeModelLoaderPictureCovered(); }
    bool TurnWaits() override { return CityModelMaker() && CityModelMaker()->TurnWaits(); }
    bool IsOldModel(s3d::cIS3DModelInstance* model) override {
        void* occupant = nullptr;
        cIGZUnknown* const owner = model->GetOwner();
        if (!owner || !owner->QueryInterface(kGZIID_cISC4Occupant, &occupant) || !occupant) return false;
        const bool old = CityModelMaker()->HasOldModels(static_cast<cISC4Occupant*>(occupant));
        static_cast<cISC4Occupant*>(occupant)->Release();
        return old;
    }
    bool CityCellCounts(int& x, int& z) override {
        if (const auto painted = PaintedGround()) {
            x = painted->CellsX();
            z = painted->CellsZ();
            return true;
        }
        sc4::cSC4City* city = HostCity();
        if (!city) return false;
        x = city->CellCountX();
        z = city->CellCountZ();
        return true;
    }
    bool CitySize(float& x, float& z) override {
        sc4::cSC4City* city = HostCity();
        if (!city) return false;
        x = city->SizeX();
        z = city->SizeZ();
        return true;
    }
    // The city's terrain (SL::spTerrain is the city's terrain component, class cSTETerrain behind iid 0xab953253).
    static sc4::cSTETerrain* Terrain() {
        sc4::cSC4City* city = GroundIsAway() ? nullptr : HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Terrain) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        serializable->Release();
        return static_cast<sc4::cSTETerrain*>(serializable);
    }
    bool TerrainHeights(float& low, float& high) override {   // for a step, and for a picture without the city
        if (const auto painted = platform::OnMainThread() ? PaintedGround() : std::nullopt) return low = painted->in.lowest, high = painted->in.highest, true;
        const sc4::cSTETerrain* t = Terrain();
        if (t) low = t->MinHeight(), high = t->MaxHeight();
        return t != nullptr;
    }
    bool HasTerrain() override { return PaintedGround() || Terrain() != nullptr; }
    float TerrainAltitudeAtVertex(int x, int z) override {
        if (const auto painted = PaintedGround())
            return x >= 0 && z >= 0 && x <= painted->CellsX() && z <= painted->CellsZ() ? painted->Altitude(x, z) : 0.0f;
        sc4::cSTETerrain* t = Terrain();
        return t ? t->GetAltitudeAtVertex(x, z) : 0.0f;
    }
};
}  // namespace

void InstallRender3DStub() { static StubRender3D s; sc4::SetRender3DHost(&s); }

}  // namespace native
