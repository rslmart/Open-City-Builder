// The terrain view's four overlay managers (app/NativeDecalOverlay): which of them are dynamic, as cSTETerrainView3D::Init
// 0x10074d0df..0x10074d132 marks them (land, water, dynamic land, dynamic water), what a region thumbnail frame draws of them, and
// that a frame builds the cells of a decal that are in view and not the ones far from it, a water decal only those with water.
#include <utility>
#include <atomic>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "jobs/ParallelRunner.h"
#include "app/NativeDecalOverlay.h"
#include "app/NativeGroundScene.h"
#include "app/NativeModelMaker.h"
#include "app/NativeRenderProperties.h"
#include "app/NativeTerrainView.h"
#include "fake_gdriver.h"
#include "sc4/DrawContext.h"
#include "sc4/OverlayManager.h"
#include "sc4/Render3D.h"
#include "sc4/cSTETerrain.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// The parts of the model maker and the terrain view the overlays call: every texture exists, its driver texture is its instance.
namespace native {
unsigned int FshTextureId(unsigned int, unsigned int instance) { return instance; }
int fileTextures = 0;   // references held
struct TextureBinding { unsigned int id; };
FshTextureRef::FshTextureRef(std::uint32_t, std::uint32_t instance) : binding_(new TextureBinding{instance}) { ++fileTextures; }
FshTextureRef::~FshTextureRef() { --fileTextures; delete binding_; }
unsigned int FshTextureRef::Id() const { return binding_->id; }
int FshTextureRef::Width() const { return 64; }
int FshTextureRef::Height() const { return 64; }
unsigned int CreateBgraTexture(int, int, const void*) { return 0; }
void DeleteDriverTexture(unsigned int) {}
// The view's row tables: none (draw everything) until a test sets them. Rows outside rowBegin..rowEnd are never to be read.
bool viewKnown = false;
int viewRowBegin = 0, viewRowEnd = 0;
std::vector<std::int32_t> viewColStart, viewColEnd;
scene::MeshCell TerrainViewCellMesh(int, int) { return {}; }   // no raised lots, nothing hidden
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
    std::vector<std::byte> bytes;                  // every draw: its texture, count and whole vertices
    void InterleavedArrays(gd::eGDVertexFormat format, int stride, const void* data) override {
        FakeGDriver::InterleavedArrays(format, stride, data);
        data_ = static_cast<const std::byte*>(data);
    }
    void DrawArrays(gd::eGDPrimType primitive, int first, int count) override {
        FakeGDriver::DrawArrays(primitive, first, count);
        const std::uint32_t head[2] = {lastTexture, static_cast<std::uint32_t>(count)};
        const auto* h = reinterpret_cast<const std::byte*>(head);
        bytes.insert(bytes.end(), h, h + sizeof head);
        bytes.insert(bytes.end(), data_ + 32 * first, data_ + 32 * (first + count));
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
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, nullptr, terrain);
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
    terrain.FlipInternalTriangulation(10, 5, true);   // a cell of the water
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, nullptr, terrain);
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
                        // the terrain's own two triangles, on the water too
                        if (terrain.IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)))
                            add(x, z), add(x + 1, z), add(x, z + 1), add(x + 1, z), add(x + 1, z + 1), add(x, z + 1);
                        else
                            add(x, z), add(x + 1, z), add(x + 1, z + 1), add(x, z), add(x + 1, z + 1), add(x, z + 1);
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

