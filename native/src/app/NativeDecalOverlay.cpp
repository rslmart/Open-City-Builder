#include "app/NativeDecalOverlay.h"

#include "app/NativeRenderProperties.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "app/NativeGroundScene.h"
#include "app/NativeModelMaker.h"
#include "app/NativeTerrainView.h"
#include "sc4/DecalEffect.h"
#include "sc4/DrawContext.h"
#include "sc4/OverlayManager.h"
#include "sc4/PackedRenderState.h"
#include "sc4/Render3D.h"
#include "sc4/ServiceLocator.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"

namespace native {
namespace {
using namespace sc4;

constexpr std::uint32_t kTextureGroup = 0x1abe787d;   // the overlay textures (FSH type 0x7ab50e44): decals, rings, the shadow mask

cSTETerrain* g_terrain = nullptr;
cSC4City* g_city = nullptr;
cSTEOverlayManager* g_managers[4] = {};
bool Debug() { static const bool on = std::getenv("SC4_DECALDEBUG") != nullptr; return on; }

// cS3DTextureBinding as the overlay manager holds it: a driver texture and its size. A generated texture owns its driver
// texture, one from the game data holds a reference.
class Texture final : public IOverlayTexture {
public:
    Texture(unsigned id, int width, int height) : id_(id), width_(width), height_(height) {}
    Texture(std::unique_ptr<FshTextureRef> file, std::uint64_t key)
        : id_(file->Id()), width_(file->Width()), height_(file->Height()), file_(std::move(file)), key_(key) {}
    ~Texture() override { if (!file_) DeleteDriverTexture(id_); }
    void AddRef() override { ++refs_; }
    void Release() override { if (--refs_ == 0) delete this; }
    int GlTextureId() const override { return static_cast<int>(id_); }
    std::uint64_t ResourceId() const override { return key_; }
    int Width() const { return width_; }
    int Height() const { return height_; }
private:
    unsigned id_;
    int width_, height_;
    std::unique_ptr<FshTextureRef> file_;
    std::uint64_t key_ = 0;
    int refs_ = 1;
};

// cIS3DTextureBindingFactory: FSH textures by key or by instance in the overlay group.
class TextureFactory final : public IOverlayTextureFactory {
public:
    void AddRef() override {}
    void Release() override {}
    IOverlayTexture* GetTexture(const cGZPersistResourceKey& key) override { return Make(key.group, key.instance); }
    IOverlayTexture* GetTexture(std::uint32_t instance) override { return Make(kTextureGroup, instance); }
    void GetTextureSize(const IOverlayTexture* texture, std::int32_t& width, std::int32_t& height) override {
        const auto* t = dynamic_cast<const Texture*>(texture);
        width = t ? t->Width() : 1;
        height = t ? t->Height() : 1;
    }
    std::uint32_t ShadowTextureGroup() override { return kTextureGroup; }
private:
    static IOverlayTexture* Make(std::uint32_t group, std::uint32_t instance) {
        auto file = std::make_unique<FshTextureRef>(group, instance);
        if (file->Id() == 0) {
            if (Debug()) std::fprintf(stderr, "decals: texture %08x/%08x missing\n", group, instance);
            return nullptr;
        }
        return new Texture(std::move(file), std::uint64_t{group} << 32 | instance);
    }
} g_factory;

class Host final : public IOverlayHost {
public:
    // the render-properties message 0xc9f775bb: the managers re-read the decal quality and the second texture stage
    cIGZMessageServer2* Messages() override { return SL::spMS2; }
    IOverlayTextureFactory* TextureFactory() override { return &g_factory; }
    IOverlayShadowService* ShadowService() override { return nullptr; }
    // cSTEOverlayManager::DoMessage i386 0x004d701e: render ints 12 (kShadowQuality) and 4 (kShadowDebug). Bool 27
    // (kUseOverlayCulling) is read by the draw pass below, which culls to the view itself (the manager's DrawOverlays is not used).
    int RenderQuality() override { return native::RenderInt(native::kRenderShadowQuality); }
    int RenderSecondTextureStage() override { return native::RenderInt(native::kRenderShadowDebug); }
    bool RenderSpatialIndexValid() override { return false; }
    int TerrainCellCountX() override { return g_terrain ? static_cast<int>(g_terrain->CellCountX()) : 0; }
    int TerrainCellCountZ() override { return g_terrain ? static_cast<int>(g_terrain->CellCountZ()) : 0; }
    float TerrainCellSize() override { return 16.0f; }
    int TerrainCellCountInRect(const cRZRect& rect) override { return std::max(0, rect.right - rect.left) * std::max(0, rect.bottom - rect.top); }
    void RedisplayTerrain(int, const cRZRect&) override {}   // the draw pass below reads the overlays every frame
    void GetTerrainCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) override {
        rowBegin = rowEnd = 0;
        colStart = colEnd = nullptr;
    }
    void DrawTerrainMeshSubset(bool, const cRZRect&, ITerrainVertBufExtn*) override {}
    void DrawWaterSurfaceSubset(bool, const cRZRect&) override {}
    void DrawMixedMeshSubset(bool, const cRZRect&) override {}
} g_host;

class EffectHost final : public IDecalEffectHost {
public:
    bool HasTerrainView() override { return g_managers[0] != nullptr; }
    cSTEOverlayManager* OverlayManager(int index) override { return index >= 0 && index < 4 ? g_managers[index] : nullptr; }
    float CityWorldSizeX() override { return g_city ? g_city->SizeX() : 0.0f; }
    float CityWorldSizeZ() override { return g_city ? g_city->SizeZ() : 0.0f; }
} g_effectHost;

// kUseOverlayCulling (render bool 27, on in retail): the original draws only the overlays its spatial index finds in the terrain's
// visible rows (SDSFindOverlaysToDraw); here the view's row tables, as the shadow pass reads them.
scene::DecalView ReadView(scene::ViewRows rows) {
    scene::DecalView view;
    view.sea = g_terrain->GetSeaLevel();
    view.snapshot = native::RenderBool(native::kRenderSnapshot);
    view.maxX = static_cast<int>(g_terrain->CellCountX());
    view.maxZ = static_cast<int>(g_terrain->CellCountZ());
    rows.known = rows.known && native::RenderBool(native::kRenderUseOverlayCulling) &&
                 rows.rowBegin < rows.rowEnd;   // tables not filled yet (before the terrain's first draw): draw everything
    view.rows = rows;
    return view;
}

// The live city as the arrays' source (render/scene/GroundArrays.h).
struct LiveDecals {
    const scene::DecalView& view;
    int culled = 0;
    std::uint32_t Slots(int layer) const {
        cSTEOverlayManager* manager = g_managers[layer - scene::kLandLayer];
        return manager ? static_cast<std::uint32_t>(manager->Overlays().size()) : 0;
    }
    const cOverlay* Overlay(int layer, std::uint32_t slot) const {
        const cOverlay& overlay = g_managers[layer - scene::kLandLayer]->Overlays()[slot];
        return overlay.freeLink == -1 ? &overlay : nullptr;
    }
    // the decal's texture, or the rendered text of a label (cISC4CachedStringTexture, DrawDecals 0x10072aa56)
    int TextureId(const cOverlay& overlay) const {
        return overlay.texture ? overlay.texture->GlTextureId() : overlay.stringTexture ? overlay.stringTexture->GlTextureId() : 0;
    }
    float Height(int x, int z) const { return g_terrain->GetAltitudeAtVertex(x, z); }
    bool Flipped(int x, int z) const { return g_terrain->IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)); }
    scene::MeshCell Mesh(int x, int z) const { return TerrainViewCellMesh(x, z); }
    void OutOfView(const cOverlay& overlay) {
        ++culled;
        static int shown = 0;
        if (!Debug() || shown++ >= 6) return;
        const int z = std::clamp(overlay.rect.top, view.rows.rowBegin, view.rows.rowEnd - 1);
        std::fprintf(stderr, "decals: outside rect %d,%d..%d,%d (row %d cols %d..%d)\n", overlay.rect.left, overlay.rect.top, overlay.rect.right,
                     overlay.rect.bottom, z, view.rows.colStart[z], view.rows.colEnd[z]);
    }
    void Visiting(int layer, std::uint32_t slot, const cOverlay& overlay, int textureId) const {
        static int listed = 0;
        if (!Debug() || std::getenv("SC4_DECALDEBUG")[0] != '2' || listed++ >= 400) return;
        std::fprintf(stderr, "decal overlay m%d #%u rect %d,%d..%d,%d alpha %.2f rgb %.2f %.2f %.2f mode %u flags %llx tex %d\n", layer - scene::kLandLayer, slot,
                     overlay.rect.left, overlay.rect.top, overlay.rect.right, overlay.rect.bottom, overlay.alpha, overlay.color[0], overlay.color[1],
                     overlay.color[2], overlay.drawMode, static_cast<unsigned long long>(overlay.flags), textureId);
        const cS3DMatrix4& m = overlay.texMatrix;   // the texture coordinates at the rect's corners
        for (int r = 0; r < 4; ++r)
            std::fprintf(stderr, "decal matrix row %d: %.5f %.5f %.5f %.5f\n", r, m.m[r][0], m.m[r][1], m.m[r][2], m.m[r][3]);
        for (int corner = 0; corner < 4; ++corner) {
            const float wx = static_cast<float>((corner & 1) ? overlay.rect.right + 1 : overlay.rect.left) * 16.0f;
            const float wz = static_cast<float>((corner & 2) ? overlay.rect.bottom + 1 : overlay.rect.top) * 16.0f;
            const float wy = g_terrain->GetAltitudeAtVertex(static_cast<int>(wx / 16.0f), static_cast<int>(wz / 16.0f));
            std::fprintf(stderr, "decal uv %d: world %.0f,%.0f -> %.3f,%.3f\n", corner, wx, wz,
                         wx * m.m[0][0] + wy * m.m[1][0] + wz * m.m[2][0] + m.m[3][0],
                         wx * m.m[0][1] + wy * m.m[1][1] + wz * m.m[2][1] + m.m[3][1]);
        }
    }
};

