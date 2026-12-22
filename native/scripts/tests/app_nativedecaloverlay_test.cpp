// The decal overlays' draw pass (app/NativeDecalOverlay): a decal over the whole city builds only its cells in view, and
// a water decal only those of them that are not land.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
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

// Keeps the position of every vertex drawn (32 bytes each, the position first).
struct PositionDriver final : sc4test::FakeGDriver {
    std::vector<std::array<float, 3>> positions;
    const std::byte* data = nullptr;
    void InterleavedArrays(gd::eGDVertexFormat, int, const void* vertices) override { data = static_cast<const std::byte*>(vertices); }
    void DrawArrays(gd::eGDPrimType, int first, int count) override {
        for (int n = first; n < first + count; ++n) std::memcpy(positions.emplace_back().data(), data + 32 * n, 12);
    }
};

// Overlapping water decals over land, shore and water: each draws, row by row, exactly the cells of its rect (in view, when culling)
// that are not at or above the sea at all four corners, on the water surface.
static bool WaterCells(sc4::cSC43DRender& render, const sc4::cSTETerrain& terrain, sc4::cSC4RenderProperties& properties, bool cull) {
    using namespace sc4;
    const float sea = terrain.GetSeaLevel();
    properties.SetBoolValue(native::kRenderUseOverlayCulling, cull);
    std::vector<std::array<float, 3>> expected;
    const auto height = [&](int x, int z) { return terrain.GetAltitudeAtVertex(x, z); };
    const auto add = [&](int x, int z) { expected.push_back({static_cast<float>(x) * 16.0f, std::max(height(x, z), sea), static_cast<float>(z) * 16.0f}); };
    for (int index : {1, 3}) {
        auto& decals = native::DecalOverlayManager(index)->Overlays();
        for (std::uint32_t i = 0; i < decals.size(); ++i) {
            const cOverlay& overlay = decals[i];
            for (int z = std::max(overlay.rect.top, cull ? 5 : 0); z < std::min(overlay.rect.bottom + 1, cull ? 8 : 16); ++z)
                for (int x = std::max(overlay.rect.left, cull ? 5 : 0); x < std::min(overlay.rect.right + 1, cull ? 11 : 16); ++x) {
                    if (height(x, z) >= sea && height(x + 1, z) >= sea && height(x, z + 1) >= sea && height(x + 1, z + 1) >= sea) continue;
                    if (terrain.IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)))
                        add(x, z), add(x + 1, z), add(x, z + 1), add(x + 1, z), add(x + 1, z + 1), add(x, z + 1);
                    else
                        add(x, z), add(x + 1, z), add(x + 1, z + 1), add(x, z), add(x + 1, z + 1), add(x, z + 1);
                }
        }
    }
    PositionDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render.ViewObjects(list)) info.object->DrawViewObject(context);
    const bool ok = !expected.empty() && driver.positions == expected;
    if (!ok) std::printf("FAIL: water decals, culling %d: %zu vertices, expected %zu\n", cull, driver.positions.size(), expected.size());
    return ok;
}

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
    const std::uint32_t whole = native::DecalOverlayManager(0)->AddDecal(100u, cS3DVector2{128.0f, 128.0f}, 256.0f, 0.0f);
    sc4test::FakeGDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) info.object->DrawViewObject(context);
    bool ok = driver.drawArrayCalls == 1 && driver.lastDrawCount == 3 * (3 + 3) * 6;   // a row's three cells and three of margin, two triangles each
    if (!ok) std::printf("FAIL: %d draws, %d vertices in the last\n", driver.drawArrayCalls, driver.lastDrawCount);

    native::DecalOverlayManager(0)->RemoveOverlay(whole);
    cSTETerrain::Statics().maxTerrainHeight = 1000.0f;   // the default is under the sea level: no land
    const float sea = terrain.GetSeaLevel();
    for (int z = 0; z <= 16; ++z)   // land to the left, a slanted shore, water to the right; from row 12 on land at the sea level
        for (int x = 0; x <= 16; ++x) terrain.SetAltitudeAtVertex(x, z, z >= 12 ? sea : sea + 4.0f * static_cast<float>(4 + z / 2 - x));
    for (int z = 0; z < 16; ++z)   // both diagonals, cell by cell
        for (int x = (z & 1); x < 16; x += 2) terrain.FlipInternalTriangulation(x, z, true);
    for (int index : {1, 3}) {   // the lower one first, so that the rows are not reached in order; the last one lies on land
        cSTEOverlayManager& manager = *native::DecalOverlayManager(index);
        manager.AddDecal(101u, cS3DVector2{100.0f, 150.0f}, 120.0f, 0.0f);
        manager.AddDecal(102u, cS3DVector2{128.0f, 128.0f}, 256.0f, 0.0f);
        manager.AddDecal(103u, cS3DVector2{90.0f, 60.0f}, 90.0f, 0.0f);
        manager.AddDecal(104u, cS3DVector2{24.0f, 24.0f}, 16.0f, 0.0f);
    }
    ok = WaterCells(*render, terrain, properties, true) && ok;
    ok = WaterCells(*render, terrain, properties, false) && ok;
    for (int x : {9, 10})   // the next frame sees an island and a pond
        for (int z : {6, 7}) terrain.SetAltitudeAtVertex(x, z, sea + 8.0f);
    terrain.SetAltitudeAtVertex(6, 13, sea - 3.0f);
    ok = WaterCells(*render, terrain, properties, true) && ok;
    ok = WaterCells(*render, terrain, properties, false) && ok;
    native::DetachDecalOverlays();
    render->Release();
    SL::spRenderProperties = nullptr;
    if (ok) std::printf("app_nativedecaloverlay passed\n");
    return ok ? 0 : 1;
}
