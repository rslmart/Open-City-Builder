#include "app/NativeShadowOverlay.h"

#include "app/NativeMods.h"
#include "app/NativeRenderProperties.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "sc4/DrawContext.h"
#include "sc4/PackedRenderState.h"
#include "sc4/Render3D.h"
#include "app/NativeDecalOverlay.h"
#include "app/NativeModelMaker.h"
#include "app/NativeTerrainView.h"
#include "platform/PerfLog.h"
#include "sc4/CellTextureModel.h"
#include "sc4/LightingManager.h"
#include "sc4/ModelMaker.h"
#include "sc4/OverlayManager.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ViewUtilities.h"
#include "sc4/cSTETerrain.h"

namespace native {
sc4::cSC4LightingManager* LightingManager();   // NativeLighting.cpp

namespace {
using namespace sc4;

cSTETerrain* g_terrain = nullptr;
cSTEOverlayManager* g_manager = nullptr;
[[maybe_unused]] cSC43DRender* g_render = nullptr;

// The model material's texture binding (frame ids) as the overlay manager holds it.
class Texture final : public IOverlayTexture {
public:
    explicit Texture(const CellTextureBinding* binding) : binding_(binding) {}
    void AddRef() override { ++refs_; }
    void Release() override { if (--refs_ == 0) delete this; }
    int GlTextureId() const override { return binding_ && binding_->frameCount ? static_cast<int>(binding_->frames[0]) : 0; }
private:
    const CellTextureBinding* binding_;
    int refs_ = 1;
};

class ShadowProjector final : public IOverlayShadowService {
public:
    bool ProjectShadow(int count, const cS3DVector3* points, const cS3DVector2* uvs, const cS3DTransform& transform, cS3DMatrix4& out) override {
        cSC4LightingManager* lighting = LightingManager();
        return lighting && lighting->CalcShadowProjection(count, points, uvs, transform, &out);
    }
    void GetShadowDirection(cS3DVector3& out) override {
        cSC4LightingManager* lighting = LightingManager();
        out = lighting ? lighting->GetShadowDirection() : cS3DVector3{0.0f, -1.0f, 0.0f};
    }
    bool CalcShadowRect(int count, const cS3DVector3* points, const cS3DBoundingBox& box, cRZRect& out) override {
        cSC4LightingManager* lighting = LightingManager();
        return lighting && lighting->CalcShadowTerrainRect(count, points, box, &out);
    }
    void GetShadowColor(cS3DVector4& colour, float& scale, float& intensity) override {
        cSC4LightingManager* lighting = LightingManager();
        cS3DVector3 rgb{};
        float strength = 0.5f, threshold = 0.0f;
        if (lighting) lighting->GetShadowParams(strength, threshold, rgb);
        colour = {rgb.x, rgb.y, rgb.z, 1.0f};
        scale = strength;
        intensity = threshold;
    }
    float ShadowFalloff(const cS3DVector2& position) override {
        cSC4LightingManager* lighting = LightingManager();
        return lighting ? lighting->GetShadowStrengthFromLocation(position) : 1.0f;
    }
};

class Host final : public IOverlayHost {
public:
    cIGZMessageServer2* Messages() override { return SL::spMS2; }
    IOverlayTextureFactory* TextureFactory() override { return nullptr; }   // the decal textures (0xaa592b77) are not needed for model shadows
    IOverlayShadowService* ShadowService() override { return &service_; }
    // cSTEOverlayManager::DoMessage i386 0x004d701e: render ints 12 (kShadowQuality) and 4 (kShadowDebug), bool 27
    // (kUseOverlayCulling). Culling stays off: GetTerrainCullingInfo has no rows yet, and drawing every overlay shows the same.
    int RenderQuality() override { const char* q = std::getenv("SC4_SHADOWQ"); return q ? std::atoi(q) : native::RenderInt(native::kRenderShadowQuality); }
    int RenderSecondTextureStage() override { return native::RenderInt(native::kRenderShadowDebug); }
    bool RenderSpatialIndexValid() override { return false; }
    int TerrainCellCountX() override { return g_terrain ? static_cast<int>(g_terrain->CellCountX()) : 0; }
    int TerrainCellCountZ() override { return g_terrain ? static_cast<int>(g_terrain->CellCountZ()) : 0; }
    float TerrainCellSize() override { return 16.0f; }
    int TerrainCellCountInRect(const cRZRect& rect) override { return std::max(0, rect.right - rect.left) * std::max(0, rect.bottom - rect.top); }
    void RedisplayTerrain(int, const cRZRect&) override {}
    void GetTerrainCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) override {
        rowBegin = rowEnd = 0; colStart = colEnd = nullptr;
    }
    void DrawTerrainMeshSubset(bool, const cRZRect&, ITerrainVertBufExtn*) override {}
    void DrawWaterSurfaceSubset(bool, const cRZRect&) override {}
    void DrawMixedMeshSubset(bool, const cRZRect&) override {}
private:
    ShadowProjector service_;
};

Host g_host;

class Adapter final : public IShadowOverlay {
public:
    std::uint32_t AddShadow(std::uint64_t texture, int count, const cS3DVector3* points, const cS3DVector2* uvs,
                            const cS3DBoundingBox& box, const cS3DTransform& transform) override {
        if (!g_manager || !texture) return 0xffffffffu;
        if (std::getenv("SC4_DEBUG")) {
            static int shown = 0;
            if (shown++ < 3) {
                cRZRect r{};
                const bool ok = g_host.ShadowService()->CalcShadowRect(count, points, box, r);
                std::fprintf(stderr, "shadow add: box %.1f,%.1f,%.1f..%.1f,%.1f,%.1f translation %.1f,%.1f,%.1f count %d rect(%d) %d,%d,%d,%d\n", box.min[0], box.min[1], box.min[2], box.max[0],
                             box.max[1], box.max[2], transform.translation[0], transform.translation[1], transform.translation[2], count, ok, r.left, r.top, r.right, r.bottom);
            }
        }
        if (std::getenv("SC4_SHADOWLOG")) {   // dev: what each shadow mesh looks like
            static int logged = 0;
            const bool tallOnly = std::getenv("SC4_SHADOWLOG")[0] == 't';
            float top = -1e9f;
            for (int k = 0; k < count; ++k) top = std::max(top, points[k].y);
            float atX = 0, atZ = 0;
            const bool near = std::sscanf(std::getenv("SC4_SHADOWLOG"), "%f,%f", &atX, &atZ) == 2;
            const bool wanted = near ? std::abs(transform.translation[0] - atX) < 40.0f && std::abs(transform.translation[2] - atZ) < 40.0f : (!tallOnly || top > 25.0f);
            if (wanted && logged++ < 40) {
                float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, ulo[2] = {1e9f, 1e9f}, uhi[2] = {-1e9f, -1e9f};
                for (int k = 0; k < count; ++k) {
                    const float p[3] = {points[k].x, points[k].y, points[k].z}, t[2] = {uvs[k].x, uvs[k].y};
                    for (int j = 0; j < 3; ++j) { lo[j] = std::min(lo[j], p[j]); hi[j] = std::max(hi[j], p[j]); }
                    for (int j = 0; j < 2; ++j) { ulo[j] = std::min(ulo[j], t[j]); uhi[j] = std::max(uhi[j], t[j]); }
                }
                cRZRect r{};
                g_host.ShadowService()->CalcShadowRect(count, points, box, r);
                std::fprintf(stderr, "shadowlog tex %llx at %.1f,%.1f,%.1f: %d points %.1f,%.1f,%.1f..%.1f,%.1f,%.1f uv %.2f,%.2f..%.2f,%.2f rect %d,%d..%d,%d\n",
                             static_cast<unsigned long long>(texture), transform.translation[0], transform.translation[1], transform.translation[2], count, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], ulo[0], ulo[1], uhi[0], uhi[1], r.left, r.top, r.right, r.bottom);
            }
        }
        auto* wrapped = new Texture(reinterpret_cast<const CellTextureBinding*>(texture));
        const std::uint32_t id = g_manager->AddShadow(wrapped, count, points, uvs, box, transform);
        wrapped->Release();   // the manager holds its own reference
        static int adds = 0, failed = 0;
        (id == 0xffffffffu ? failed : adds)++;
        if (std::getenv("SC4_DEBUG") && ((adds + failed) % 500 == 1))
            std::fprintf(stderr, "shadow overlay: %d added, %d refused (lighting %p, quality %d)\n", adds, failed, static_cast<void*>(LightingManager()), g_manager->Quality());
        return id;
    }
};
Adapter g_adapter;

