// The terrain view's four overlay managers (app/NativeDecalOverlay): which of them are dynamic, as cSTETerrainView3D::Init
// 0x10074d0df..0x10074d132 marks them (land, water, dynamic land, dynamic water), what a region thumbnail frame draws of them, and
// that a frame builds the cells of a decal that are in view and not the ones far from it, a water decal only those with water.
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

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// The parts of the model maker and the terrain view the overlays call: every texture exists, its driver texture is its instance.
namespace native {
unsigned int FshTextureId(unsigned int, unsigned int instance) { return instance; }
bool FshTextureSize(unsigned int, unsigned int, int& width, int& height) { width = height = 64; return true; }
unsigned int CreateBgraTexture(int, int, const void*) { return 0; }
void DeleteDriverTexture(unsigned int) {}
// The view's row tables: none (draw everything) until a test sets them. Rows outside rowBegin..rowEnd are never to be read.
bool viewKnown = false;
int viewRowBegin = 0, viewRowEnd = 0;
std::vector<std::int32_t> viewColStart, viewColEnd;
bool TerrainViewCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) {
    rowBegin = viewRowBegin;
    rowEnd = viewRowEnd;
    colStart = viewColStart.data();
    colEnd = viewColEnd.data();
    return viewKnown;
}
}  // namespace native

