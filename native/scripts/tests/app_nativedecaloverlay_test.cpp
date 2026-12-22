// The decal overlays' draw pass (app/NativeDecalOverlay): a decal over the whole city builds only its cells in view.
#include <cstddef>
#include <cstdio>
#include <vector>

#include "app/NativeDecalOverlay.h"
#include "app/NativeModelMaker.h"
#include "app/NativeRenderProperties.h"
#include "app/NativeTerrainView.h"
#include "fake_gdriver.h"
#include "sc4/DrawContext.h"
#include "sc4/OverlayManager.h"
#include "sc4/Render3D.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"

namespace native {   // the parts of the model maker and the terrain view the pass calls; in view: columns 6..8 of rows 5..7
unsigned int FshTextureId(unsigned int, unsigned int instance) { return instance; }
bool FshTextureSize(unsigned int, unsigned int, int& width, int& height) { width = height = 64; return true; }
unsigned int CreateBgraTexture(int, int, const void*) { return 0; }
void DeleteDriverTexture(unsigned int) {}
bool TerrainViewCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) {
    static const std::vector<std::int32_t> starts(16, 6), ends(16, 9);
    rowBegin = 5, rowEnd = 8, colStart = starts.data(), colEnd = ends.data();
    return true;
}
}  // namespace native

int main() {
    using namespace sc4;
    cSC4RenderProperties properties;
    SL::spRenderProperties = &properties;
    properties.SetBoolValue(native::kRenderUseOverlayCulling, true);
    cSTETerrain terrain;
    terrain.Init(16, 16);
    alignas(cSC4City) static std::byte city[sizeof(cSC4City)] = {};   // only its address is kept
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, reinterpret_cast<cSC4City&>(city), terrain);
    native::DecalOverlayManager(0)->AddDecal(100u, cS3DVector2{128.0f, 128.0f}, 256.0f, 0.0f);
    sc4test::FakeGDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) info.object->DrawViewObject(context);
    const bool ok = driver.drawArrayCalls == 1 && driver.lastDrawCount == 3 * (3 + 3) * 6;   // a row's three cells and three of margin, two triangles each
    std::printf("%s: %d draws, %d vertices in the last\n", ok ? "app_nativedecaloverlay passed" : "FAIL", driver.drawArrayCalls, driver.lastDrawCount);
    native::DetachDecalOverlays();
    render->Release();
    SL::spRenderProperties = nullptr;
    return ok ? 0 : 1;
}