// V3F_C4UB_2T2F: stage 0 the model texture through the overlay's projection (texMatrix), stage 1 the soft-edge mask through its
// shadowMatrix (the projection followed by the map of the mesh's UV box onto [0.25, 0.75]): the mask clips each shadow to its own mesh,
// without it a model whose texture is an atlas casts the neighbouring pictures too.
struct Vertex { float x, y, z; std::uint8_t rgba[4]; float u, v, u1, v1; };

// The overlay manager's shadow texture (Init: factory slot 0x28, instance 0xaa592b77, the factory's shadow group 0x1abe787d).
int MaskTexture() {
    static const int id = static_cast<int>(FshTextureId(0x1abe787d, kOverlayTextureShadow));
    return id;
}

bool g_keep = false;   // the built-in mod "keptshadows", read when a city is opened

// One draw per (texture, faded strength): DrawShadows sets the alpha reference per overlay to strength * falloff * threshold.
using Batches = std::map<std::pair<int, std::uint8_t>, std::vector<Vertex>>;

struct ShadowArrays {
    Batches batches;
    std::vector<std::pair<const IOverlayTexture*, int>> textures;   // kept arrays only: the overlays' textures and the numbers they had
    std::size_t live = 0;
};

// Everything the arrays are built from. The managers, the terrain and the lighting stand for themselves by a revision that is never
// given out twice (sc4/Revision.h); the texture numbers are asked anew in every picture.
struct ShadowInputs {
    std::uint64_t managers[3] = {}, terrain = 0, lighting = 0;
    float nightFade = 0, strength = 0, sea = 0;
    std::uint8_t rgb[3] = {};
    bool snapshot = false, culled = false;
    int maxX = 0, maxZ = 0, rowBegin = 0, rowEnd = 0;
    const std::int32_t* colStart = nullptr;   // the terrain view's tables, which change in place: the kept arrays have a copy
    const std::int32_t* colEnd = nullptr;
};