// SC4_SCENECHECK=1: the prepared arrays against fresh ones, draw by draw.
void CheckPrepared(const scene::DecalView& view, const scene::DecalArrays& prepared) {
    scene::DecalArrays fresh;
    LiveDecals source{view};
    scene::BuildDecals(view, source, fresh.vertices, [&](const scene::DecalDraw& draw) { fresh.draws.push_back(draw); });
    sc4::cGroundScene::Count& count = g_groundScene->decalCount;
    for (std::size_t n = 0; n < std::max(prepared.draws.size(), fresh.draws.size()); ++n) {
        const scene::DecalDraw* p = n < prepared.draws.size() ? &prepared.draws[n] : nullptr;
        const scene::DecalDraw* f = n < fresh.draws.size() ? &fresh.draws[n] : nullptr;
        if (p && f && *p == *f && std::memcmp(&prepared.vertices[p->first], &fresh.vertices[f->first], p->count * sizeof(scene::GroundVertex)) == 0) continue;
        ++count.differences;
        std::fprintf(stderr, "scenecheck: decals: picture %u batch %zu differs: prepared texture %d mode %d count %zu, fresh texture %d mode %d count %zu\n",
                     count.prepared, n, p ? p->texture : -1, p ? p->mode : -1, p ? p->count : 0, f ? f->texture : -1, f ? f->mode : -1, f ? f->count : 0);
    }
}

