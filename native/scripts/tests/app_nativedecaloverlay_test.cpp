// The terrain view's overlay managers' drawing (app/NativeDecalOverlay): a decal lies on the terrain's own triangles.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>

#include "app/NativeDecalOverlay.h"
#include "app/NativeModelMaker.h"
#include "app/NativeTerrainView.h"
#include "fake_gdriver.h"
#include "sc4/DrawContext.h"
#include "sc4/OverlayManager.h"
#include "sc4/Render3D.h"
#include "sc4/RenderProperties.h"
#include "sc4/ServiceLocator.h"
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

namespace {
class PositionDriver final : public sc4test::FakeGDriver {
public:
    std::vector<std::array<float, 3>> positions;   // every vertex drawn (32 bytes each, its position first)
    void InterleavedArrays(gd::eGDVertexFormat format, int stride, const void* data) override {
        FakeGDriver::InterleavedArrays(format, stride, data);
        data_ = static_cast<const std::byte*>(data);
    }
    void DrawArrays(gd::eGDPrimType primitive, int first, int count) override {
        FakeGDriver::DrawArrays(primitive, first, count);
        for (int n = 0; n < count; ++n) std::memcpy(positions.emplace_back().data(), data_ + 32 * (first + n), 12);
    }
private:
    const std::byte* data_ = nullptr;
};

// A land decal lies on the terrain's own triangles: each of its triangles is one of those the terrain view's index table has for the cell
// (Windows 0x00752af0, Mac 0x10074f376), with the usual diagonal and with the flipped one. (The meteor's crater had half of every
// uneven cell under the ground.)
void TestLandTriangles() {
    using namespace sc4;
    cSTETerrain terrain;
    CHECK(terrain.Init(16, 16));
    terrain.SetAltitudeAtVertex(5, 5, terrain.GetAltitudeAtVertex(5, 5) - 8.0f);   // a crater
    terrain.FlipInternalTriangulation(4, 5, true);
    terrain.FlipExternalTriangulation(5, 4, true);
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, nullptr, terrain);
    native::DecalOverlayManager(0)->AddDecal(100u, cS3DVector2{80.0f, 80.0f}, 64.0f, 0.0f);
    cISC4ViewObject3D* object = nullptr;
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) object = info.object;
    PositionDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    CHECK(object != nullptr);
    if (object) object->DrawViewObject(context);
    CHECK(driver.positions.size() >= 6 * 16);
    int flippedCells = 0;
    for (std::size_t n = 0; n + 6 <= driver.positions.size(); n += 6) {
        const int x = static_cast<int>(driver.positions[n][0] / 16.0f), z = static_cast<int>(driver.positions[n][2] / 16.0f);
        const bool flipped = (x == 4 && z == 5) || (x == 5 && z == 4);
        flippedCells += flipped;
        // corners as bits: 1 (x, z), 2 (x + 1, z), 4 (x, z + 1), 8 (x + 1, z + 1)
        unsigned triangles[2] = {};
        for (std::size_t k = 0; k < 6; ++k) {
            const auto& p = driver.positions[n + k];
            const int dx = static_cast<int>(p[0] / 16.0f) - x, dz = static_cast<int>(p[2] / 16.0f) - z;
            triangles[k / 3] |= 1u << (dx + 2 * dz);
            CHECK(p[1] == terrain.GetAltitudeAtVertex(x + dx, z + dz));
        }
        CHECK(std::min(triangles[0], triangles[1]) == (flipped ? 7u : 11u) && std::max(triangles[0], triangles[1]) == (flipped ? 14u : 13u));
    }
    CHECK(flippedCells == 2);
    native::DetachDecalOverlays();
    render->Release();
}

}  // namespace

int main() {
    sc4::cSC4RenderProperties properties;
    SL::spRenderProperties = &properties;
    TestLandTriangles();
    SL::spRenderProperties = nullptr;
    std::puts(failures ? "app_nativedecaloverlay FAIL" : "app_nativedecaloverlay ok");
    return failures ? 1 : 0;
}
