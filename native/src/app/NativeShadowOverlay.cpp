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
#include "app/NativeGroundScene.h"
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

// The model material's texture binding (frame ids) as the overlay manager holds it: a shadow may outlive its model.
class Texture final : public IOverlayTexture {
public:
    explicit Texture(const CellTextureBinding* binding) : binding_(binding) { HoldModelTexture(reinterpret_cast<std::uint64_t>(binding_), 1); }
    ~Texture() { HoldModelTexture(reinterpret_cast<std::uint64_t>(binding_), -1); }
    void AddRef() override { ++refs_; }
    void Release() override { if (--refs_ == 0) delete this; }
    int GlTextureId() const override { return binding_ && binding_->frameCount ? static_cast<int>(binding_->frames[0]) : 0; }
    std::uint64_t ResourceId() const override { return ModelTextureKey(reinterpret_cast<std::uint64_t>(binding_)); }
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

// The vertices (scene::GroundVertex) carry stage 0, the model texture through the overlay's projection (texMatrix), and stage 1, the
// soft-edge mask through its shadowMatrix (the projection followed by the map of the mesh's UV box onto [0.25, 0.75]): the mask clips
// each shadow to its own mesh, without it a model whose texture is an atlas casts the neighbouring pictures too.
using Vertex = scene::GroundVertex;

// The overlay manager's shadow texture (Init: factory slot 0x28, instance 0xaa592b77, the factory's shadow group 0x1abe787d).
int MaskTexture() {
    static const int id = static_cast<int>(FshTextureId(0x1abe787d, kOverlayTextureShadow));
    return id;
}

bool g_keep = false;   // the built-in mod "keptshadows", read when a city is opened

struct ShadowArrays : scene::ShadowArrays {
    std::vector<std::pair<const IOverlayTexture*, int>> textures;   // kept arrays only: the overlays' textures and the numbers they had
};

// Everything the arrays are built from. The managers, the terrain and the lighting stand for themselves by a revision that is never
// given out twice (sc4/Revision.h); the texture numbers are asked anew in every picture.
struct ShadowInputs {
    std::uint64_t managers[3] = {}, terrain = 0, splits = 0, cells = 0, lighting = 0;
    float nightFade = 0;
    scene::ShadowView view;   // its row tables are the terrain view's, which change in place: the kept arrays have a copy
};

// The three layers of the pass: the model shadows, then the terrain view's static land and water managers.
cSTEOverlayManager* LayerManager(int layer) { return layer == scene::kShadowLayer ? g_manager : DecalOverlayManager(layer - 1); }

// dev: SC4_SHADOWDBG=1 draws the rectangles untextured in red, =2 keeps the textures and the mask but draws red at full strength
const int dbgMode = std::getenv("SC4_SHADOWDBG") ? std::atoi(std::getenv("SC4_SHADOWDBG")) : 0;
const bool dbg = dbgMode == 1, red = dbgMode != 0;

// The shadow colour the original puts in the texture factor (SetTexColor), its alpha being strength * falloff per overlay; the port's
// quad pass carries both in the vertex colour (the accurate combiner reads the colour and alpha of "current").
struct ShadowColour {
    cS3DVector4 colour;
    float strength = 0, threshold = 0;
    ShadowColour() { g_host.ShadowService()->GetShadowColor(colour, strength, threshold); }
};

scene::ShadowView ReadView(const ShadowColour& light, scene::ViewRows rows) {
    static const bool pieceShadows = std::getenv("SC4_NOPIECESHADOWS") == nullptr;   // dev: leave the shadow decals out
    static const bool joined = std::getenv("SC4_SHADOWJOIN") != nullptr;   // dev: fewer draws, and no care which of two shadows wins
    scene::ShadowView view;
    view.strength = light.strength;
    view.sea = g_terrain->GetSeaLevel();
    const float rgb[3] = {light.colour.x, light.colour.y, light.colour.z};
    for (int c = 0; c < 3; ++c) view.rgb[c] = static_cast<std::uint8_t>(std::clamp(rgb[c], 0.0f, 1.0f) * 255.0f);
    view.snapshot = native::RenderBool(native::kRenderSnapshot);
    // Windows 0x00739332: no shadow is drawn with RenderShadows off, and quality 2 or lower (or UseSecondStage off) takes the plain pass
    // (0x00737870): the soft-edge mask alone through the shadowMatrix, at full strength wherever it falls. The game's own graphics
    // rules only set the qualities 0, 3 and 5.
    view.shown = native::RenderBool(native::kRenderShadows);
    view.plain = g_host.RenderQuality() <= 2 || !native::RenderBool(native::kRenderUseSecondStage);
    view.untextured = dbg;
    view.red = red;
    view.pieces = pieceShadows;
    view.joined = joined;
    view.maxX = static_cast<int>(g_terrain->CellCountX());
    view.maxZ = static_cast<int>(g_terrain->CellCountZ());
    // only the cells in view: the terrain view's view-frustum row tables (rows are z, colStart[z]..colEnd[z] the x range). The
    // original draws the shadows inside the terrain draw and reads its draw-frustum tables (SDSFindOverlaysToDraw through
    // GetTerrainCullingInfo); this pass runs every frame after the dynamic view, and with the backing store the terrain is only
    // drawn where the view changed, so its draw-frustum tables would cover that region alone.
    view.rows = rows;
    view.rows.rowBegin = std::max(0, rows.rowBegin);
    view.rows.rowEnd = std::min(view.maxZ, rows.rowEnd);
    return view;
}

ShadowInputs ReadInputs(const ShadowColour& light) {
    ShadowInputs in;
    for (int layer = 0; layer < 3; ++layer)
        if (const cSTEOverlayManager* manager = LayerManager(layer)) in.managers[layer] = manager->ShadowRevision();
    in.terrain = g_terrain->AltitudeRevision();
    in.splits = g_terrain->SplitRevision();
    in.cells = g_terrain->CellRevision();
    if (const cSC4LightingManager* lighting = LightingManager()) {
        in.lighting = lighting->ShadowRevision();
        in.nightFade = lighting->NightShadowFade();
    }
    scene::ViewRows rows;
    rows.known = TerrainViewCullingInfo(rows.rowBegin, rows.rowEnd, rows.colStart, rows.colEnd);
    in.view = ReadView(light, rows);
    return in;
}

// The live city as the arrays' source (render/scene/GroundArrays.h).
struct LiveShadows {
    ShadowArrays& out;
    std::uint32_t Slots(int layer) const {
        cSTEOverlayManager* manager = LayerManager(layer);
        return manager ? static_cast<std::uint32_t>(manager->Overlays().size()) : 0;
    }
    const cOverlay* Overlay(int layer, std::uint32_t slot) const {
        const cOverlay& overlay = LayerManager(layer)->Overlays()[slot];
        return overlay.freeLink == -1 ? &overlay : nullptr;
    }
    int TextureId(const cOverlay& overlay) {
        const int id = overlay.texture->GlTextureId();
        if (g_keep) out.textures.push_back({overlay.texture, id});
        return id;
    }
    std::uint64_t ResourceId(const cOverlay& overlay) const { return overlay.texture->ResourceId(); }
    float Height(int x, int z) const { return g_terrain->GetAltitudeAtVertex(x, z); }
    bool Flipped(int x, int z) const { return g_terrain->IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)); }
    scene::MeshCell Mesh(int x, int z) const { return TerrainViewCellMesh(x, z); }
    float Falloff(const cS3DVector2& centre) const { return g_host.ShadowService()->ShadowFalloff(centre); }
};

