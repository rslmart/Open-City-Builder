#include "app/NativeDecalOverlay.h"

#include "app/NativeRenderProperties.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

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

// cS3DTextureBinding as the overlay manager holds it: a driver texture and its size. A generated texture owns its driver texture.
class Texture final : public IOverlayTexture {
public:
    Texture(unsigned id, int width, int height, bool owned) : id_(id), width_(width), height_(height), owned_(owned) {}
    ~Texture() override { if (owned_) DeleteDriverTexture(id_); }
    void AddRef() override { ++refs_; }
    void Release() override { if (--refs_ == 0) delete this; }
    int GlTextureId() const override { return static_cast<int>(id_); }
    int Width() const { return width_; }
    int Height() const { return height_; }
private:
    unsigned id_;
    int width_, height_;
    bool owned_;
    int refs_ = 1;
};

// cIS3DTextureBindingFactory: FSH textures by key or by instance in the overlay group (the driver textures are cached for the process).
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
        int width = 0, height = 0;
        if (!FshTextureSize(group, instance, width, height)) {
            if (Debug()) std::fprintf(stderr, "decals: texture %08x/%08x missing\n", group, instance);
            return nullptr;
        }
        return new Texture(FshTextureId(group, instance), width, height, false);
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

// V3F_C4UB_2T2F (the shadow pass's format; the second set is unused here).
struct Vertex { float x, y, z; std::uint8_t rgba[4]; float u, v, u1, v1; };

