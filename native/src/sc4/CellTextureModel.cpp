#include "sc4/CellTextureModel.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "platform/Unwired.h"
#include "render/scene/GroundDrawing.h"
#include "render/scene/StaticDrawing.h"
#include "sc4/DrawContext.h"
#include "sc4/PackedRenderState.h"

namespace sc4 {
namespace {

// The render-property bool kNoAddSigned (29; i386 Draw reads properties +0xc [0x1d]): lot textures in combine mode 3 (add
// signed) draw in mode 1 at half alpha while it is set.
constexpr std::uint32_t kRenderBoolNoAddSigned = 29;
ICellTextureModelHost* g_host = nullptr;

// SetupPackedRenderState (0x1000b583a): the three states, packed once.
struct PackedStates {
    cSC4PackedRenderState opaque, translucent, combine;
    PackedStates() {
        opaque.PackRenderState(true, true, true, false, false, 1, false, 3, -1, -1, -1, -1.0f, 1, -1);
        translucent.PackRenderState(true, true, true, true, true, 1, false, 3, 4, 5, 4, 0.0f, 1, -1);
        combine.PackRenderState(true, false, true, false, true, 1, false, 1, 4, 5, -1, -1.0f, -1, -1);
    }
};
const PackedStates& States() {
    static const PackedStates states;
    return states;
}

// The uv of each corner per rotation, the four tables at 0x100a16ad0 / ae0 / af0 / b00 (read from the binary):
// v0 = (a, b), v1 = (c, a), v2 = (b, d), v3 = (d, c).
constexpr float kRotA[4] = {0, 0, 1, 1}, kRotB[4] = {0, 1, 1, 0}, kRotC[4] = {1, 0, 0, 1}, kRotD[4] = {1, 1, 0, 0};
// u, v per corner. False: no such rotation.
bool CornerUVs(const LotBaseTextureSpecification& spec, float uvs[8]) {
    if (spec.rotation >= 4) return false;
    const float a = kRotA[spec.rotation], b = kRotB[spec.rotation], c = kRotC[spec.rotation], d = kRotD[spec.rotation];
    const float all[8] = {a, b, c, a, b, d, d, c};
    std::copy(all, all + 8, uvs);
    return true;
}
std::uint32_t FrameOf(const CellTextureBinding& binding, const LotBaseTextureSpecification& spec) {
    return binding.frames ? (spec.frame < binding.frameCount ? binding.frames[spec.frame] : binding.frames[0]) : 0;
}
bool Hidden() {
    static const bool hidden = std::getenv("SC4_NOCELLTEXTURES") != nullptr;   // dev: the lot base textures left out
    return hidden;
}
}  // namespace

ICellTextureModelHost* CellTextureModelHost() { return g_host; }
void SetCellTextureModelHost(ICellTextureModelHost* host) { g_host = host; }

bool cSC4CellTextureModel::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cISC4CellTextureModel) {
        AddRef();
        *out = static_cast<ILotCellTextureModel*>(this);
        return true;
    }
    return s3d::cS3DModelInstanceBasic::QueryInterface(iid, out);
}

void cSC4CellTextureModel::Init(const LotBaseTextureSpecification& spec) {
    initialized_ = true;
    spec_ = spec;
    sortValue_ = spec.textureId;
    SetProperties(10);
    SetupVertices(true, false, nullptr, nullptr);
}

void cSC4CellTextureModel::GetWorldBounds(cS3DBoundingBox& out) {
    for (int i = 0; i < 3; ++i) {
        out.min[i] = boundsMin_[i];
        out.max[i] = boundsMax_[i];
    }
}

void cSC4CellTextureModel::GetSortValue(std::uint32_t& out) const {
    out = sortValue_;   // the binding's first frame, or the texture's id without one (LoadTextures)
}

void cSC4CellTextureModel::UpdateTextures(int zoom, const LotBaseTextureSpecification& spec) {
    spec_ = spec;
    ++changes_;
    s3d::LookChanged(this);
    LoadTextures(zoom);
    UpdateTextureRotation();
}

void cSC4CellTextureModel::DoZoomChange(int zoom) {
    SetupVertices(loadedZoom_ == 0xff, true, nullptr, nullptr);
    loadedZoom_ = static_cast<std::uint8_t>(zoom);
    LoadTextures(zoom);
}

bool cSC4CellTextureModel::LoadTextures(int zoom) {
    const CellTextureBinding* binding = nullptr;
    bool found = true;
    if (spec_.textureId != 0) {
        if (g_host) {
            binding = g_host->TextureBinding(spec_.textureId + static_cast<std::uint32_t>(zoom));
            if (!binding) binding = g_host->TextureBinding(spec_.textureId);
        }
        found = binding != nullptr;
    }
    SetBinding(binding);
    texturesLoaded_ = true;
    textureHasAlpha_ = binding_ && binding_->hasAlpha;
    sortValue_ = binding_ && binding_->frames ? binding_->frames[0] : spec_.textureId;
    return found;
}