void BuildShadows(const ShadowInputs& in, ShadowArrays& out) {
    LiveShadows source{out};
    scene::BuildShadows(in.view, source, out);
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
    const scene::ViewRows& rows = in.view.rows;
    const scene::ViewRows& wasRows = was.view.rows;
    if (!g_kept.valid) return "first";
    if (!std::equal(in.managers, in.managers + 3, was.managers)) return "shadows";
    if (in.terrain != was.terrain || in.splits != was.splits || in.cells != was.cells || in.view.maxX != was.view.maxX || in.view.maxZ != was.view.maxZ) return "terrain";
    if (in.lighting != was.lighting) return "hill shadow";
    if (in.nightFade != was.nightFade) return "night";
    if (in.view.strength != was.view.strength || !std::equal(in.view.rgb, in.view.rgb + 3, was.view.rgb)) return "colour";
    if (in.view.sea != was.view.sea) return "sea level";
    if (in.view.snapshot != was.view.snapshot) return "snapshot";
    if (in.view.shown != was.view.shown || in.view.plain != was.view.plain) return "render properties";
    if (rows.known != wasRows.known || rows.rowBegin != wasRows.rowBegin || rows.rowEnd != wasRows.rowEnd) return "view";
    if (rows.known && rows.rowBegin < rows.rowEnd && (!std::equal(g_kept.colStart.begin(), g_kept.colStart.end(), rows.colStart + rows.rowBegin) ||
                                                      !std::equal(g_kept.colEnd.begin(), g_kept.colEnd.end(), rows.colEnd + rows.rowBegin))) return "view";
    for (const auto& [texture, id] : g_kept.arrays.textures)
        if (texture->GlTextureId() != id) return "texture";
    return nullptr;
}