// A land decal lies on the terrain's own triangles: each of its triangles is one of those the terrain view's index table has for the cell
// (SetTriangleIndicesForCell 0x10074f376), with the usual diagonal and with the flipped one. (The meteor's crater had half of every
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
    CellDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    CHECK(object != nullptr);
    if (object) object->DrawViewObject(context);
    CHECK(driver.positions.size() >= 6 * 16);
    int flippedCells = 0;
    for (std::size_t n = 0; n + 6 <= driver.positions.size(); n += 6) {
        const int x = driver.cells[n / 6].x, z = driver.cells[n / 6].z;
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

// A label's rendered text: the texture is made when it is asked for (sc4/GlyphTextureManager.h), here a new number each time it was dropped.
struct Label final : sc4::IOverlayStringTexture {
    mutable int id = 0, asked = 0;
    static inline int made = 500;
    int refs = 1;
    void AddRef() override { ++refs; }
    void Release() override { --refs; }
    void GetSize(std::int32_t& width, std::int32_t& height) const override { width = 64; height = 16; }
    int GlTextureId() const override { CHECK(!jobs::InParallelChunk()); ++asked; return id ? id : id = ++made; }
};

// As PrepareScene does it: marked as preparing a picture, so any read of the city aborts.
void PrepareGround(sc4::cGroundScene& ground) {
    platform::CityFreePart part;
    ground.drawing.Prepare();
}

// The ground's scene (built-in mod "simthread"): whatever changes, the picture is the serial path's to the byte. A change before the
// packet is in the prepared arrays; one after it makes that picture a live one, and the next is prepared again.
void TestPrepared() {
    using namespace sc4;
    cSTETerrain terrain;
    terrain.AddRef();
    CHECK(terrain.Init(64, 64));
    const float sea = terrain.GetSeaLevel();
    for (int z = 0; z <= 64; ++z)
        for (int x = 0; x <= 64; ++x) terrain.SetAltitudeAtVertex(x, z, sea + (x % 7 < 3 ? -3.0f : 2.0f));
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, nullptr, terrain);
    cISC4ViewObject3D* object = nullptr;
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) object = info.object;
    CHECK(object != nullptr);
    if (!object) return;
    CellDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    native::viewKnown = true;
    native::viewRowBegin = 10;
    native::viewRowEnd = 50;
    native::viewColStart.assign(64, 5);
    native::viewColEnd.assign(64, 40);
    Label label;
    cSTEOverlayManager* managers[4];
    for (int n = 0; n < 4; ++n) managers[n] = native::DecalOverlayManager(n);
    std::uint32_t ids[8] = {};
    for (int n = 0; n < 4; ++n) ids[n] = managers[n]->AddDecal(100u + static_cast<std::uint32_t>(n), cS3DVector2{300.0f, 300.0f + 20.0f * static_cast<float>(n)}, 90.0f, 0.1f);
    const std::uint32_t text = managers[0]->AddDecal(&label, cS3DVector2{400.0f, 400.0f}, 64.0f, 0.0f);
    const std::uint32_t ring = managers[2]->AddRingDecal(110u, cS3DVector2{400.0f, 400.0f}, 200.0f, 0.0f);
    {
        native::g_groundScene = new cGroundScene(terrain, {nullptr, managers[0], managers[1], managers[2], managers[3]});
        cGroundScene& ground = *native::g_groundScene;
        const auto extract = [&] {
            scene::ViewRows r;
            r.known = native::TerrainViewCullingInfo(r.rowBegin, r.rowEnd, r.colStart, r.colEnd);
            ground.Extract({}, native::NextDecalView(r), nullptr);
        };
        const auto next = [&] {
            extract();
            PrepareGround(ground);
        };
        std::vector<std::byte> before;
        const auto draw = [&](bool prepared) {
            const unsigned was = ground.decalCount.prepared;
            driver.bytes.clear();
            object->DrawViewObject(context);
            const std::vector<std::byte> drawn = driver.bytes;
            native::g_groundScene = nullptr;
            driver.bytes.clear();
            object->DrawViewObject(context);
            native::g_groundScene = &ground;
            const bool good = drawn == driver.bytes && !drawn.empty() && (ground.decalCount.prepared == was + 1) == prepared && ground.decalCount.differences == 0;
            if (!good) std::printf("scene: same %d, prepared %d, wanted %d (%s)\n", drawn == driver.bytes, ground.decalCount.prepared == was + 1, prepared, ground.decalCount.cause);
            before = drawn;
            return good;
        };
        const auto change = [&](const char* cause, auto&& fn) {
            const std::vector<std::byte> old = before;
            fn(0);
            next();
            bool good = draw(true) && before != old;
            next();
            fn(1);
            good = draw(false) && std::strcmp(ground.decalCount.cause, cause) == 0 && good;
            next();
            return draw(true) && good;
        };
        next();
        CHECK(draw(true));
        const cS3DVector2 to[2] = {{330.0f, 350.0f}, {360.0f, 310.0f}};
        for (int n = 0; n < 4; ++n) {
            cSTEOverlayManager& manager = *managers[n];
            CHECK(change("overlays", [&](int k) { manager.MoveDecal(ids[n], to[k]); }));
            CHECK(change("overlays", [&](int k) { manager.SetOverlayAlpha(ids[n], k ? 0.7f : 0.3f); }));
            CHECK(change("overlays", [&](int k) { manager.SetOverlayColor(ids[n], cS3DVector3{0.5f, k ? 1.0f : 0.0f, 0.25f}); }));
            CHECK(change("overlays", [&](int k) { manager.SetOverlayEnabled(ids[n], k != 0); }));
            CHECK(change("overlays", [&](int k) { ids[4 + k] = manager.AddDecal(120u, to[k], 40.0f, 0.0f); }));
            CHECK(change("overlays", [&](int k) { manager.RemoveOverlay(ids[4 + k]); }));
        }
        CHECK(change("overlays", [&](int k) { managers[2]->MoveDecal(ring, to[k]); }));
        CHECK(change("terrain", [&](int k) { terrain.SetAltitudeAtVertex(20 + k, 20, sea + 9.0f); }));
        CHECK(change("terrain", [&](int k) { terrain.FlipInternalTriangulation(20 + static_cast<std::uint32_t>(k), 20, true); }));
        CHECK(change("view", [&](int k) { native::viewColEnd[20] = k ? 30 : 20; }));
        // a label's texture was dropped and is made anew with another number
        label.id = 0;
        next();
        CHECK(draw(true));
        label.id = 0;
        CHECK(draw(false) && std::strcmp(ground.decalCount.cause, "texture") == 0);
        next();
        CHECK(draw(true));
        // and is kept while the label is shown, in every picture, also outside the view
        managers[0]->MoveDecal(text, cS3DVector2{960.0f, 960.0f});
        for (int n = 0; n < 3; ++n) {
            label.asked = 0;
            next();
            CHECK(label.asked > 0 && draw(true));
        }
        // equal values written again are no change, and nothing is built for them
        const unsigned builds = ground.drawing.decalBuilds;
        managers[1]->SetOverlayAlpha(ids[1], 0.7f);
        CHECK(draw(true));
        next();
        CHECK(draw(true) && ground.drawing.decalBuilds == builds);
        // everything anew while the last full copy still waits: it is held back, and what changed meanwhile comes with the next
        const auto all = [&] { managers[0]->Init(nullptr, false, false); };
        all();
        extract();
        const std::size_t one = ground.drawing.link.WaitingBytes();
        const std::uint64_t resets = ground.drawing.link.Resets();
        const std::vector<std::byte> old = before;
        terrain.SetAltitudeAtVertex(20, 20, sea + 14.0f);
        managers[1]->MoveDecal(ids[1], cS3DVector2{310.0f, 330.0f});
        all();
        extract();
        CHECK(ground.drawing.link.WaitingBytes() == one && ground.drawing.link.Resets() == resets);
        PrepareGround(ground);
        CHECK(draw(false));
        next();
        CHECK(draw(true) && before != old && ground.drawing.link.Resets() == resets + 1);
        managers[0]->RemoveOverlay(text);
        for (int n = 0; n < 3; ++n) next();
        delete native::g_groundScene;
        native::g_groundScene = nullptr;
    }
    native::DetachDecalOverlays();
    CHECK(label.refs == 1);   // the scene's references went with it
    native::viewKnown = false;
    render->Release();
}