// DrawDecals (0x10072aa56): depth offset 2, then per enabled decal overlay its draw mode's render state, its texture (clamped, or
// repeated when the transform carries repeats), its colour and alpha; the triangles cover the overlay's cell rectangle on the
// terrain (the water managers on the water surface).
class DrawObject final : public cISC4ViewObject3D {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return --refs_; }
    void DrawViewObject(SC4DrawContext& context) override {
        if (!g_terrain || !g_managers[0]) return;
        if (!platform::OnMainThread() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal)   // a step's picture: the arrays that its ground packet makes
            return context.CallLater([](SC4DrawContext& playing) {
                if (!g_groundScene || !g_managers[0]) return;
                int drawn = 0;
                const scene::DecalArrays& decals = g_groundScene->drawing.decals;
                auto& perf = platform::groundFrameStats;
                const platform::GroundTimer upload{perf.build > 0 ? &perf.upload : nullptr};
                for (const scene::DecalDraw& decal : decals.draws) Submit(playing, decal, decals.vertices.data() + decal.first, drawn);
                Finish(playing, drawn);
            });
        scene::ViewRows rows;
        rows.known = TerrainViewCullingInfo(rows.rowBegin, rows.rowEnd, rows.colStart, rows.colEnd);
        const scene::DecalView view = ReadView(rows);
        int drawn = 0;
        const auto draw = [&](const scene::DecalDraw& decal, const scene::GroundVertex* vertices) { Submit(context, decal, vertices, drawn); };
        // The arrays the drawing prepared without the city lock (built-in mod "simthread"), when they still show the city.
        const scene::DecalArrays* prepared = g_groundScene && !Debug() ? g_groundScene->Decals(view) : nullptr;
        if (prepared) {
            if (GroundSceneCheck()) CheckPrepared(view, *prepared);
            context.LendVertices(prepared->vertices.data(), prepared->vertices.size() * sizeof(scene::GroundVertex));
            for (const scene::DecalDraw& decal : prepared->draws) draw(decal, prepared->vertices.data() + decal.first);
        } else {
            LiveDecals source{view};
            std::vector<scene::GroundVertex> triangles;
            scene::BuildDecals(view, source, triangles, [&](const scene::DecalDraw& decal) {
                draw(decal, triangles.data());
                triangles.clear();
            });
            static int reported = 0;
            if (Debug() && (reported++ < 5 || reported % 60 == 0))
                std::fprintf(stderr, "decals: %d overlays drawn, %d outside the view (rows %d..%d)\n", drawn, source.culled,
                             view.rows.known ? view.rows.rowBegin : -1, view.rows.known ? view.rows.rowEnd : -1);
        }
        Finish(context, drawn);
    }