namespace {
// One drawn cell: the texture bound for it and the cell of its first vertex (a cell is two triangles, 6 vertices of 32 bytes).
struct Cell {
    std::uint32_t texture;
    int x, z;
    bool operator==(const Cell&) const = default;
};
class CellDriver final : public sc4test::FakeGDriver {
public:
    std::vector<Cell> cells;
    std::vector<std::array<float, 3>> positions;   // every vertex
    void InterleavedArrays(gd::eGDVertexFormat format, int stride, const void* data) override {
        FakeGDriver::InterleavedArrays(format, stride, data);
        data_ = static_cast<const std::byte*>(data);
    }
    void DrawArrays(gd::eGDPrimType primitive, int first, int count) override {
        FakeGDriver::DrawArrays(primitive, first, count);
        for (int n = 0; n < count; ++n) std::memcpy(positions.emplace_back().data(), data_ + 32 * (first + n), 12);
        for (int n = 0; n < count; n += 6) {
            float position[3];
            std::memcpy(position, data_ + 32 * (first + n), sizeof position);
            cells.push_back({lastTexture, static_cast<int>(position[0] / 16.0f), static_cast<int>(position[2] / 16.0f)});
        }
    }
private:
    const std::byte* data_ = nullptr;
};
bool InView(const Cell& c) {
    return c.z >= native::viewRowBegin && c.z < native::viewRowEnd && c.x >= native::viewColStart[static_cast<std::size_t>(c.z)] &&
           c.x < native::viewColEnd[static_cast<std::size_t>(c.z)];
}

// The frame with the view's tables draws, in the same order, every cell in view of the frame without them, and at most two
// cells of margin at either end of a row more. Returns the cells it built.
std::size_t CheckView(cISC4ViewObject3D& object, SC4DrawContext& context, CellDriver& driver) {
    native::viewKnown = false;
    driver.cells.clear();
    object.DrawViewObject(context);
    std::vector<Cell> expected;
    for (const Cell& c : driver.cells)
        if (InView(c)) expected.push_back(c);
    native::viewKnown = true;
    driver.cells.clear();
    object.DrawViewObject(context);
    std::vector<Cell> inView;
    for (const Cell& c : driver.cells) {
        if (InView(c)) inView.push_back(c);
        else CHECK(InView({0, c.x + 2, c.z}) || InView({0, c.x - 2, c.z}));
    }
    CHECK(!expected.empty());
    CHECK(inView == expected);
    return driver.cells.size();
}

// A 64-cell city under water, so that a water decal builds every cell it visits: a decal over the whole city in each of the water
// managers and small ones that come into view by being added, moved, resized and left by a removal, in a slanted view.
void TestCellsInView() {
    using namespace sc4;
    cSTETerrain terrain;
    CHECK(terrain.Init(64, 64));
    for (int z = 0; z <= 64; ++z)
        for (int x = 0; x <= 64; ++x) terrain.SetAltitudeAtVertex(x, z, terrain.GetSeaLevel() - 10.0f);
    alignas(cSC4City) static std::byte city[sizeof(cSC4City)] = {};
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, reinterpret_cast<cSC4City&>(city), terrain);
    cISC4ViewObject3D* object = nullptr;
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) object = info.object;
    CHECK(object != nullptr);
    if (!object) return;
    CellDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();

    native::viewRowBegin = 20;
    native::viewRowEnd = 30;
    native::viewColStart.assign(64, -1000000);   // a read outside the rows shows as cells far outside the view
    native::viewColEnd.assign(64, 1000000);
    for (int z = 20; z < 30; ++z) {
        native::viewColStart[static_cast<std::size_t>(z)] = z;
        native::viewColEnd[static_cast<std::size_t>(z)] = z + 8;
    }
    for (int index : {1, 3}) {   // static and dynamic
        cSTEOverlayManager& manager = *native::DecalOverlayManager(index);
        const std::uint32_t whole = manager.AddDecal(100u, cS3DVector2{512.0f, 512.0f}, 1024.0f, 0.0f);
        CHECK(CheckView(*object, context, driver) <= 10u * (8u + 3u));   // of 4,096: the view's cells and the margin
        const std::uint32_t added = manager.AddDecal(101u, cS3DVector2{26.0f * 16.0f, 22.0f * 16.0f}, 48.0f, 0.0f);
        const std::uint32_t moved = manager.AddDecal(102u, cS3DVector2{960.0f, 960.0f}, 32.0f, 0.0f);
        const std::uint32_t resized = manager.AddDecal(103u, cS3DVector2{26.0f * 16.0f, 40.0f * 16.0f}, 32.0f, 0.0f);
        const auto drawn = [&](std::uint32_t texture) {
            for (const Cell& c : driver.cells)
                if (c.texture == texture && InView(c)) return true;
            return false;
        };
        CheckView(*object, context, driver);
        CHECK(drawn(101u) && !drawn(102u) && !drawn(103u));
        manager.MoveDecal(moved, cS3DVector2{30.0f * 16.0f, 26.0f * 16.0f});
        cDecalInfo info;
        manager.DecalInfo(resized, &info);
        info.width = 40.0f * 16.0f;   // now reaches the rows in view
        manager.UpdateDecalInfo(resized, info);
        CheckView(*object, context, driver);
        CHECK(drawn(101u) && drawn(102u) && drawn(103u));
        manager.RemoveOverlay(added);
        CheckView(*object, context, driver);
        CHECK(!drawn(101u) && drawn(102u) && drawn(103u));
        const std::uint32_t reused = manager.AddDecal(104u, cS3DVector2{26.0f * 16.0f, 22.0f * 16.0f}, 48.0f, 0.0f);   // in the slot the removed one left
        CheckView(*object, context, driver);
        CHECK(drawn(104u));
        for (std::uint32_t id : {whole, moved, resized, reused}) manager.RemoveOverlay(id);
    }
    native::viewKnown = false;
    native::DetachDecalOverlays();
    render->Release();
}