void cSC4CellTextureModel::UpdateTextureRotation() {
    if (float uvs[8]; CornerUVs(spec_, uvs))
        for (int i = 0; i < 4; ++i) {
            vertices_[i].u = uvs[i * 2];
            vertices_[i].v = uvs[i * 2 + 1];
        }
    if (spec_.flip)
        for (Vertex& vertex : vertices_) vertex.u = 1.0f - vertex.u;
    for (int i = 0; i < 4; ++i) {
        cellUVs_[i * 2] = vertices_[i].u;
        cellUVs_[i * 2 + 1] = vertices_[i].v;
    }
}

// 0x00083458: the vertices (a locked lot's quad flat at the lot's altitude, else on the terrain's corners) and bounds; then,
// asked to and on a locked lot, each corner lit by the lighting manager (straight up) with the spec's alpha. The unlocked
// cell is drawn through the terrain's own lit quad (Draw), so it takes no colours here.
void cSC4CellTextureModel::SetupVertices(bool updateVertices, bool updateLighting, void*, void*) {
    ++changes_;
    s3d::LookChanged(this);
    if (updateVertices) SetupVertexPositions();
    if (updateLighting && onLockedLot_) {
        const cS3DVector3 up{0.0f, 1.0f, 0.0f};
        for (Vertex& vertex : vertices_) {
            std::uint8_t rgb[3] = {0xff, 0xff, 0xff};
            if (g_host) g_host->LightColor(cS3DVector3{vertex.x, vertex.y, vertex.z}, up, rgb);
            vertex.rgba[0] = rgb[0];
            vertex.rgba[1] = rgb[1];
            vertex.rgba[2] = rgb[2];
            vertex.rgba[3] = spec_.alpha;
        }
    }
}

const std::uint8_t* cSC4CellTextureModel::VertexColor(int corner) const { return vertices_[corner & 3].rgba; }

void cSC4CellTextureModel::SetupVertexPositions() {
    const int cellX = spec_.cellX, cellZ = spec_.cellZ;
    float altitude = 0;
    float corners[4] = {0, 0, 0, 0};
    onLockedLot_ = g_host && g_host->LockedLotAltitude(cellX, cellZ, altitude);
    static const bool modelDebug = std::getenv("SC4_MODELDEBUG") != nullptr;   // dev: cell textures laid at a locked lot's altitude
    static int locked = 0, cells = 0;
    if (modelDebug) {
        ++cells;
        if (onLockedLot_) ++locked;
        if ((cells & (cells - 1)) == 0) std::fprintf(stderr, "cell texture: %d cells, %d on locked lots\n", cells, locked);
    }
    if (onLockedLot_) {
        std::fill(corners, corners + 4, altitude);
    } else if (g_host) {
        g_host->CellCornerAltitudes(cellX, cellZ, corners);
    }
    const float x0 = static_cast<float>(cellX * 16), z0 = static_cast<float>(cellZ * 16);
    const float x1 = static_cast<float>(cellX * 16 + 16), z1 = static_cast<float>(cellZ * 16 + 16);
    const float xs[4] = {x0, x1, x0, x1}, zs[4] = {z0, z0, z1, z1};
    for (int i = 0; i < 4; ++i) {
        vertices_[i].x = xs[i];
        vertices_[i].y = corners[i];
        vertices_[i].z = zs[i];
    }
    UpdateTextureRotation();
    boundsMin_[1] = FLT_MAX;
    boundsMax_[1] = -FLT_MAX;
    boundsMin_[0] = x0 + 0.1f;
    boundsMin_[2] = z0 + 0.1f;
    boundsMax_[0] = x1 - 0.1f;
    boundsMax_[2] = z1 - 0.1f;
    float low = FLT_MAX, high = -FLT_MAX;
    if (!onLockedLot_) {
        for (const Vertex& vertex : vertices_) {
            low = std::min(low, vertex.y);
            high = std::max(high, vertex.y);
        }
    } else {
        low = high = vertices_[0].y;
    }
    boundsMin_[1] = low - 2.0f;
    boundsMax_[1] = high + 2.0f;
    if (boundsMax_[1] <= boundsMin_[1]) boundsMax_[1] = boundsMin_[1] + 0.1f;
}

int cSC4CellTextureModel::Draw(SC4DrawContext* context, bool highlight) {
    if (highlight || !context || Hidden()) return 1;
    if (static_cast<std::uint32_t>(context->Zoom()) != loadedZoom_) DoZoomChange(context->Zoom());
    const auto rotation = static_cast<std::uint32_t>(context->ViewRotation());
    if (rotation != viewRotation_) {
        SetupVertices(false, true, nullptr, nullptr);
        viewRotation_ = static_cast<std::uint8_t>(rotation);
    }
    if (!binding_) return 1;
    return Submit(*context, spec_, FrameOf(*binding_, spec_), textureHasAlpha_, onLockedLot_ ? vertices_ : nullptr, cellUVs_, nullptr);
}