// What the first copy of a 512-cell city takes in the stream, and a picture in which nothing changed.
void TestStreamSize() {
    using namespace sc4;
    cSTETerrain terrain;
    terrain.AddRef();
    CHECK(terrain.Init(512, 512));
    struct Texture final : IOverlayTexture {
        void AddRef() override {}
        void Release() override {}
        int GlTextureId() const override { return 1; }
    } texture;
    cSTEOverlayManager manager;
    const cS3DMatrix4 matrix;
    for (int n = 0; n < 20000; ++n) manager.AddOverlay(&texture, cRZRect{1, 1, 2, 2}, matrix, kOverlayFlagShadow);
    cGroundScene ground(terrain, {&manager, nullptr, nullptr, nullptr, nullptr});
    ground.Extract({}, {}, nullptr);
    const std::size_t first = ground.drawing.link.WaitingBytes();
    PrepareGround(ground);
    ground.Extract({}, {}, nullptr);
    CHECK(ground.drawing.link.WaitingBytes() == 0 && ground.drawing.link.Resets() == 1);
    terrain.SetAltitude(terrain.GetVertIndex(300, 300), 77.0f);
    ground.Extract({}, {}, nullptr);
    CHECK(ground.drawing.link.WaitingBytes() > 0 && ground.drawing.link.WaitingBytes() < 10000);   // one tile: its heights and their water
    std::printf("a 512-cell city's heights and 20000 shadows: %zu bytes\n", first);
}

