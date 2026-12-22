// The model shadows' overlay manager (app/NativeShadowOverlay): a building's shadow is drawn in the city's frame and, as the
// original's (static land manager 0, CreateOccupantShadow 0x100313fdb), in a region thumbnail's frame.
#include <cstdio>

#include "app/NativeDecalOverlay.h"
#include "app/NativeModelMaker.h"
#include "app/NativeRenderProperties.h"
#include "app/NativeShadowOverlay.h"
#include "app/NativeTerrainView.h"
#include "fake_gdriver.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/CellTextureModel.h"
#include "sc4/DrawContext.h"
#include "sc4/LightingManager.h"
#include "sc4/ModelMaker.h"
#include "sc4/Render3D.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/cSTETerrain.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static cSC4LightingManager* g_lighting = nullptr;
namespace native {
cSC4LightingManager* LightingManager();
cSC4LightingManager* LightingManager() { return g_lighting; }
unsigned int FshTextureId(unsigned int, unsigned int) { return 9; }   // the soft-edge mask
bool TerrainViewCullingInfo(int&, int&, const std::int32_t*&, const std::int32_t*&) { return false; }   // draw everything
cSTEOverlayManager* DecalOverlayManager(int) { return nullptr; }   // no pre-built pieces' shadows here
}  // namespace native

namespace {

// 16 x 16 flat cells of 16 m.
struct FlatTerrain final : ILightingTerrain {
    void AddRef() override {}
    void Release() override {}
    bool IsInitialized() override { return true; }
    float CellSize() override { return 16.0f; }
    int CellCountX() override { return 16; }
    int CellCountZ() override { return 16; }
    void GetAltitudes(const SC4RectInt& rect, float* out, std::ptrdiff_t rowStride, std::ptrdiff_t colStride) override {
        for (int z = rect.top; z <= rect.bottom; ++z)
            for (int x = rect.left; x <= rect.right; ++x) out[(z - rect.top) * rowStride + (x - rect.left) * colStride] = 0.0f;
    }
    void TerrainNormal(float, float, cS3DVector3& out) override { out = {0.0f, 1.0f, 0.0f}; }
    void DoLighting(const SC4RectInt&) override {}
    void RedisplayTerrain(bool, bool, const SC4RectInt&, std::uint32_t) override {}
};

struct LightHost final : ILightingHost {
    FlatTerrain terrain;
    cSC4RenderProperties properties;
    cSCPropertyHolder* holder = new cSCPropertyHolder();
    LightHost() { holder->AddRef(); }
    ~LightHost() override { holder->Release(); }
    cISCPropertyHolder* LightingProperties() override { holder->AddRef(); return holder; }
    cIGZMessageServer2* MessageServer() override { return nullptr; }
    ILightingTerrain* TerrainMap() override { return &terrain; }
    ILightingTerrain* Terrain() override { return &terrain; }
    SC4ViewUtilities* ViewUtilities() override { return nullptr; }
    cSC4RenderProperties* RenderProperties() override { return &properties; }
    int CurrentSeasonMonth() override { return 3; }
    void ForceFullRedraw() override {}
    ILightingColorMap* CreateColorMap(std::uint32_t) override { return nullptr; }
    bool OccupantHasNetworkFlag(cISC4Occupant*, std::uint32_t) override { return false; }
};

}  // namespace

int main() {
    LightHost host;
    SL::spRenderProperties = &host.properties;
    cSCPropertyHelp::SetPropertyValue(host.holder, kLightingPropSunDirection, 45.0f);
    cSCPropertyHelp::SetPropertyValue(host.holder, kLightingPropSunPitch, 30.0f);
    cSC4LightingManager lighting(&host);
    CHECK(lighting.Init());
    cRZMessage2Standard changed;
    changed.SetType(kLightingMessageTerrainChanged);
    lighting.DoMessage(&changed);
    lighting.DoZoomAndRotationChange(0, 0);
    g_lighting = &lighting;

    cSTETerrain terrain;
    CHECK(terrain.Init(16, 16));
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachShadowOverlay(*render, terrain);

    // A 16 m wall in the middle of the city casts one shadow.
    const std::uint32_t frame = 7;
    const CellTextureBinding binding{&frame, 1, false};
    const cS3DVector3 points[4] = {{-8.0f, 0.0f, 0.0f}, {8.0f, 0.0f, 0.0f}, {-8.0f, 16.0f, 0.0f}, {8.0f, 16.0f, 0.0f}};
    const cS3DVector2 uvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}};
    cS3DBoundingBox box;
    box.min[0] = 120.0f; box.min[1] = 0.0f; box.min[2] = 128.0f;
    box.max[0] = 136.0f; box.max[1] = 16.0f; box.max[2] = 128.0f;
    cS3DTransform transform;
    transform.translation[0] = transform.translation[2] = 128.0f;
    transform.flags |= nS3D::kTransformTranslation;
    IShadowOverlay* overlay = native::TheShadowOverlay();
    CHECK(overlay != nullptr);
    CHECK(overlay && overlay->AddShadow(reinterpret_cast<std::uint64_t>(&binding), 4, points, uvs, box, transform) != 0xffffffffu);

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
        CHECK(driver.drawArrayCalls == 1 && driver.lastDrawCount > 0);
        const int cityVertices = driver.lastDrawCount;
        host.properties.SetBoolValue(native::kRenderSnapshot, true);
        driver.drawArrayCalls = driver.lastDrawCount = 0;
        object->DrawViewObject(context);
        CHECK(driver.drawArrayCalls == 1 && driver.lastDrawCount == cityVertices);
    }

    native::DetachShadowOverlay();
    render->Release();
    g_lighting = nullptr;
    CHECK(lighting.Shutdown());
    SL::spRenderProperties = nullptr;
    if (failures == 0) std::printf("all native shadow overlay tests passed\n");
    return failures == 0 ? 0 : 1;
}
