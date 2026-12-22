// The terrain view's four overlay managers (app/NativeDecalOverlay): which of them are dynamic, as cSTETerrainView3D::Init
// 0x10074d0df..0x10074d132 marks them (land, water, dynamic land, dynamic water), and what a region thumbnail frame draws of them.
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

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// The parts of the model maker and the terrain view the overlays call: every texture exists, its driver texture is its instance.
namespace native {
unsigned int FshTextureId(unsigned int, unsigned int instance) { return instance; }
bool FshTextureSize(unsigned int, unsigned int, int& width, int& height) { width = height = 64; return true; }
unsigned int CreateBgraTexture(int, int, const void*) { return 0; }
void DeleteDriverTexture(unsigned int) {}
bool TerrainViewCullingInfo(int&, int&, const std::int32_t*&, const std::int32_t*&) { return false; }   // draw everything
}  // namespace native

int main() {
    using namespace sc4;
    cSC4RenderProperties properties;
    SL::spRenderProperties = &properties;
    cSTETerrain terrain;
    CHECK(terrain.Init(16, 16));
    alignas(cSC4City) static std::byte city[sizeof(cSC4City)] = {};   // only its address is kept: no decal effect runs here
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, reinterpret_cast<cSC4City&>(city), terrain);

    for (int index = 0; index < 4; ++index) {
        cSTEOverlayManager* manager = native::DecalOverlayManager(index);
        CHECK(manager && manager->IsDynamic() == (index >= 2));
    }

    // One decal in the static land manager and one in the dynamic one: the city's frame draws both, a thumbnail's frame
    // (kRenderSnapshot) only the static one (DrawOverlays 0x100727ef8).
    native::DecalOverlayManager(0)->AddDecal(100u, cS3DVector2{64.0f, 64.0f}, 32.0f, 0.0f);
    native::DecalOverlayManager(2)->AddDecal(102u, cS3DVector2{128.0f, 128.0f}, 32.0f, 0.0f);
    cISC4ViewObject3D* object = nullptr;
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) object = info.object;
    CHECK(object != nullptr);
    sc4test::FakeGDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    if (object) {
        object->DrawViewObject(context);
        CHECK(driver.drawArrayCalls == 2);
        properties.SetBoolValue(native::kRenderSnapshot, true);
        driver.drawArrayCalls = 0;
        object->DrawViewObject(context);
        CHECK(driver.drawArrayCalls == 1);
        CHECK(driver.lastTexture == 100u);
    }

    native::DetachDecalOverlays();
    render->Release();
    SL::spRenderProperties = nullptr;
    if (failures == 0) std::printf("all native decal overlay tests passed\n");
    return failures == 0 ? 0 : 1;
}
