// cSTESelectedTerrainArea, ported from the GOG Windows build (see TerrainSelection.h).
#include "sc4/TerrainSelection.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "sc4/DrawContext.h"
#include "sc4/cSTETerrain.h"

namespace sc4 {
namespace {

constexpr std::uint32_t kRenderBoolNoAddSigned = 29;
constexpr std::uint32_t kRenderBoolPreferOpaque = 33;
constexpr float kByte = 0.003921569f;   // 1/255 (0x00a70794)

// The colour table (0x00b0d6b4.. copied into 0x00b4bdc0 on the first draw) and its alphas (0x00ab42e4). Index 4's colour
// is a static the build never writes (0x00b4bd94, zero): black at alpha 1.
constexpr float kColor[5][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {0, 0, 0}};
constexpr float kAlpha[5] = {0.5f, 0.5f, 0.5f, 0.5f, 1.0f};
// The textured cells' colour table by index (0x00ab4238, RGBA rows): red, green, blue, brown.
constexpr float kIndexedColor[4][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {0.4f, 0.3f, 0, 1}};
// The texture coordinates of a rotation step (u 0x00ab42a4, v 0x00ab4294).
constexpr float kU[4] = {0, 0, 1, 1};
constexpr float kV[4] = {0, 1, 1, 0};
// The two triangle splits of a quad: the colour quads (0x00ab42cc / 0x00ab42d8) and the textured ones (0x00ab42b4 /
// 0x00ab42c0) hold the same numbers; the second is used where the terrain's cell is split the other way.
constexpr std::uint16_t kSplit[6] = {0, 3, 2, 0, 2, 1};
constexpr std::uint16_t kSplitFlipped[6] = {0, 3, 1, 1, 3, 2};

// The static state 0x00750600 packs, by the renderer's prefer-opaque switch (the build keeps the switch it packed for in
// 0x00b4bd8d and repacks when it changed).
struct States {
    cSC4PackedRenderState color, textured;
    gd::cGDCombiner combiner;   // 0x00b0d6f0: byte 0 is the record's mode at draw time
    bool packed = false;
    bool preferOpaque = false;
};
States& Statics() {
    static States s;
    return s;
}
void PackStates(bool preferOpaque) {
    States& s = Statics();
    if (!preferOpaque) {
        s.color.PackRenderState(true, true, true, false, true, 0, false, 3, 4, 5, -1, -1.0f, -1, -1);
        s.textured.PackRenderState(true, true, true, false, true, 1, false, 3, 4, 5, -1, -1.0f, 1, -1);
    } else {
        s.color.PackRenderState(true, true, true, false, false, 0, false, 3, -1, -1, -1, -1.0f, -1, -1);
        s.textured.PackRenderState(true, true, true, false, false, 1, false, 3, -1, -1, -1, -1.0f, 1, -1);
    }
    // bytes 0..3 = {mode, 0, 2, 0x20}, 4..7 = {!opaque, opaque ? 3 : 0, 3 (only packed when not opaque; the image's 3 stays), 1}
    s.combiner.word0 = 0x20020000u | 2u;
    s.combiner.word1 = (preferOpaque ? 0u : 1u) | ((preferOpaque ? 3u : 0u) << 8) | (3u << 16) | (1u << 24);
    s.combiner.word2 = 0;
    s.preferOpaque = preferOpaque;
    s.packed = true;
}

std::uint8_t ToByte(float value) {   // the build's float-to-8.8-fixed trick, then the high byte off: round(value * 255)
    const int fixed = static_cast<int>(std::lround(value * 256.0f));
    return static_cast<std::uint8_t>(fixed - (fixed >> 8));
}

bool Trace() {
    static const bool on = std::getenv("SC4_SELECTIONDEBUG") != nullptr;
    return on;
}

}  // namespace

bool cSTESelectedTerrainArea::Init(cSTETerrain& terrain) {
    const bool opaque = host_ && host_->RenderPropertyBool(kRenderBoolPreferOpaque);
    if (!Statics().packed || Statics().preferOpaque != opaque) PackStates(opaque);
    terrain_ = &terrain;
    cellCountX_ = terrain.CellCountX();
    cellCountZ_ = terrain.CellCountZ();
    stride_ = cellCountX_ + 1;
    return true;
}

void cSTESelectedTerrainArea::Shutdown() {
    colorCells_.clear();
    texturedCells_.clear();
    terrain_ = nullptr;
}

void cSTESelectedTerrainArea::RefreshRenderStatesIfNeeded() {
    const bool opaque = host_ && host_->RenderPropertyBool(kRenderBoolPreferOpaque);
    if (!Statics().packed || Statics().preferOpaque != opaque) PackStates(opaque);
}

void cSTESelectedTerrainArea::ClearCurrentSelections() {
    texturedCells_.clear();
    colorCells_.clear();
    RefreshRenderStatesIfNeeded();
}

bool cSTESelectedTerrainArea::MarkSelected(const std::vector<std::pair<int, int>>& cells, int color, bool clear) {
    if (clear) ClearCurrentSelections();
    for (const auto& cell : cells) colorCells_[CellIndex(cell.first, cell.second)] = color;
    return true;
}

bool cSTESelectedTerrainArea::MarkSelected(const TerrainRect& rect, int color, bool clear) {
    if (clear) ClearCurrentSelections();
    for (int z = rect.top; z <= rect.bottom; ++z)
        for (int x = rect.left; x <= rect.right; ++x) colorCells_[CellIndex(x, z)] = color;
    if (Trace()) std::fprintf(stderr, "selection: rect %d,%d..%d,%d colour %d (%zu colour cells)\n", rect.left, rect.top, rect.right, rect.bottom, color, colorCells_.size());
    return true;
}

bool cSTESelectedTerrainArea::MarkSelected(std::pair<int, int> cell, int color, bool clear) {
    if (clear) ClearCurrentSelections();
    colorCells_[CellIndex(cell.first, cell.second)] = color;
    return true;
}

bool cSTESelectedTerrainArea::MarkSelected(std::pair<int, int> cell, const SelectionTextureKey& key, std::uint8_t rotation, bool flip,
                                           int colorIndex, std::uint8_t alpha, bool clear) {
    if (clear) ClearCurrentSelections();
    TexturedCell record;
    record.key = key;
    record.rotation = rotation;
    record.flip = flip;
    record.alpha = alpha;
    const int row = std::clamp(colorIndex, 0, 3);
    for (int i = 0; i < 3; ++i) record.color[i] = kIndexedColor[row][i];
    record.color[3] = 1.0f;
    record.mode = 2;
    SetTexturedCell(CellIndex(cell.first, cell.second), record);
    return true;
}

bool cSTESelectedTerrainArea::MarkSelected(std::pair<int, int> cell, const SelectionTextureKey& key, std::uint8_t rotation, bool flip,
                                           std::uint32_t rgba, int mode, bool clear) {
    if (clear) ClearCurrentSelections();
    TexturedCell record;
    record.key = key;
    record.rotation = rotation;
    record.flip = flip;
    record.alpha = static_cast<std::uint8_t>(rgba);
    record.color[0] = static_cast<float>(rgba >> 24) * kByte;
    record.color[1] = static_cast<float>((rgba >> 16) & 0xff) * kByte;
    record.color[2] = static_cast<float>((rgba >> 8) & 0xff) * kByte;
    record.color[3] = 1.0f;
    record.mode = mode;
    if (mode == 3 && host_ && host_->RenderPropertyBool(kRenderBoolNoAddSigned)) {   // no add-signed: modulate at half
        record.mode = 1;
        record.color[3] = 0.5f;
    }
    SetTexturedCell(CellIndex(cell.first, cell.second), record);
    if (Trace()) std::fprintf(stderr, "selection: cell %d,%d texture %08x/%08x/%08x rotation %u flip %d colour %08x mode %d (%zu textured cells)\n", cell.first,
                              cell.second, key.type, key.group, key.instance, rotation, int(flip), rgba, mode, texturedCells_.size());
    return true;
}

void cSTESelectedTerrainArea::SetTexturedCell(std::uint32_t index, const TexturedCell& cell) { texturedCells_[index] = cell; }

float cSTESelectedTerrainArea::CornerHeight(std::uint32_t vertexIndex) const {
    const cSTETerrainView3D::Shared& s = cSTETerrainView3D::S();
    float ground = vertexIndex < s.points.size() ? s.points[vertexIndex].y : 0.0f;
    float water = vertexIndex < s.waterPoints.size() ? s.waterPoints[vertexIndex].y : 0.0f;
    return std::max(ground, water);
}

void cSTESelectedTerrainArea::Draw(SC4DrawContext& context) {
    if (texturedCells_.empty() && colorCells_.empty()) return;
    if (Trace()) {
        static int shown = 0, shownTextured = 0;
        if (shown++ < 3 || (!texturedCells_.empty() && shownTextured++ < 3)) std::fprintf(stderr, "selection: draw %zu colour cells, %zu textured cells\n", colorCells_.size(), texturedCells_.size());
    }
    const int saved = context.GetDepthOffset();
    context.SetDepthOffset(4);
    DrawColorCells(context);
    DrawTexturedCells(context);
    context.SetDepthOffset(saved);
}

void cSTESelectedTerrainArea::DrawColorCells(SC4DrawContext& context) {
    if (colorCells_.empty()) return;
    struct Vertex {   // V3F_C4UB
        float x, y, z;
        std::uint8_t rgba[4];
    };
    context.SetSelfLitShade(cS3DVector3{1.0f, 1.0f, 1.0f});   // 0x00b0d6a8
    context.SetTransparency(1.0f);
    context.ResetModelViewTransform();
    context.SetRenderState(Statics().color);
    for (const auto& [index, colorIndex] : colorCells_) {
        const int c = std::clamp(colorIndex, 0, 4);
        const std::uint8_t rgba[4] = {ToByte(kColor[c][0]), ToByte(kColor[c][1]), ToByte(kColor[c][2]), ToByte(kAlpha[c])};
        const std::uint32_t x = index % stride_, z = index / stride_;
        const float x0 = static_cast<float>(x) * 16.0f, z0 = static_cast<float>(z) * 16.0f;
        // 0x00750820: corners (x, z), (x+1, z), (x+1, z+1), (x, z+1)
        Vertex v[4] = {{x0, CornerHeight(index), z0, {}},
                       {x0 + 16.0f, CornerHeight(index + 1), z0, {}},
                       {x0 + 16.0f, CornerHeight(index + 1 + stride_), z0 + 16.0f, {}},
                       {x0, CornerHeight(index + stride_), z0 + 16.0f, {}}};
        for (Vertex& vertex : v) std::copy(rgba, rgba + 4, vertex.rgba);
        context.SetVertexBuffer(1 /* V3F_C4UB */, 4, v);
        const bool flipped = cSTETerrainView3D::Flipped(terrain_, x, z);
        context.DrawPrimsIndexed(0 /* triangles */, 6, flipped ? kSplitFlipped : kSplit);
    }
    context.ResetShade();
    context.ResetTransparency();
}

void cSTESelectedTerrainArea::DrawTexturedCells(SC4DrawContext& context) {
    if (texturedCells_.empty()) return;
    struct Vertex {   // V3F_T2F
        float x, y, z, u, v;
    };
    context.ResetModelViewTransform();
    context.SetRenderState(Statics().textured);
    SelectionTextureKey bound{};
    unsigned texture = 0;
    float lastColor[4] = {-1, -1, -1, -1};
    int lastMode = -1;
    const bool texColor = context.DeviceCapability29() != 0;   // the draw context's +0x78 (video mode byte +0x29)
    for (const auto& [index, cell] : texturedCells_) {
        context.SetTransparency(static_cast<float>(cell.alpha) * kByte);
        if (!(cell.key.type == bound.type && cell.key.group == bound.group && cell.key.instance == bound.instance)) {
            bound = cell.key;
            texture = host_ ? host_->SelectionTexture(cell.key) : 0;
            if (Trace()) {
                static int shown = 0;
                if (shown++ < 6) std::fprintf(stderr, "selection: texture %08x/%08x -> driver texture %u (tex colour %d)\n", cell.key.group, cell.key.instance, texture, int(texColor));
            }
        }
        if (texture == 0) continue;
        context.SetTexture(static_cast<int>(texture), 0);
        context.SetTexWrapModes(2, 2, 0);
        context.SetTexFiltering(1, 1, 0);
        if (texColor) {
            bool changed = false;
            for (int i = 0; i < 4; ++i) changed |= std::fabs(lastColor[i] - cell.color[i]) >= 0.0001f;
            if (changed) {
                std::copy(cell.color, cell.color + 4, lastColor);
                context.SetTexColor(cS3DVector4{cell.color[0], cell.color[1], cell.color[2], cell.color[3]});
            }
            if (lastMode != cell.mode) {
                gd::cGDCombiner combiner = Statics().combiner;
                combiner.word0 = (combiner.word0 & 0xffffff00u) | static_cast<std::uint8_t>(cell.mode);
                context.SetTexCombiner(combiner, 0);
                lastMode = cell.mode;
            }
        }
        const std::uint32_t x = index % stride_, z = index / stride_;
        const float x0 = static_cast<float>(x) * 16.0f, z0 = static_cast<float>(z) * 16.0f;
        // 0x00750960: corners (x, z), (x, z+1), (x+1, z+1), (x+1, z)
        Vertex v[4] = {{x0, CornerHeight(index), z0, 0, 0},
                       {x0, CornerHeight(index + stride_), z0 + 16.0f, 0, 0},
                       {x0 + 16.0f, CornerHeight(index + 1 + stride_), z0 + 16.0f, 0, 0},
                       {x0 + 16.0f, CornerHeight(index + 1), z0, 0, 0}};
        // 0x007504f0: the texture coordinates turned by the rotation, then flipped along u (odd rotations) or v
        int step = cell.rotation & 3;
        for (Vertex& vertex : v) {
            vertex.u = kU[step];
            vertex.v = kV[step];
            step = (step + 1) & 3;
        }
        if (cell.flip) {
            if ((cell.rotation & 1) == 0) {
                std::swap(v[3].u, v[0].u);
                std::swap(v[1].u, v[2].u);
            } else {
                std::swap(v[0].v, v[3].v);
                std::swap(v[1].v, v[2].v);
            }
        }
        context.SetVertexBuffer(2 /* V3F_T2F */, 4, v);
        const bool flipped = cSTETerrainView3D::Flipped(terrain_, x, z);
        context.DrawPrimsIndexed(0 /* triangles */, 6, flipped ? kSplitFlipped : kSplit);
    }
    context.ResetTransparency();
}

}  // namespace sc4