// What a changing city sends of its overlays, every value in the order it comes: a city of moving shadows, decals that are recoloured,
// removed and put in free slots, a label, and ground that is raised.
std::vector<std::byte> SentOverlays() {
    using namespace sc4;
    struct Texture final : IOverlayTexture {
        int id = 0, refs = 1;
        mutable std::atomic<bool> elsewhere{false};   // looked at by a part of a pass
        void AddRef() override { CHECK(!jobs::InParallelChunk()); ++refs; }
        void Release() override { --refs; }
        int GlTextureId() const override {
            if (jobs::InParallelChunk()) elsewhere = true;
            return id;
        }
    };
    cSTETerrain terrain;
    terrain.AddRef();
    CHECK(terrain.Init(64, 64));
    std::vector<Texture> textures(7);
    for (int n = 0; n < 7; ++n) textures[static_cast<std::size_t>(n)].id = 40 + n;
    Label label;
    Label::made = 500;
    std::vector<std::byte> sent;
    {
        cSTEOverlayManager shadows, decals;
        const auto rect = [](int n) { return cRZRect{n % 60, n / 60 % 60, n % 60 + 2, n / 60 % 60 + 2}; };
        const auto add = [&](cSTEOverlayManager& manager, int n, std::uint64_t flags) {
            cS3DMatrix4 matrix;
            matrix.m[3][0] = static_cast<float>(n);
            return manager.AddOverlay(&textures[static_cast<std::size_t>(n % 7)], rect(n), matrix, flags);
        };
        std::vector<std::uint32_t> ids;
        for (int n = 0; n < 900; ++n) ids.push_back(add(shadows, n, kOverlayFlagShadow));
        for (int n = 0; n < 100; ++n) add(decals, n, kOverlayFlagDecal);
        const std::uint32_t text = decals.AddDecal(&label, cS3DVector2{400.0f, 400.0f}, 64.0f, 0.0f);
        cGroundScene ground(terrain, {&shadows, &decals, nullptr, nullptr, nullptr});
        const auto put = [&](const auto& value) {
            const auto* bytes = reinterpret_cast<const std::byte*>(&value);
            sent.insert(sent.end(), bytes, bytes + sizeof value);
        };
        const auto overlay = [&](const scene::GroundResource* r) {
            put(r != nullptr);
            if (!r) return;
            put(r->kind);
            if (r->kind != scene::GroundResource::Kind::Overlay) return;
            const auto& o = *static_cast<const scene::OverlayResource*>(r);
            put(o.layer), put(o.drawMode), put(o.slot), put(o.textureId), put(o.flags), put(o.rect), put(o.texMatrix), put(o.shadowMatrix), put(o.alpha), put(o.color);
            put(o.texture != nullptr), put(o.text != nullptr);
        };
        for (std::uint64_t picture = 1; picture <= 8; ++picture) {
            for (int n = 0; n < 900; n += picture % 2 ? 1 : 3) {   // the traffic
                cOverlay& moved = shadows.Overlays()[ids[static_cast<std::size_t>(n)]];
                if (moved.freeLink != -1) continue;
                shadows.RemoveOverlay(ids[static_cast<std::size_t>(n)]);
                if (n % 50 != 7) ids[static_cast<std::size_t>(n)] = add(shadows, n + static_cast<int>(picture), kOverlayFlagShadow);
            }
            for (std::uint32_t id = 0; id < 40; ++id) decals.SetOverlayAlpha(id, id % 4 ? 0.1f * static_cast<float>(picture) : 1.0f);   // equal ones too
            if (picture == 3) label.id = 0;
            if (picture == 5) decals.RemoveOverlay(text);
            terrain.SetAltitude(terrain.GetVertIndex(static_cast<int>(picture) * 6, 20), 77.0f);
            ground.Extract({}, {}, nullptr);
            CHECK(ground.drawing.link.Acquire(picture, [&](const scene::GroundResource* before, const scene::GroundResource* now) { overlay(before), overlay(now); }));
            ground.drawing.link.FinishPicture(picture - 1);
        }
    }
    CHECK(label.refs == 1 && textures[3].elsewhere == (jobs::ParallelWidth() >= 3));
    for (const Texture& texture : textures) CHECK(texture.refs == 1);
    return sent;
}

// Looked at on several threads, the overlays are sent as by one: the same bytes in the same order.
void TestCopiedInParts() {
    const std::vector<std::byte> alone = SentOverlays();
    const std::size_t part = std::exchange(sc4::stepCopyPart, std::size_t{16});
    for (const std::size_t workers : {2u, 4u}) {   // two: too few, the caller does it alone
        jobs::JobSystem pool(workers);
        jobs::SetParallelPool(&pool);
        CHECK(SentOverlays() == alone);
        jobs::SetParallelPool(nullptr);
        pool.WaitIdle();
    }
    sc4::stepCopyPart = part;
    CHECK(alone.size() > 100000);
}
}  // namespace

int main() {
    using namespace sc4;
    setenv("SC4_SCENECHECK", "1", 1);
    cSC4RenderProperties properties;
    SL::spRenderProperties = &properties;
    cSTETerrain terrain;
    CHECK(terrain.Init(16, 16));
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachDecalOverlays(*render, nullptr, terrain);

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

    CHECK(native::fileTextures > 0);
    native::DetachDecalOverlays();
    render->Release();
    CHECK(native::fileTextures == 0);   // the decals gave their textures back
    properties.SetBoolValue(native::kRenderSnapshot, false);
    properties.SetBoolValue(native::kRenderUseOverlayCulling, true);
    TestCellsInView();
    TestWaterCells();
    TestLandTriangles();
    TestPrepared();
    TestStreamSize();
    TestCopiedInParts();
    SL::spRenderProperties = nullptr;
    if (failures == 0) std::printf("all native decal overlay tests passed\n");
    return failures == 0 ? 0 : 1;
}
