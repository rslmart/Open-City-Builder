// The region view thumbnail's host (sc4/RegionViewThumbnail.h): the service locator's objects as the native application has
// them. The city view's renderer draws through the view window's renderer object (the frame loop's path: the device handed to
// the 3-D renderer, the viewport cleared, the view utilities following the camera); the snapshots read the GL driver's frame
// through the snapshot taker's color-buffer extension, which is what the driver hands out for 0xe69bfe2a.
#include "app/NativeRegionThumbnail.h"

#include <cstdio>
#include <cstdlib>

#include "app/NativeCity.h"
#include "app/NativeCitySystems.h"
#include "app/NativeCityView.h"
#include "app/NativeModelMaker.h"
#include "app/NativeSnapshot.h"
#include "gz/Buffer.h"
#include "render/gd/HostGDriver.h"
#include "sc4/DrawContext.h"
#include "sc4/LightingManager.h"
#include "sc4/ModelMaker.h"
#include "sc4/Render3D.h"
#include "sc4/RegionViewThumbnail.h"
#include "sc4/RenderProperties.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewUtilities.h"
#include "sc4/WinAnimationRecorder.h"
#include "sc4/WinMapView.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"

namespace native {
extern sc4::cSTETerrainView3D* g_terrainView;   // NativeTerrainView.cpp
namespace {

sc4::IRenderer3D* ViewRenderer() {
    sc4::cSC4View3DWin* view = CityView3DWin();
    return view ? static_cast<sc4::IRenderer3D*>(view->GetRenderer()) : nullptr;
}

struct Host final : sc4::IRegionViewThumbnailHost {
    bool CreateBuffer(cIGZBuffer** out) override {   // SL::spGS vslot 0x10: an uninitialized buffer
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        *out = buffer;
        return true;
    }
    cISC4App* App() override { return SL::spSC4; }
    sc4::cSC4City* City() override { return HostCity(); }
    sc4::cISC4View3DWin* View() override { return CityView3DWin(); }
    SC4ViewUtilities* ViewUtilities() override {
        if (SL::spViewUtilities) return SL::spViewUtilities;
        sc4::cSC43DRender* render = CityRenderer();
        return render ? render->GetViewUtilities() : nullptr;
    }
    cISC43DRender* Renderer() override { return CityRenderer(); }
    void ForceFullRedraw() override { if (sc4::IRenderer3D* renderer = ViewRenderer()) renderer->ForceFullRedraw(); }
    void Draw() override { if (sc4::IRenderer3D* renderer = ViewRenderer()) renderer->Draw(); }
    static gd::cHostGDriver* Driver() {
        sc4::cSC43DRender* render = CityRenderer();
        SC4DrawContext* context = render ? render->GetDrawContext() : nullptr;
        return context ? dynamic_cast<gd::cHostGDriver*>(context->Driver()) : nullptr;
    }
    std::uint32_t DrawCalls() override { gd::cHostGDriver* driver = Driver(); return driver ? driver->DrawCalls() : 0; }
    bool BeginFourSamples(float (&places)[4][2]) override { gd::cHostGDriver* driver = Driver(); return driver && driver->BeginFourSamples(places); }
    bool ResolveFourSamples() override { gd::cHostGDriver* driver = Driver(); return driver && driver->ResolveFourSamples(); }
    void EndFourSamples() override { if (gd::cHostGDriver* driver = Driver()) driver->EndFourSamples(); }
    void EndWholeCityModelLoads() override { if (sc4::cSC4ModelMaker* maker = CityModelMaker()) maker->EndWholeCityLoads(); }
    void CoverViewWithModels() override { NativeModelLoaderCoverView(); }
    void HoldModelViewUpdates(bool hold) override { if (sc4::cSC4ModelMaker* maker = CityModelMaker()) maker->HoldViewUpdates(hold); }
    sc4::cISC4LightingManager* LightingManager() override { return dynamic_cast<sc4::cISC4LightingManager*>(SL::spLightingManager); }
    sc4::cSC4RenderProperties* RenderProperties() override { return dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties); }
    sc4::cSTETerrainView3D* TerrainView() override { return g_terrainView; }
    sc4::cSTETerrain* Terrain() override {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Terrain) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        serializable->Release();   // the city keeps it
        return static_cast<sc4::cSTETerrain*>(serializable);
    }
    sc4::cISC4ViewManager* ViewManager() override {   // SL::ViewManager(): the view's, not referenced
        sc4::cSC4View3DWin* view = CityView3DWin();
        cIGZUnknown* unknown = view ? view->GetViewManager() : nullptr;
        if (!unknown) return nullptr;
        unknown->Release();   // the view keeps it
        return static_cast<sc4::cISC4ViewManager*>(unknown);
    }
    cIGZMessageServer2* MessageServer2() override { return SL::spMS2; }
    sc4::IWinAnimationColorBuffer* DriverColorBuffer() override {
        auto* buffer = static_cast<sc4::IWinAnimationColorBuffer*>(SnapshotColorBufferExtension(true));
        if (buffer) buffer->AddRef();
        return buffer;
    }
};

}  // namespace

bool WriteCityRegionViewThumbnail(cIGZPersistDBSegment& segment) {
    static Host host;
    const bool written = sc4::SC4WriteCityRegionViewThumbnail(&segment, host);
    if (std::getenv("SC4_DEBUG")) std::printf("save: region view thumbnail %s\n", written ? "rendered" : "NOT rendered (stock picture)");
    return written;
}

void WriteDefaultCityRegionViewThumbnail(cIGZPersistDBSegment& segment) {
    sc4::cSC4City* city = HostCity();
    sc4::SC4WriteDefaultCityRegionViewThumbnail(&segment, city ? city->GetCitySizeType() : 0);
}

}  // namespace native