// The three layers of the pass: the model shadows, then the terrain view's static land and water managers.
cSTEOverlayManager* LayerManager(int layer) { return layer == 0 ? g_manager : DecalOverlayManager(layer - 1); }

ShadowInputs ReadInputs(float strength, const std::uint8_t (&rgb)[3]) {
    ShadowInputs in;
    for (int layer = 0; layer < 3; ++layer)
        if (const cSTEOverlayManager* manager = LayerManager(layer)) in.managers[layer] = manager->ShadowRevision();
    in.terrain = g_terrain->AltitudeRevision();
    if (const cSC4LightingManager* lighting = LightingManager()) {
        in.lighting = lighting->ShadowRevision();
        in.nightFade = lighting->NightShadowFade();
    }
    in.strength = strength;
    in.sea = g_terrain->GetSeaLevel();
    std::copy(rgb, rgb + 3, in.rgb);
    in.snapshot = native::RenderBool(native::kRenderSnapshot);
    in.maxX = static_cast<int>(g_terrain->CellCountX());
    in.maxZ = in.rowEnd = static_cast<int>(g_terrain->CellCountZ());
    // only the cells in view: the terrain view's view-frustum row tables (rows are z, colStart[z]..colEnd[z] the x range). The
    // original draws the shadows inside the terrain draw and reads its draw-frustum tables (SDSFindOverlaysToDraw through
    // GetTerrainCullingInfo); this pass runs every frame after the dynamic view, and with the backing store the terrain is only
    // drawn where the view changed, so its draw-frustum tables would cover that region alone.
    in.culled = TerrainViewCullingInfo(in.rowBegin, in.rowEnd, in.colStart, in.colEnd);
    in.rowBegin = std::max(0, in.rowBegin);
    in.rowEnd = std::min(in.maxZ, in.rowEnd);
    return in;
}