// Arrays built ahead against fresh ones, batch by batch in the order they are drawn: how many differ, each printed.
unsigned CompareBatches(const char* check, const char* name, unsigned picture, const scene::ShadowArrays& ahead, const scene::ShadowArrays& fresh) {
    unsigned differences = 0;
    auto k = ahead.batches.begin();
    auto f = fresh.batches.begin();
    for (std::size_t n = 0; k != ahead.batches.end() || f != fresh.batches.end(); ++n) {
        const bool both = k != ahead.batches.end() && f != fresh.batches.end();
        if (!both || !(k->look == f->look) || k->count != f->count ||
            std::memcmp(&ahead.vertices[k->first], &fresh.vertices[f->first], k->count * sizeof(Vertex)) != 0) {
            ++differences;
            const auto text = [](bool there, const auto& at) {
                return there ? "resource " + std::to_string(at->look.resource) + " texture " + std::to_string(at->look.texture) + " alpha " + std::to_string(at->look.alpha) + " count " + std::to_string(at->count) : std::string("none");
            };
            std::fprintf(stderr, "%s: picture %u batch %zu differs: %s %s, fresh %s\n", check, picture, n, name, text(k != ahead.batches.end(), k).c_str(), text(f != fresh.batches.end(), f).c_str());
        }
        if (k != ahead.batches.end()) ++k;
        if (f != fresh.batches.end()) ++f;
    }
    return differences;
}

// SC4_SHADOWCHECK=1: the fresh arrays take the kept ones' place when they differ, so a missed change is printed once and not in every
// later picture.
void CheckKept(const ShadowInputs& in) {
    ShadowArrays fresh;
    BuildShadows(in, fresh);
    const unsigned differences = CompareBatches("shadowcheck", "kept", g_stats.pictures, g_kept.arrays, fresh);
    g_stats.differences += differences;
    if (differences) g_kept.arrays = std::move(fresh);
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
    const scene::ViewRows& rows = in.view.rows;
    if (rows.known && rows.rowBegin < rows.rowEnd) {
        g_kept.colStart.assign(rows.colStart + rows.rowBegin, rows.colStart + rows.rowEnd);
        g_kept.colEnd.assign(rows.colEnd + rows.rowBegin, rows.colEnd + rows.rowEnd);
    }
    g_kept.valid = true;
    ++g_stats.rebuilds;
    ++g_causes[cause];
    g_stats.cause = cause;
    platform::PerfNote("shadows rebuilt: %s (%u of %u pictures)", cause, g_stats.rebuilds, g_stats.pictures);
}

// The arrays the drawing prepared without the city lock (built-in mod "simthread"), when they still show the city; null: none.
const scene::ShadowArrays* PreparedShadows(const ShadowInputs& in) {
    if (!g_groundScene) return nullptr;
    const scene::ShadowArrays* prepared = g_groundScene->Shadows(in.view, LightingManager());
    if (prepared && GroundSceneCheck()) {
        ShadowArrays fresh;
        BuildShadows(in, fresh);
        sc4::cGroundScene::Count& count = g_groundScene->shadowCount;
        count.differences += CompareBatches("scenecheck: shadows", "prepared", count.prepared, *prepared, fresh);
    }
    return prepared;
}

class DrawObject final : public cISC4ViewObject3D {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return --refs_; }
    void DrawViewObject(SC4DrawContext& context) override {
        static const bool enabled = std::getenv("SC4_NOSHADOWS") == nullptr;
        if (!enabled || !g_manager || !g_terrain) return;
        const ShadowColour light;
        if (!platform::OnMainThread() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal) {   // a step's picture: the arrays that its ground packet makes
            MaskTexture();   // loaded here: the drawing has no city
            return context.CallLater([light](SC4DrawContext& playing) {
                auto& perf = platform::groundFrameStats;
                const platform::GroundTimer upload{perf.build > 0 ? &perf.upload : nullptr};
                if (g_groundScene) Submit(playing, light, g_groundScene->drawing.shadows, true);
            });
        }
        const ShadowInputs in = ReadInputs(light);
        ShadowArrays fresh;
        const scene::ShadowArrays* prepared = PreparedShadows(in);
        if (prepared) {}
        else if (g_keep) RefreshKept(in);
        else BuildShadows(in, fresh);
        Submit(context, light, prepared ? *prepared : g_keep ? g_kept.arrays : fresh, prepared != nullptr);
    }