private:
    static void Submit(SC4DrawContext& context, const scene::DecalDraw& decal, const scene::GroundVertex* vertices, int& drawn) {
        if (drawn++ == 0) {
            context.ResetModelViewTransform();
            context.SetDepthOffset(2);
        }
        context.SetRenderState(g_managers[decal.layer - scene::kLandLayer]->RenderStates()[static_cast<std::size_t>(decal.mode)]);
        context.SetTexture(decal.texture, 0);
        context.SetTexFiltering(1, 1, 0);
        context.SetTexWrapModes(decal.wrapU, decal.wrapV, 0);
        for (std::size_t n = 0; n < decal.count; n += 3000)
            context.DrawPrims(0, 11, static_cast<int>(std::min<std::size_t>(3000, decal.count - n)), vertices + n);
    }
    static void Finish(SC4DrawContext& context, int drawn) {
        if (!drawn) return;
        context.SetDepthOffset(0);
        context.SetDefaultRenderState();
    }
    std::uint32_t refs_ = 1;
};
DrawObject* g_draw = nullptr;

}  // namespace

void AttachDecalOverlays(cSC43DRender& render, cSC4City* city, cSTETerrain& terrain) {
    DetachDecalOverlays();
    g_terrain = &terrain;
    g_city = city;
    for (int index = 0; index < 4; ++index) {
        g_managers[index] = new cSTEOverlayManager(&g_host);   // one reference (the constructor's)
        // the terrain view's Init, Windows 0x0075c6bc..0x0075c6e7: (dynamic, water) = (0,0) (0,1) (1,0) (1,1)
        g_managers[index]->Init(nullptr, index >= 2, (index & 1) != 0);
    }
    SetDecalEffectHost(&g_effectHost);
    if (!g_draw) g_draw = new DrawObject();
    render.AddViewObject(g_draw, 5, 151);   // after the models and the shadows (150): draw mode 3 shows where they hide the ground
    if (Debug()) std::fprintf(stderr, "decals: four overlay managers for %dx%d cells\n", static_cast<int>(terrain.CellCountX()), static_cast<int>(terrain.CellCountZ()));
}

void DetachDecalOverlays() {
    SetDecalEffectHost(nullptr);
    for (cSTEOverlayManager*& manager : g_managers) {
        if (!manager) continue;
        manager->Shutdown();
        manager->Release();   // a decal effect still holding one keeps it alive until it stops
        manager = nullptr;
    }
    g_terrain = nullptr;
    g_city = nullptr;
}

cSTEOverlayManager* DecalOverlayManager(int index) { return index >= 0 && index < 4 ? g_managers[index] : nullptr; }

scene::DecalView NextDecalView(const scene::ViewRows& rows) { return ReadView(rows); }

IOverlayTexture* CreateFootprintTexture(int size, int marginX, int marginZ) {
    if (size <= 0) return nullptr;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(size) * static_cast<std::size_t>(size), 0u);   // 0xAARRGGBB = BGRA bytes
    auto fill = [&](std::uint32_t colour, int x0, int z0, int x1, int z1) {
        for (int z = std::max(0, z0); z < std::min(size, z1); ++z)
            for (int x = std::max(0, x0); x < std::min(size, x1); ++x) pixels[static_cast<std::size_t>(z) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)] = colour;
    };
    fill(0xffffffffu, marginX, marginZ, size - marginX, size - marginZ);
    fill(0xaaffffffu, marginX + 2, marginZ + 2, size - (marginX + 2), size - (marginZ + 2));
    const unsigned id = CreateBgraTexture(size, size, pixels.data());
    if (id == 0) return nullptr;
    return new Texture(id, size, size);
}

}  // namespace native