// dev: SC4_SHADOWDBG=1 draws the rectangles untextured in red, =2 keeps the textures and the mask but draws red at full strength
const int dbgMode = std::getenv("SC4_SHADOWDBG") ? std::atoi(std::getenv("SC4_SHADOWDBG")) : 0;
const bool dbg = dbgMode == 1, red = dbgMode != 0;

void BuildShadows(const ShadowInputs& in, ShadowArrays& out) {
    IOverlayShadowService* service = g_host.ShadowService();
    // The model shadows (this manager), then the shadow decals of the terrain view's static land and water managers (0 and 1,
    // where the pre-built network pieces' UpdateShadow puts them). Those take DrawRect's inclusive cell rectangle, and the water
    // one lies on the water surface without the land pass's falloff (DrawShadows with drawWaterPass_).
    const struct { cSTEOverlayManager* manager; bool decals, water; } layers[3] = {
        {LayerManager(0), false, false}, {LayerManager(1), true, false}, {LayerManager(2), true, true}};
    static const bool pieceShadows = std::getenv("SC4_NOPIECESHADOWS") == nullptr;   // dev: leave the shadow decals out
    for (const auto& layer : layers) {
      if (!layer.manager) continue;
      if (in.snapshot && layer.manager->IsDynamic()) continue;   // Windows DrawOverlays 0x00738a50: dynamic managers draw nothing in a snapshot
      if (layer.decals && !pieceShadows) continue;
      auto& slots = layer.manager->Overlays();
      const int grow = layer.decals ? 1 : 0;
      for (std::uint32_t i = 0; i < slots.size(); ++i) {
        const cOverlay& overlay = slots[i];
        if (overlay.freeLink == -1 && (overlay.flags & kOverlayFlagShadow)) ++out.live;
        if (overlay.freeLink != -1 || (overlay.flags & 9u) != 9u || !overlay.texture) continue;
        const int x0 = std::max(0, overlay.rect.left), z0 = std::max(in.rowBegin, overlay.rect.top);
        const int x1 = std::min(in.maxX, overlay.rect.right + grow), z1 = std::min(in.rowEnd, overlay.rect.bottom + grow);
        if (x1 <= x0 || z1 <= z0) continue;
        // DrawShadows: the strength falls off with the location of the rectangle's centre (land pass), and a faint shadow is skipped
        const cS3DVector2 centre{8.0f * static_cast<float>(overlay.rect.left + overlay.rect.right), 8.0f * static_cast<float>(overlay.rect.top + overlay.rect.bottom)};
        const float strengthHere = std::clamp(layer.water ? in.strength : in.strength * service->ShadowFalloff(centre), 0.0f, 1.0f);
        if (strengthHere < 0.05f) continue;
        const std::uint8_t overlayAlpha = static_cast<std::uint8_t>(strengthHere * 255.0f);
        const int textureId = overlay.texture->GlTextureId();
        if (g_keep) out.textures.push_back({overlay.texture, textureId});
        std::vector<Vertex>& triangles = out.batches[{dbg ? 0 : textureId, overlayAlpha}];
        // world position -> texture coordinates through a row-vector matrix (the texture transform of DrawShadows, which the
        // original applies to the camera-space position after the inverse view: the same as applying it to the world position)
        auto project = [](const cS3DMatrix4& m, float wx, float wy, float wz, float& u, float& v) {
            const float w = wx * m.m[0][3] + wy * m.m[1][3] + wz * m.m[2][3] + m.m[3][3];
            const float inverseW = (w > 1e-6f || w < -1e-6f) ? 1.0f / w : 1.0f;
            u = (wx * m.m[0][0] + wy * m.m[1][0] + wz * m.m[2][0] + m.m[3][0]) * inverseW;
            v = (wx * m.m[0][1] + wy * m.m[1][1] + wz * m.m[2][1] + m.m[3][1]) * inverseW;
        };
        auto vertex = [&](int x, int z) {
            const float wx = x * 16.0f, wz = z * 16.0f, wy = layer.water ? std::max(g_terrain->GetAltitudeAtVertex(x, z), in.sea) : g_terrain->GetAltitudeAtVertex(x, z);
            Vertex corner{wx, wy, wz, {red ? std::uint8_t(255) : in.rgb[0], red ? std::uint8_t(0) : in.rgb[1], red ? std::uint8_t(0) : in.rgb[2], red ? std::uint8_t(255) : overlayAlpha}, 0, 0, 0, 0};
            project(overlay.texMatrix, wx, wy, wz, corner.u, corner.v);
            project(overlay.shadowMatrix, wx, wy, wz, corner.u1, corner.v1);
            return corner;
        };
        for (int z = z0; z < z1; ++z)
            for (int x = std::max(x0, in.culled ? static_cast<int>(in.colStart[z]) : 0); x < std::min(x1, in.culled ? static_cast<int>(in.colEnd[z]) : in.maxX); ++x) {
                const Vertex a = vertex(x, z), b = vertex(x + 1, z), c = vertex(x, z + 1), d = vertex(x + 1, z + 1);
                triangles.insert(triangles.end(), {a, b, c, b, d, c});
            }
      }
    }
}