int cSC4CellTextureModel::Submit(SC4DrawContext& context, const LotBaseTextureSpecification& spec, std::uint32_t texture, bool hasAlpha, const Vertex* lockedQuad,
                                 const float* cellUVs, const cS3DVector3* own) {
    int mode = 2;
    if (spec.combineMode == 0xff) {
        mode = 1;
        if (!hasAlpha && spec.alpha == 0xff) mode = 0;
    }
    if (mode != 0 && context.RenderPass() == 0) return 2;   // translucent cells go after the opaque ones
    context.ResetModelViewTransform();
    context.ResetShade();
    context.SetTexture(static_cast<int>(texture), 0);
    if (mode == 0) {
        context.SetRenderState(States().opaque);
        context.SetTexWrapModes(2, 2, 0);
    } else if (mode == 1) {
        context.SetRenderState(States().translucent);
        context.SetTexWrapModes(2, 2, 0);
    } else {
        // The lot texture combiner: the spec colour times the global light's red and the alpha through the texture factor,
        // combined with the texture in the spec's combine mode (mLotTextureCombiner, byte 0 = the mode). Mode 3 (add signed)
        // under kNoAddSigned falls back to mode 1 at half the alpha.
        context.SetRenderState(States().combine);
        context.SetTexWrapModes(2, 2, 0);
        context.SetTexFiltering(1, 1, 0);
        cS3DVector3 light{1.0f, 1.0f, 1.0f};   // port guard: the original always has the draw context's lighting manager
        if (own) light = *own;
        else if (IS4LightingManager* lighting = context.LightingManager()) lighting->GetGlobalLight(light);
        std::uint8_t combineMode = spec.combineMode, alpha = spec.alpha;
        if (combineMode == 3 && context.RenderBool(kRenderBoolNoAddSigned)) {
            combineMode = 1;
            alpha = static_cast<std::uint8_t>(alpha >> 1);
        }
        constexpr float kByte = 0.003921568859368563f;   // 0x00a70794
        const cS3DVector4 colour{spec.red * kByte * light.x, spec.green * kByte * light.x, light.x * spec.blue * kByte, alpha * kByte};
        context.SetTexColor(colour);
        const gd::cGDCombiner combiner{0x21020000u | combineMode, 0x00030001u, 0};
        context.SetTexCombiner(combiner, 0);
    }
    if (lockedQuad) {
        context.DrawPrims(1 /* triangle strip */, 10 /* V3F_C4UB_T2F */, 4, lockedQuad);   // a flat quad: either diagonal
    } else if (g_host) {
        // Windows 0x005e0200: the terrain view draws the cell (0x00752940) with its own vertices, so the texture lies exactly
        // on the ground and has the ground's lit colours as they are now. Only in a view update of reason 8 is a cell outside
        // the terrain's draw region drawn too.
        constexpr float kByte = 0.003921568859368563f;
        g_host->DrawTerrainQuad(context, spec.cellX, spec.cellZ, cellUVs, static_cast<float>(spec.alpha) * kByte, context.ViewUpdateReason() == 8);
    }
    return 1;
}

// ---- port (built-in mod "simthread"): the record of the drawing's own ----
bool cSC4CellTextureModel::ReadRecord(bool again, std::uint32_t& told, bool drawnLiveToo, scene::GroundCell& out) {
    if (again && told == changes_) return false;
    if (loadedZoom_ == 0xff) SetupVertexPositions();   // as its first draw does
    using Specification = decltype(out.specification);
    static_assert(sizeof spec_ == sizeof(Specification));
    std::memcpy(out.specification, &spec_, sizeof spec_);
    out.present = true;
    out.locked = onLockedLot_;
    out.altitude = onLockedLot_ ? vertices_[0].y : 0.0f;
    out.keeps = again && loadedZoom_ == scene::GroundCell::kNoView;
    out.keepsTexture = out.keeps && !texturesLoaded_;   // the binding here is still an earlier zoom's
    if (!drawnLiveToo) texturesLoaded_ = false;
    out.zoom = loadedZoom_;
    out.rotation = viewRotation_;
    for (int i = 0; i < 4; ++i) std::copy(vertices_[i].rgba, vertices_[i].rgba + 3, out.corners[i]);
    out.hasAlpha = textureHasAlpha_;
    out.texture = binding_ ? FrameOf(*binding_, spec_) : 0;
    if (!binding_) sortValue_ = scene::SortValueWithout(sortValue_, spec_.textureId);   // DrawnFromRecord's: its texture may be gone by now
    out.sortValue = sortValue_;
    if (!drawnLiveToo) {   // from here on it is drawn elsewhere
        loadedZoom_ = viewRotation_ = scene::GroundCell::kNoView;
        SetBinding(nullptr);
        sortValue_ = scene::SortValueWithout(sortValue_, spec_.textureId);
    }
    told = changes_;
    return true;
}