// Water decals over land, shore and water, some overlapping: each draws exactly the cells of its rect in view that are not at or
// above the sea at all four corners, row by row, on the water surface; again after the view and the terrain change.
void TestWaterCells() {
    using namespace sc4;
    cSTETerrain::Statics().maxTerrainHeight = 1000.0f;   // the default is under the sea level: no land
    cSTETerrain terrain;
    CHECK(terrain.Init(16, 16));
    const float sea = terrain.GetSeaLevel();
    for (int z = 0; z <= 16; ++z)   // land to the left, a slanted shore, water to the right; rows 12.. are land, but for a pond of one vertex
        for (int x = 0; x <= 16; ++x) terrain.SetAltitudeAtVertex(x, z, z >= 12 ? sea : sea + 4.0f * static_cast<float>(4 + z / 2 - x));
    terrain.SetAltitudeAtVertex(3, 14, sea - 1.0f);
    alignas(cSC4City) static std::byte city[sizeof(cSC4City)] = {};
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, reinterpret_cast<cSC4City&>(city), terrain);
    cISC4ViewObject3D* object = nullptr;
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) object = info.object;
    CHECK(object != nullptr);
    if (!object) return;
    CellDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    // the lower ones first, so that the rows are not reached in order; the last one lies on land
    for (int index : {1, 3}) {
        cSTEOverlayManager& manager = *native::DecalOverlayManager(index);
        manager.AddDecal(100u, cS3DVector2{100.0f, 190.0f}, 120.0f, 0.0f);
        manager.AddDecal(101u, cS3DVector2{128.0f, 128.0f}, 256.0f, 0.0f);
        manager.AddDecal(102u, cS3DVector2{90.0f, 60.0f}, 70.0f, 0.0f);
        manager.AddDecal(103u, cS3DVector2{24.0f, 24.0f}, 16.0f, 0.0f);
    }
    const auto check = [&] {
        std::vector<std::array<float, 3>> expected;
        const auto height = [&](int x, int z) { return terrain.GetAltitudeAtVertex(x, z); };
        const auto add = [&](int x, int z) { expected.push_back({static_cast<float>(x) * 16.0f, std::max(height(x, z), sea), static_cast<float>(z) * 16.0f}); };
        for (int index : {1, 3}) {
            auto& slots = native::DecalOverlayManager(index)->Overlays();
            for (std::uint32_t i = 0; i < slots.size(); ++i) {
                const cOverlay& overlay = slots[i];
                if (overlay.freeLink != -1) continue;
                for (int z = std::max(0, overlay.rect.top); z < std::min(16, overlay.rect.bottom + 1); ++z)
                    for (int x = std::max(0, overlay.rect.left); x < std::min(16, overlay.rect.right + 1); ++x) {
                        const auto row = static_cast<std::size_t>(z);
                        if (native::viewKnown && (z < native::viewRowBegin || z >= native::viewRowEnd || x < native::viewColStart[row] - 1 ||
                                                  x >= native::viewColEnd[row] + 2)) continue;
                        if (height(x, z) >= sea && height(x + 1, z) >= sea && height(x, z + 1) >= sea && height(x + 1, z + 1) >= sea) continue;
                        add(x, z), add(x + 1, z), add(x, z + 1), add(x + 1, z), add(x + 1, z + 1), add(x, z + 1);
                    }
            }
        }
        driver.cells.clear();
        driver.positions.clear();
        object->DrawViewObject(context);
        CHECK(!expected.empty());
        CHECK(driver.positions == expected);
        for (const Cell& c : driver.cells) CHECK(c.texture != 103u);
    };
    native::viewKnown = false;
    check();
    native::viewKnown = true;
    native::viewRowBegin = 3;
    native::viewRowEnd = 15;
    native::viewColStart.assign(16, 0);
    native::viewColEnd.assign(16, 0);
    for (int z = 3; z < 15; ++z) {
        native::viewColStart[static_cast<std::size_t>(z)] = z / 2;
        native::viewColEnd[static_cast<std::size_t>(z)] = z / 2 + 6;
    }
    check();
    terrain.SetAltitudeAtVertex(9, 6, sea + 8.0f);   // the next frame sees an island and a lake
    terrain.SetAltitudeAtVertex(10, 6, sea + 8.0f);
    terrain.SetAltitudeAtVertex(9, 7, sea + 8.0f);
    terrain.SetAltitudeAtVertex(10, 7, sea + 8.0f);
    terrain.SetAltitudeAtVertex(6, 13, sea - 3.0f);
    check();
    native::viewKnown = false;
    native::DetachDecalOverlays();
    render->Release();
}
}  // namespace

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
    properties.SetBoolValue(native::kRenderSnapshot, false);
    properties.SetBoolValue(native::kRenderUseOverlayCulling, true);
    TestCellsInView();
    TestWaterCells();
    SL::spRenderProperties = nullptr;
    if (failures == 0) std::printf("all native decal overlay tests passed\n");
    return failures == 0 ? 0 : 1;
}