struct {
    bool valid = false;
    ShadowInputs in;
    std::vector<std::int32_t> colStart, colEnd;   // of the rows in view
    ShadowArrays arrays;
} g_kept;
KeptShadowStats g_stats;
std::map<std::string, unsigned> g_causes;

// What the kept arrays no longer fit, or null. The textures come last: their pointers are only good while no overlay has gone.
const char* WhyRebuild(const ShadowInputs& in) {
    const ShadowInputs& was = g_kept.in;
    if (!g_kept.valid) return "first";
    if (!std::equal(in.managers, in.managers + 3, was.managers)) return "shadows";
    if (in.terrain != was.terrain || in.maxX != was.maxX || in.maxZ != was.maxZ) return "terrain";
    if (in.lighting != was.lighting) return "hill shadow";
    if (in.nightFade != was.nightFade) return "night";
    if (in.strength != was.strength || !std::equal(in.rgb, in.rgb + 3, was.rgb)) return "colour";
    if (in.sea != was.sea) return "sea level";
    if (in.snapshot != was.snapshot) return "snapshot";
    if (in.culled != was.culled || in.rowBegin != was.rowBegin || in.rowEnd != was.rowEnd) return "view";
    if (in.culled && in.rowBegin < in.rowEnd && (!std::equal(g_kept.colStart.begin(), g_kept.colStart.end(), in.colStart + in.rowBegin) ||
                                                 !std::equal(g_kept.colEnd.begin(), g_kept.colEnd.end(), in.colEnd + in.rowBegin))) return "view";
    for (const auto& [texture, id] : g_kept.arrays.textures)
        if (texture->GlTextureId() != id) return "texture";
    return nullptr;
}

// SC4_SHADOWCHECK=1: the kept arrays against fresh ones, batch by batch in the order they are drawn. The fresh ones then take their
// place, so a missed change is printed once and not in every later picture.
void CheckKept(const ShadowInputs& in) {
    ShadowArrays fresh;
    BuildShadows(in, fresh);
    const Batches& kept = g_kept.arrays.batches;
    const unsigned before = g_stats.differences;
    auto k = kept.begin();
    auto f = fresh.batches.begin();
    for (std::size_t n = 0; k != kept.end() || f != fresh.batches.end(); ++n) {
        const bool both = k != kept.end() && f != fresh.batches.end();
        if (!both || k->first != f->first || k->second.size() != f->second.size() || (!k->second.empty() &&
            std::memcmp(k->second.data(), f->second.data(), k->second.size() * sizeof(Vertex)) != 0)) {
            ++g_stats.differences;
            const auto text = [](bool there, const auto& at) {
                return there ? "texture " + std::to_string(at->first.first) + " alpha " + std::to_string(at->first.second) + " count " + std::to_string(at->second.size()) : std::string("none");
            };
            std::fprintf(stderr, "shadowcheck: picture %u batch %zu differs: kept %s, fresh %s\n", g_stats.pictures, n, text(k != kept.end(), k).c_str(), text(f != fresh.batches.end(), f).c_str());
        }
        if (k != kept.end()) ++k;
        if (f != fresh.batches.end()) ++f;
    }
    if (g_stats.differences != before) g_kept.arrays = std::move(fresh);
}