std::uint8_t Byte(float value) { return static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); }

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
        const int maxX = static_cast<int>(g_terrain->CellCountX()), maxZ = static_cast<int>(g_terrain->CellCountZ());
        const float sea = g_terrain->GetSeaLevel();
        bool begun = false;
        int drawn = 0, culled = 0;
        std::vector<Vertex> triangles;
        // kUseOverlayCulling (render bool 27, on in retail): the original draws only the overlays its spatial index finds in the
        // terrain's visible rows (SDSFindOverlaysToDraw); here the view's row tables, as the shadow pass reads them.
        int rowBegin = 0, rowEnd = 0;
        const std::int32_t* colStart = nullptr;
        const std::int32_t* colEnd = nullptr;
        const bool cull = native::RenderBool(native::kRenderUseOverlayCulling) && TerrainViewCullingInfo(rowBegin, rowEnd, colStart, colEnd) &&
                          rowBegin < rowEnd;   // tables not filled yet (before the terrain's first draw): draw everything
        const auto inView = [&](const cRZRect& r) {
            const int top = std::max(r.top, rowBegin), bottom = std::min(r.bottom + 1, rowEnd);
            for (int z = top; z < bottom; ++z)
                if (colStart[z] - 1 <= r.right && r.left <= colEnd[z] + 1) return true;   // a cell of margin: either end may be inclusive
            return false;
        };
        // The cells of a row a water manager's decal covers, left to right: those in view that are not land at all four corners.
        // (The original draws its water mesh there, clipped to the decal and the view's columns, 0x10074c446; over land that mesh
        // is under the terrain.) Found once a frame for all decals, a row when the first of them reaches it.
        struct WaterRow { std::size_t begin = 0, end = 0; bool found = false; };
        std::vector<WaterRow> waterRows;
        std::vector<int> waterCells;
        const auto waterRow = [&](int z) {
            if (waterRows.empty()) waterRows.resize(static_cast<std::size_t>(maxZ));
            WaterRow& row = waterRows[static_cast<std::size_t>(z)];
            if (row.found) return row;
            row.found = true;
            row.begin = waterCells.size();
            const auto dry = [&](int x) { return g_terrain->GetAltitudeAtVertex(x, z) >= sea && g_terrain->GetAltitudeAtVertex(x, z + 1) >= sea; };
            const int xBegin = cull ? std::max(0, colStart[z] - 1) : 0, xEnd = cull ? std::min(maxX, colEnd[z] + 2) : maxX;
            bool left = xBegin < xEnd && dry(xBegin);
            for (int x = xBegin; x < xEnd; ++x) {
                const bool right = dry(x + 1);
                if (!left || !right) waterCells.push_back(x);
                left = right;
            }
            row.end = waterCells.size();
            return row;
        };
        // kRenderSnapshot (the region view thumbnail's frames): Windows DrawOverlays 0x00738a50 draws nothing for a dynamic
        // manager (2 and 3), and DrawDecals 0x00736790 takes only the smooth decals (mask 0x91 instead of 0x11).
        const bool snapshot = native::RenderBool(native::kRenderSnapshot);
        const std::uint32_t mask = snapshot ? 0x91u : 0x11u;
        for (int index = 0; index < 4; ++index) {
            cSTEOverlayManager* manager = g_managers[index];
            if (!manager || (snapshot && manager->IsDynamic())) continue;
            const bool water = (index & 1) != 0;
            auto& slots = manager->Overlays();
            for (std::uint32_t i = 0; i < slots.size(); ++i) {
                const cOverlay& overlay = slots[i];
                if (overlay.freeLink != -1 || (overlay.flags & mask) != mask) continue;   // DrawDecals' mask
                // the decal's texture, or the rendered text of a label (cISC4CachedStringTexture, DrawDecals 0x10072aa56)
                const int textureId = overlay.texture ? overlay.texture->GlTextureId() : overlay.stringTexture ? overlay.stringTexture->GlTextureId() : 0;
                if (!textureId) continue;
                if (cull && !inView(overlay.rect)) {
                    static int shown = 0;
                    if (Debug() && shown++ < 6) {
                        const int z = std::clamp(overlay.rect.top, rowBegin, rowEnd - 1);
                        std::fprintf(stderr, "decals: outside rect %d,%d..%d,%d (row %d cols %d..%d)\n", overlay.rect.left, overlay.rect.top,
                                     overlay.rect.right, overlay.rect.bottom, z, colStart[z], colEnd[z]);
                    }
                    ++culled;
                    continue;
                }
                const int x0 = std::max(0, overlay.rect.left), z0 = std::max(0, overlay.rect.top);
                // DrawRect (0x10072b342) hands the terrain view the rect with right / bottom + 1: the stored edges are inclusive cells
                const int x1 = std::min(maxX, overlay.rect.right + 1), z1 = std::min(maxZ, overlay.rect.bottom + 1);
                // Of those cells only the ones in view, with inView's margin: the original's subset draws clip each row to the view's
                // columns (DrawWaterSurfaceSubsetInViewFrustum 0x10074c446).
                const int zBegin = cull ? std::max(z0, rowBegin) : z0, zEnd = cull ? std::min(z1, rowEnd) : z1;
                static int listed = 0;
                if (Debug() && std::getenv("SC4_DECALDEBUG")[0] == '2' && listed++ < 400)
                    std::fprintf(stderr, "decal overlay m%d #%u rect %d,%d..%d,%d alpha %.2f rgb %.2f %.2f %.2f mode %u flags %llx tex %d\n", index, i,
                                 overlay.rect.left, overlay.rect.top, overlay.rect.right, overlay.rect.bottom, overlay.alpha, overlay.color[0], overlay.color[1],
                                 overlay.color[2], overlay.drawMode, static_cast<unsigned long long>(overlay.flags), textureId);
                if (Debug() && std::getenv("SC4_DECALDEBUG")[0] == '2' && listed < 400) {   // the texture coordinates at the rect's corners
                    const cS3DMatrix4& m = overlay.texMatrix;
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
                if (x1 <= x0 || z1 <= z0) continue;
                const std::uint8_t rgba[4] = {Byte(overlay.color[0]), Byte(overlay.color[1]), Byte(overlay.color[2]), Byte(overlay.alpha)};
                if (rgba[3] == 0) continue;
                auto vertex = [&](int x, int z) {
                    const float wx = static_cast<float>(x) * 16.0f, wz = static_cast<float>(z) * 16.0f;
                    float wy = g_terrain->GetAltitudeAtVertex(x, z);
                    if (water) wy = std::max(wy, sea);
                    const cS3DMatrix4& m = overlay.texMatrix;   // row vectors: (x, y, z, 1) * m
                    Vertex out{wx, wy, wz, {rgba[0], rgba[1], rgba[2], rgba[3]}, 0, 0, 0, 0};
                    out.u = wx * m.m[0][0] + wy * m.m[1][0] + wz * m.m[2][0] + m.m[3][0];
                    out.v = wx * m.m[0][1] + wy * m.m[1][1] + wz * m.m[2][1] + m.m[3][1];
                    return out;
                };
                const auto addCell = [&](int x, int z) {
                    // the terrain's own two triangles of the cell (DrawRect, Windows 0x00735720, draws the terrain's mesh:
                    // its index table at 0x00752b48 picks the diagonal by the cell's flipped flag)
                    const Vertex a = vertex(x, z), b = vertex(x + 1, z), c = vertex(x, z + 1), d = vertex(x + 1, z + 1);
                    if (g_terrain->IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)))
                        triangles.insert(triangles.end(), {a, b, c, b, d, c});
                    else
                        triangles.insert(triangles.end(), {a, b, d, a, d, c});
                };
                triangles.clear();
                for (int z = zBegin; z < zEnd; ++z) {
                    const int xBegin = cull ? std::max(x0, colStart[z] - 1) : x0, xEnd = cull ? std::min(x1, colEnd[z] + 2) : x1;
                    if (xBegin >= xEnd) continue;
                    if (!water) {
                        for (int x = xBegin; x < xEnd; ++x) addCell(x, z);
                        continue;
                    }
                    // a water manager's decal lies on the water surface (a label goes to a land and a water manager both)
                    const WaterRow row = waterRow(z);
                    const auto end = waterCells.begin() + static_cast<std::ptrdiff_t>(row.end);
                    for (auto x = std::lower_bound(waterCells.begin() + static_cast<std::ptrdiff_t>(row.begin), end, xBegin); x != end && *x < xEnd; ++x)
                        addCell(*x, z);
                }
                if (triangles.empty()) continue;
                if (!begun) {
                    context.ResetModelViewTransform();
                    context.SetDepthOffset(2);
                    begun = true;
                }
                context.SetRenderState(manager->RenderStates()[overlay.drawMode < 5 ? overlay.drawMode : 0]);
                context.SetTexture(textureId, 0);
                context.SetTexFiltering(1, 1, 0);
                const int wrap = (overlay.flags & (kOverlayFlagHeightMap | kOverlayFlagTransformed)) ? 3 : 2;   // GD 2 clamp, 3 repeat
                context.SetTexWrapModes(wrap, (overlay.flags & kOverlayFlagHeightMap) ? 2 : wrap, 0);
                for (std::size_t n = 0; n < triangles.size(); n += 3000)
                    context.DrawPrims(0, 11, static_cast<int>(std::min<std::size_t>(3000, triangles.size() - n)), triangles.data() + n);
                ++drawn;
            }
        }
        static int reported = 0;
        if (Debug() && (reported++ < 5 || reported % 60 == 0))
            std::fprintf(stderr, "decals: %d overlays drawn, %d outside the view (rows %d..%d)\n", drawn, culled, cull ? rowBegin : -1, cull ? rowEnd : -1);
        if (!begun) return;
        context.SetDepthOffset(0);
        context.SetDefaultRenderState();
    }
private:
    std::uint32_t refs_ = 1;
};
DrawObject* g_draw = nullptr;

}  // namespace

void AttachDecalOverlays(cSC43DRender& render, cSC4City& city, cSTETerrain& terrain) {
    DetachDecalOverlays();
    g_terrain = &terrain;
    g_city = &city;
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
    return new Texture(id, size, size, true);
}

}  // namespace native