void cSC4CellTextureModel::DrawnFromRecord(const scene::GroundCell& cell) {
    if (!texturesLoaded_) sortValue_ = cell.sortValue;
}

void cSC4CellTextureModel::ReadyRecord(scene::GroundCell& cell, int zoom) {
    LotBaseTextureSpecification spec;
    std::memcpy(&spec, cell.specification, sizeof spec);
    const CellTextureBinding* binding = nullptr;
    if (spec.textureId != 0 && g_host) {
        binding = g_host->TextureBinding(spec.textureId + static_cast<std::uint32_t>(zoom));
        if (!binding) binding = g_host->TextureBinding(spec.textureId);
    }
    cell.ready.zoom = static_cast<std::uint8_t>(zoom);
    cell.ready.hasAlpha = binding && binding->hasAlpha;
    cell.ready.texture = binding ? FrameOf(*binding, spec) : 0;
    cell.ready.sortValue = binding && binding->frames ? binding->frames[0] : spec.textureId;
}

// Draw, from the record: the same calls.
int cSC4CellTextureModel::DrawRecord(SC4DrawContext& context, scene::GroundCell& cell) {
    if (Hidden()) return 1;
    LotBaseTextureSpecification spec;
    std::memcpy(&spec, cell.specification, sizeof spec);
    const auto zoom = static_cast<std::uint8_t>(context.Zoom()), rotation = static_cast<std::uint8_t>(context.ViewRotation());
    const float x = static_cast<float>(spec.cellX * 16), z = static_cast<float>(spec.cellZ * 16);
    Vertex quad[4];
    for (int i = 0; i < 4; ++i) {
        quad[i].x = (i & 1) != 0 ? x + 16.0f : x;
        quad[i].y = cell.altitude;
        quad[i].z = (i & 2) != 0 ? z + 16.0f : z;
    }
    const scene::GroundDrawing* light = context.SceneLight();
    if (cell.locked && (zoom != cell.zoom || rotation != cell.rotation)) {
        const cS3DVector3 up{0.0f, 1.0f, 0.0f};
        for (int i = 0; i < 4; ++i) {
            const cS3DVector3 at{quad[i].x, quad[i].y, quad[i].z};
            std::uint8_t(&rgb)[3] = cell.corners[i];
            rgb[0] = rgb[1] = rgb[2] = 0xff;
            if (light) {
                const cS3DVector3 colour = light->LightColorAt(up, at);
                rgb[0] = scene::LightByte(colour.x);
                rgb[1] = scene::LightByte(colour.y);
                rgb[2] = scene::LightByte(colour.z);
            } else if (g_host) {
                g_host->LightColor(at, up, rgb);
            }
        }
    }
    if (zoom != cell.zoom && zoom == cell.ready.zoom) {
        cell.hasAlpha = cell.ready.hasAlpha;
        cell.texture = cell.ready.texture;
        cell.sortValue = cell.ready.sortValue;
    } else if (zoom != cell.zoom) {
        CellTextureBinding binding;
        const auto drawn = [&](std::uint32_t instance) { return !binding.late && g_host->DrawnTexture(instance, binding); };
        const bool found = spec.textureId != 0 && g_host && (drawn(spec.textureId + zoom) || drawn(spec.textureId));
        cell.late = binding.late;
        if (cell.late) return 1;   // the zoom stays the last one's, so that the next draw asks again
        cell.hasAlpha = found && binding.hasAlpha;
        cell.texture = found ? FrameOf(binding, spec) : 0;
        cell.sortValue = found && binding.frames ? binding.frames[0] : spec.textureId;
    }
    cell.zoom = zoom;
    cell.rotation = rotation;
    if (cell.texture == 0) return 1;
    float uvs[8] = {};
    CornerUVs(spec, uvs);
    for (int i = 0; i < 4; ++i) {
        if (spec.flip) uvs[i * 2] = 1.0f - uvs[i * 2];
        quad[i].u = uvs[i * 2];
        quad[i].v = uvs[i * 2 + 1];
        std::copy(cell.corners[i], cell.corners[i] + 3, quad[i].rgba);
        quad[i].rgba[3] = spec.alpha;
    }
    const cS3DVector3 global = light ? light->GlobalLight() : cS3DVector3{};
    return Submit(context, spec, cell.texture, cell.hasAlpha, cell.locked ? quad : nullptr, uvs, light ? &global : nullptr);
}

}  // namespace sc4