void RefreshKept(const ShadowInputs& in) {
    static const bool check = std::getenv("SC4_SHADOWCHECK") != nullptr;
    ++g_stats.pictures;
    const char* cause = WhyRebuild(in);
    if (!cause) {
        if (check) CheckKept(in);
        return;
    }
    g_kept.arrays = {};
    BuildShadows(in, g_kept.arrays);
    g_kept.in = in;
    g_kept.colStart.clear();
    g_kept.colEnd.clear();
    if (in.culled && in.rowBegin < in.rowEnd) {
        g_kept.colStart.assign(in.colStart + in.rowBegin, in.colStart + in.rowEnd);
        g_kept.colEnd.assign(in.colEnd + in.rowBegin, in.colEnd + in.rowEnd);
    }
    g_kept.valid = true;
    ++g_stats.rebuilds;
    ++g_causes[cause];
    g_stats.cause = cause;
    platform::PerfNote("shadows rebuilt: %s (%u of %u pictures)", cause, g_stats.rebuilds, g_stats.pictures);
}

class DrawObject final : public cISC4ViewObject3D {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return --refs_; }
    void DrawViewObject(SC4DrawContext& context) override {
        static const bool enabled = std::getenv("SC4_NOSHADOWS") == nullptr;
        if (!enabled || !g_manager || !g_terrain) return;
        IOverlayShadowService* service = g_host.ShadowService();
        cS3DVector4 colour; float strength, threshold;
        service->GetShadowColor(colour, strength, threshold);
        // the shadow colour the original puts in the texture factor (SetTexColor), its alpha being strength * falloff per overlay;
        // the port's quad pass carries both in the vertex colour (the accurate combiner reads the colour and alpha of "current")
        const std::uint8_t rgb[3] = {static_cast<std::uint8_t>(std::clamp(colour.x, 0.0f, 1.0f) * 255.0f), static_cast<std::uint8_t>(std::clamp(colour.y, 0.0f, 1.0f) * 255.0f),
                                     static_cast<std::uint8_t>(std::clamp(colour.z, 0.0f, 1.0f) * 255.0f)};
        static cSC4PackedRenderState state;
        static bool packed = false;
        if (!packed) { state.PackRenderState(true, true, true, true, true, 1, false, 1, 4, 5, 4, 0.5f, -1, -1); packed = true; }   // renderStates_[kOverlayDrawModeShadow] (InitDrawStates)
        const ShadowInputs in = ReadInputs(strength, rgb);
        ShadowArrays fresh;
        if (g_keep) RefreshKept(in);
        else BuildShadows(in, fresh);
        const ShadowArrays& arrays = g_keep ? g_kept.arrays : fresh;
        const Batches& byTexture = arrays.batches;
        if (byTexture.empty()) return;
        context.ResetModelViewTransform();
        // the setup of cSTEOverlayManager::DrawShadows (0x10072aee0): shadow colour, alpha test at intensity * strength, combiner 0 on stage 0
        context.SetRenderState(state);
        context.SetTexColor(colour);
        context.EnableAlphaTestFlag(threshold > 0.0f);
        context.SetTexFiltering(1, 1, 0);
        static const gd::cGDCombiner combiner{0x01030100u, 0x01010001u, 0u};
        context.SetTexCombiner(combiner, 0);
        // stage 1: the soft-edge mask (DrawShadows with a second stage: enable, texture, point filtering, clamp, combiner 0)
        static const bool useMask = std::getenv("SC4_NOSHADOWMASK") == nullptr;
        const int mask = useMask && !dbg ? MaskTexture() : 0;
        if (mask) {
            context.EnableTextureStateFlag(true, 1);
            context.SetTexture(mask, 1);
            context.SetTexFiltering(0, 0, 1);
            context.SetTexWrapModes(2, 2, 1);
            context.SetTexCombiner(combiner, 1);
        }
        context.SetDepthOffset(std::getenv("SC4_SHADOWDEPTH") ? std::atoi(std::getenv("SC4_SHADOWDEPTH")) : 3);   // DrawShadows (0x10072aee0): 3, toward the camera like the decals' 2
        std::size_t total = 0;
        for (const auto& batch : byTexture) {
            // The original tests tex.a * mask.a (the terrain vertices' alpha is 0xff) against threshold * a, a = strength * falloff;
            // here a is also in the vertex alpha, so the same test is tex.a * mask.a * a >= threshold * a * a.
            const float a = static_cast<float>(batch.first.second) / 255.0f;
            if (threshold > 0.0f) context.SetAlphaFunc(6, threshold * a * a);
            context.SetTexture(batch.first.first, 0);
            context.SetTexWrapModes(3, 3, 0);   // DrawShadows: (flags & 10) != 0 ? 3 : 2; every shadow has flag 8, so 3: repeat (GD 2 is clamp, 3 repeat)
            for (std::size_t n = 0; n < batch.second.size(); n += 3000)
                context.DrawPrims(0, 11, static_cast<int>(std::min<std::size_t>(3000, batch.second.size() - n)), batch.second.data() + n);
            total += batch.second.size();
        }
        context.EnableTextureStateFlag(false, 1);   // DrawShadows' last call
        context.SetDepthOffset(0);
        context.EnableAlphaTestFlag(false);
        // the combiners leave both stages in combiner mode and stage 1 current in the driver; the UI draws that follow set stage 0 only
        context.SetDefaultRenderState();
        static int reported = 0;
        if (std::getenv("SC4_DEBUG") && (reported++ < 3 || reported % 300 == 0))
            std::fprintf(stderr, "shadow overlay: %zu live, %zu vertices in %zu texture batches, colour %.2f %.2f %.2f strength %.2f threshold %.2f mask %d\n", arrays.live, total, byTexture.size(), colour.x, colour.y, colour.z, strength, threshold, mask);
    }