private:
    static void Submit(SC4DrawContext& context, const ShadowColour& light, const scene::ShadowArrays& arrays, bool prepared) {
        const cS3DVector4& colour = light.colour;
        const float strength = light.strength, threshold = light.threshold;
        static cSC4PackedRenderState state;
        static bool packed = false;
        if (!packed) { state.PackRenderState(true, true, true, true, true, 1, false, 1, 4, 5, 4, 0.5f, -1, -1); packed = true; }   // renderStates_[kOverlayDrawModeShadow] (InitDrawStates)
        if (arrays.batches.empty()) return;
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
        const int mask = useMask && !dbg && !arrays.plain ? MaskTexture() : 0;
        if (mask) {
            context.EnableTextureStateFlag(true, 1);
            context.SetTexture(mask, 1);
            context.SetTexFiltering(0, 0, 1);
            context.SetTexWrapModes(2, 2, 1);
            context.SetTexCombiner(combiner, 1);
        }
        context.SetDepthOffset(std::getenv("SC4_SHADOWDEPTH") ? std::atoi(std::getenv("SC4_SHADOWDEPTH")) : 3);   // DrawShadows (0x10072aee0): 3, toward the camera like the decals' 2
        std::size_t total = 0;
        if (prepared) context.LendVertices(arrays.vertices.data(), arrays.vertices.size() * sizeof(Vertex));
        for (const scene::ShadowBatch& batch : arrays.batches) {
            // Windows stage 0 (combiner 0x01030200 / 0x01020001) multiplies the texture's alpha by the shadow color's, a = strength * falloff,
            // and the test compares the result with threshold * a; a is in the vertex alpha here.
            const float a = static_cast<float>(batch.look.alpha) / 255.0f;
            if (threshold > 0.0f) context.SetAlphaFunc(6, threshold * a);
            context.SetTexture(arrays.plain && !dbg ? MaskTexture() : batch.look.texture, 0);
            context.SetTexWrapModes(2, 2, 0);   // Windows 0x00736dbb: repeat only for an overlay with flag 2 (repeated decals); a shadow has flag 8 alone, so clamp
            for (std::size_t n = 0; n < batch.count; n += 3000)
                context.DrawPrims(0, 11, static_cast<int>(std::min<std::size_t>(3000, batch.count - n)), arrays.vertices.data() + batch.first + n);
            total += batch.count;
        }
        context.EnableTextureStateFlag(false, 1);   // DrawShadows' last call
        context.SetDepthOffset(0);
        context.EnableAlphaTestFlag(false);
        // the combiners leave both stages in combiner mode and stage 1 current in the driver; the UI draws that follow set stage 0 only
        context.SetDefaultRenderState();
        static int reported = 0;
        if (std::getenv("SC4_DEBUG") && (reported++ < 3 || reported % 300 == 0))
            std::fprintf(stderr, "shadow overlay: %zu live, %zu vertices in %zu batches, colour %.2f %.2f %.2f strength %.2f threshold %.2f mask %d\n", arrays.live, total, arrays.batches.size(), colour.x, colour.y, colour.z, strength, threshold, mask);
    }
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

scene::ShadowView NextShadowView(const scene::ViewRows& rows) { return ReadView(ShadowColour(), rows); }
sc4::cSTEOverlayManager* ShadowOverlayManager() { return g_manager; }

const KeptShadowStats& KeptShadows() { return g_stats; }

IShadowOverlay* TheShadowOverlay() { return g_manager ? &g_adapter : nullptr; }

// cSC43DPlaceableObject::RemoveAll (0x100120bc2) and DoOverlayVisibilityChange (0x100120a16) call the land overlay manager it holds at +0x38
// directly: RemoveOverlay (vslot 0x78) and SetOverlayEnabled (vslot 0x80).
void RemoveShadowOverlay(std::uint32_t id) { if (g_manager) g_manager->RemoveOverlay(id); }
void SetShadowOverlayEnabled(std::uint32_t id, bool enabled) { if (g_manager) g_manager->SetOverlayEnabled(id, enabled); }

}  // namespace native