private:
    std::uint32_t refs_ = 1;
};

}  // namespace

// One overlay manager per city (each city has its own terrain and renderer); the draw object is the process's one.
void AttachShadowOverlay(cSC43DRender& render, cSTETerrain& terrain) {
    DetachShadowOverlay();
    g_keep = BuiltinModOn("keptshadows");
    g_terrain = &terrain;
    g_render = &render;
    g_manager = new cSTEOverlayManager(&g_host);
    g_manager->Init(nullptr, false, false);   // stands in for the terrain view's manager 0, the static land one, where the original puts the model shadows (0x004918d9)
    static DrawObject draw;
    render.AddViewObject(&draw, 5, 150);   // after the dynamic view: the lot base textures and roads are drawn there and would cover shadows drawn earlier
}

void DetachShadowOverlay() {
    if (g_manager) {
        g_manager->Shutdown();
        g_manager->Release();
        g_manager = nullptr;
        if (g_keep && std::getenv("SC4_SHADOWCHECK")) {
            std::string causes;
            for (const auto& [cause, count] : g_causes) causes += (causes.empty() ? "" : ", ") + cause + " " + std::to_string(count);
            std::fprintf(stderr, "shadowcheck: %u pictures, %u rebuilds (%s), %u differences\n", g_stats.pictures, g_stats.rebuilds, causes.c_str(), g_stats.differences);
        }
    }
    g_kept = {};
    g_terrain = nullptr;
    g_render = nullptr;
}

const KeptShadowStats& KeptShadows() { return g_stats; }

IShadowOverlay* TheShadowOverlay() { return g_manager ? &g_adapter : nullptr; }

// cSC43DPlaceableObject::RemoveAll (0x100120bc2) and DoOverlayVisibilityChange (0x100120a16) call the land overlay manager it holds at +0x38
// directly: RemoveOverlay (vslot 0x78) and SetOverlayEnabled (vslot 0x80).
void RemoveShadowOverlay(std::uint32_t id) { if (g_manager) g_manager->RemoveOverlay(id); }
void SetShadowOverlayEnabled(std::uint32_t id, bool enabled) { if (g_manager) g_manager->SetOverlayEnabled(id, enabled); }

}  // namespace native
