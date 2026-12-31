// What lies on the ground: the triangles of the shadow pass and the decal pass, built from a source of overlays, heights and hill
// shade. There is one body for both owners: the city itself (app/NativeShadowOverlay.cpp, app/NativeDecalOverlay.cpp, with the city
// lock) and, with the built-in mod "simthread", the drawing's own copies (GroundDrawing.h, without it).
//
// A source has: Slots(layer), Overlay(layer, slot) (null: a free slot), TextureId(overlay), ResourceId(overlay) (shadows), Height(x, z), Flipped(x, z) (the terrain
// splits this cell over its other diagonal), and for the shadows Falloff(worldXZ). Its overlays have cOverlay's members (sc4/OverlayManager.h).
#pragma once

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstdint>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "gz/StreamOps.h"
#include "platform/PerfLog.h"

namespace scene {

// The overlay managers: the model shadows' own, then the terrain view's four.
enum GroundLayer { kShadowLayer, kLandLayer, kWaterLayer, kDynamicLandLayer, kDynamicWaterLayer, kGroundLayers };
constexpr bool IsWaterLayer(int layer) { return layer == kWaterLayer || layer == kDynamicWaterLayer; }
constexpr bool IsDynamicLayer(int layer) { return layer >= kDynamicLandLayer; }

// cOverlay's flags (sc4/GroundScene.h checks that they are the same).
constexpr std::uint64_t kEnabled = 0x01, kTransformed = 0x02, kShadow = 0x08, kDecal = 0x10, kHeightMap = 0x20, kSmoothDecal = 0x80;

// The drawing's overlay slots have a compact copy of the fields needed for culling.
struct OverlayPlace {
    cRZRect rect;
    std::uint32_t flags = 0;
    static constexpr std::uint32_t kHasTexture = 0x100;
};

// V3F_C4UB_2T2F
struct GroundVertex { float x, y, z; std::uint8_t rgba[4]; float u, v, u1, v1; };

// A cell's triangles, from the corners (x, z), (x + 1, z), (x, z + 1), (x + 1, z + 1): the terrain's own. The original draws decals
// and shadows with the terrain's index table (DrawRect 0x10072b342 -> 0x100749f40, sAllTriangleIndices), which SetTriangleIndicesForCell
// (0x10074f376) splits from a to d, or from b to c when the cell's triangulation is flipped (flags 0x3000). Over the other diagonal one
// half of an uneven cell is under the ground and the other above it.
inline void AddCell(std::vector<GroundVertex>& out, const GroundVertex& a, const GroundVertex& b, const GroundVertex& c, const GroundVertex& d, bool flipped) {
    if (flipped) out.insert(out.end(), {a, b, c, b, d, c});
    else out.insert(out.end(), {a, b, d, a, d, c});
}

// The terrain view's row tables: the columns in view of each cell row. Rows outside rowBegin..rowEnd are never read.
struct ViewRows {
    bool known = false;
    int rowBegin = 0, rowEnd = 0;
    const std::int32_t* colStart = nullptr;
    const std::int32_t* colEnd = nullptr;
};
inline bool SameRows(const ViewRows& a, const ViewRows& b) {
    if (a.known != b.known) return false;
    if (!a.known) return true;
    if (a.rowBegin != b.rowBegin || a.rowEnd != b.rowEnd) return false;
    return a.rowBegin >= a.rowEnd || (std::equal(a.colStart + a.rowBegin, a.colStart + a.rowEnd, b.colStart + b.rowBegin) &&
                                      std::equal(a.colEnd + a.rowBegin, a.colEnd + a.rowEnd, b.colEnd + b.rowBegin));
}

// cSC4LightingManager::GetShadowStrengthFromLocation's second half: from how far the hills' shadow stands above the ground.
struct HillShade {
    bool known = false;   // no lighting: full strength everywhere
    float fadeDepth = 0.0f, nightShadowFade = 0.0f, nightFade = 0.0f;
    float Strength(float above) const {
        float strength = 0.0f;
        if (above <= fadeDepth) {
            strength = 1.0f - nightShadowFade * nightFade;
            if (0.0f < above) strength = strength * (1.0f - above / fadeDepth);
        }
        return strength;
    }
    friend bool operator==(const HillShade&, const HillShade&) = default;
};

// ---- the shadow pass -------------------------------------------------------------------------------------------------------

struct ShadowView {
    float strength = 0.0f, sea = 0.0f;
    std::uint8_t rgb[3] = {};
    bool snapshot = false;                  // a region thumbnail's picture
    bool shown = true, plain = false;       // render properties: no shadows at all; the soft-edge mask alone, at full strength everywhere
    bool untextured = false, red = false;   // dev: SC4_SHADOWDBG
    bool pieces = true;                     // dev: SC4_NOPIECESHADOWS leaves the shadow decals out
    int maxX = 0, maxZ = 0;                 // the city's cells
    ViewRows rows;                          // known: only the cells in view, rows inside 0..maxZ
};
inline bool SameView(const ShadowView& a, const ShadowView& b) {
    return a.strength == b.strength && a.sea == b.sea && std::equal(a.rgb, a.rgb + 3, b.rgb) && a.snapshot == b.snapshot &&
           a.shown == b.shown && a.plain == b.plain && a.untextured == b.untextured && a.red == b.red && a.pieces == b.pieces && a.maxX == b.maxX && a.maxZ == b.maxZ &&
           SameRows(a.rows, b.rows);
}

// One draw per (texture, faded strength): DrawShadows sets the alpha reference per overlay to strength * falloff * threshold.
// Where two shadows overlap, the first one drawn wins (the pass writes the depth and tests it with "less"): a soft edge drawn first
// stays light in the other shadow. Port: the batches are drawn by their texture's resource id, the same in every run; inside one, by overlay slot. The original
// draws shadow by shadow (cells row by row, a cell's newest first, Windows 0x00738390), which takes several times the draws.
struct ShadowLook {
    std::uint64_t resource = 0;   // the texture's group and instance
    std::uint8_t alpha = 0;
    int texture = 0;              // the driver's number, which is bound; it orders nothing but two textures of one resource
    auto operator<=>(const ShadowLook&) const = default;
};
using ShadowBatches = std::map<ShadowLook, std::vector<GroundVertex>>;
struct ShadowArrays {
    ShadowBatches batches;
    std::size_t live = 0;   // shadows there are, seen or not
    bool plain = false;     // ShadowView::plain: every batch takes the mask as its texture
};

template <class Source>
void BuildShadows(const ShadowView& in, Source& source, ShadowArrays& out, platform::GroundFrameStats* perf = nullptr) {
    out.plain = in.plain;
    if (!in.shown) return;
    // The model shadows, then the shadow decals of the terrain view's static land and water managers (where the pre-built network
    // pieces' UpdateShadow puts them). The water one lies on the water surface without the land pass's falloff (DrawShadows with
    // drawWaterPass_). All take DrawRect's inclusive cell rectangle (Windows 0x00737828 -> 0x00735720, which adds one to right and
    // bottom); an empty one is in no cell of the original's index (0x00738230) and so is never drawn.
    const int rowBegin = in.rows.known ? in.rows.rowBegin : 0, rowEnd = in.rows.known ? in.rows.rowEnd : in.maxZ;
    for (int layer = kShadowLayer; layer <= kWaterLayer; ++layer) {
        const bool decals = layer != kShadowLayer, water = IsWaterLayer(layer);
        if (decals && !in.pieces) continue;
        const std::uint32_t slots = source.Slots(layer);
        if (perf) perf->shadows += slots;
        double arrays = 0;
        const platform::GroundTimer search{perf ? &perf->search : nullptr};
        for (std::uint32_t i = 0; i < slots; ++i) {
            constexpr bool compact = requires { source.Place(layer, i); };
            const auto* place = [&] {
                if constexpr (compact) return &source.Place(layer, i);
                else return source.Overlay(layer, i);
            }();
            if (!place) continue;
            if (place->flags & kShadow) ++out.live;
            if ((place->flags & (kEnabled | kShadow)) != (kEnabled | kShadow)) continue;
            if constexpr (compact) {
                if (!(place->flags & OverlayPlace::kHasTexture)) continue;
            } else if (!place->texture) continue;
            const auto& rect = place->rect;
            if (rect.right <= rect.left || rect.bottom <= rect.top) continue;
            const int x0 = std::max(0, rect.left), z0 = std::max(rowBegin, rect.top);
            const int x1 = std::min(in.maxX, rect.right + 1), z1 = std::min(rowEnd, rect.bottom + 1);
            if (x1 <= x0 || z1 <= z0) continue;
            const auto& overlay = *[&] {
                if constexpr (compact) return source.Overlay(layer, i);
                else return place;
            }();
            // DrawShadows: the strength falls off with the location of the rectangle's centre (land pass), and a faint shadow is skipped
            const cS3DVector2 centre{8.0f * static_cast<float>(overlay.rect.left + overlay.rect.right), 8.0f * static_cast<float>(overlay.rect.top + overlay.rect.bottom)};
            const float strengthHere = std::clamp(water || in.plain ? in.strength : in.strength * source.Falloff(centre), 0.0f, 1.0f);
            if (!in.plain && strengthHere < 0.05f) continue;
            const platform::GroundTimer build{perf ? &arrays : nullptr};
            const std::uint8_t overlayAlpha = static_cast<std::uint8_t>(strengthHere * 255.0f);
            const int textureId = source.TextureId(overlay);
            const bool oneTexture = in.untextured || in.plain;
            std::vector<GroundVertex>& triangles = out.batches[{oneTexture ? 0 : source.ResourceId(overlay), overlayAlpha, oneTexture ? 0 : textureId}];
            // world position -> texture coordinates through a row-vector matrix (the texture transform of DrawShadows, which the
            // original applies to the camera-space position after the inverse view: the same as applying it to the world position)
            const auto project = [](const cS3DMatrix4& m, float wx, float wy, float wz, float& u, float& v) {
                const float w = wx * m.m[0][3] + wy * m.m[1][3] + wz * m.m[2][3] + m.m[3][3];
                const float inverseW = (w > 1e-6f || w < -1e-6f) ? 1.0f / w : 1.0f;
                u = (wx * m.m[0][0] + wy * m.m[1][0] + wz * m.m[2][0] + m.m[3][0]) * inverseW;
                v = (wx * m.m[0][1] + wy * m.m[1][1] + wz * m.m[2][1] + m.m[3][1]) * inverseW;
            };
            const auto vertex = [&](int x, int z) {
                const float wx = x * 16.0f, wz = z * 16.0f, wy = water ? std::max(source.Height(x, z), in.sea) : source.Height(x, z);
                GroundVertex corner{wx, wy, wz, {in.red ? std::uint8_t(255) : in.rgb[0], in.red ? std::uint8_t(0) : in.rgb[1], in.red ? std::uint8_t(0) : in.rgb[2], in.red ? std::uint8_t(255) : overlayAlpha}, 0, 0, 0, 0};
                project(in.plain ? overlay.shadowMatrix : overlay.texMatrix, wx, wy, wz, corner.u, corner.v);
                project(overlay.shadowMatrix, wx, wy, wz, corner.u1, corner.v1);
                return corner;
            };
            for (int z = z0; z < z1; ++z)
                for (int x = std::max(x0, in.rows.known ? static_cast<int>(in.rows.colStart[z]) : 0); x < std::min(x1, in.rows.known ? static_cast<int>(in.rows.colEnd[z]) : in.maxX); ++x) {
                    const GroundVertex a = vertex(x, z), b = vertex(x + 1, z), c = vertex(x, z + 1), d = vertex(x + 1, z + 1);
                    AddCell(triangles, a, b, c, d, source.Flipped(x, z));
                }
        }
        if (perf) perf->search -= arrays;
    }
}

// ---- the decal pass --------------------------------------------------------------------------------------------------------

struct DecalView {
    float sea = 0.0f;
    bool snapshot = false;
    int maxX = 0, maxZ = 0;
    ViewRows rows;   // known: only the overlays and cells in view, with a cell of margin
};
inline bool SameView(const DecalView& a, const DecalView& b) {
    return a.sea == b.sea && a.snapshot == b.snapshot && a.maxX == b.maxX && a.maxZ == b.maxZ && SameRows(a.rows, b.rows);
}

struct DecalDraw {
    int layer = 0, mode = 0;               // the manager and its render state
    int texture = 0, wrapU = 0, wrapV = 0;
    std::size_t first = 0, count = 0;      // of the vertices
    friend bool operator==(const DecalDraw&, const DecalDraw&) = default;
};
struct DecalArrays {
    std::vector<DecalDraw> draws;
    std::vector<GroundVertex> vertices;
};

// Appends each decal's triangles and calls draw(DecalDraw), which may empty them again. Two more members of the source hear what
// happens: Visiting(layer, slot, overlay, textureId) and OutOfView(overlay).
template <class Source, class Draw>
void BuildDecals(const DecalView& in, Source& source, std::vector<GroundVertex>& triangles, Draw&& draw, platform::GroundFrameStats* perf = nullptr) {
    const int maxX = in.maxX, maxZ = in.maxZ;
    const bool cull = in.rows.known;
    const int rowBegin = in.rows.rowBegin, rowEnd = in.rows.rowEnd;
    const std::int32_t* colStart = in.rows.colStart;
    const std::int32_t* colEnd = in.rows.colEnd;
    const auto inView = [&](const cRZRect& r) {
        const int top = std::max(r.top, rowBegin), bottom = std::min(r.bottom + 1, rowEnd);
        for (int z = top; z < bottom; ++z)
            if (colStart[z] - 1 <= r.right && r.left <= colEnd[z] + 1) return true;   // a cell of margin: either end may be inclusive
        return false;
    };
    // The cells of a row a water manager's decal covers, left to right: those in view that are not land at all four corners.
    // (The original draws its water mesh there, clipped to the decal and the view's columns, 0x10074c446; over land that mesh
    // is under the terrain.) Found once a picture for all decals, a row when the first of them reaches it.
    struct WaterRow { std::size_t begin = 0, end = 0; bool found = false; };
    std::vector<WaterRow> waterRows;
    std::vector<int> waterCells;
    const auto waterRow = [&](int z) {
        if (waterRows.empty()) waterRows.resize(static_cast<std::size_t>(maxZ));
        WaterRow& row = waterRows[static_cast<std::size_t>(z)];
        if (row.found) return row;
        row.found = true;
        row.begin = waterCells.size();
        const auto dry = [&](int x) { return source.Height(x, z) >= in.sea && source.Height(x, z + 1) >= in.sea; };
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
    const auto byte = [](float value) { return static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
    // Windows DrawOverlays 0x00738a50 draws nothing for a dynamic manager in a snapshot, and DrawDecals 0x00736790 takes only the
    // smooth decals (mask 0x91 instead of 0x11).
    const std::uint64_t mask = in.snapshot ? kEnabled | kDecal | kSmoothDecal : kEnabled | kDecal;
    for (int layer = kLandLayer; layer < kGroundLayers; ++layer) {
        if (in.snapshot && IsDynamicLayer(layer)) continue;
        const bool water = IsWaterLayer(layer);
        const std::uint32_t slots = source.Slots(layer);
        if (perf) perf->decals += slots;
        double arrays = 0;
        const platform::GroundTimer search{perf ? &perf->search : nullptr};
        for (std::uint32_t i = 0; i < slots; ++i) {
            constexpr bool compact = requires { source.Place(layer, i); };
            if constexpr (compact) {
                const auto& place = source.Place(layer, i);
                if ((place.flags & mask) != mask) continue;
                if (cull && !inView(place.rect)) {
                    source.KeepDecal(layer, i);
                    continue;
                }
            }
            const auto* there = source.Overlay(layer, i);
            if constexpr (!compact) {
                if (!there || (there->flags & mask) != mask) continue;   // DrawDecals' mask
            }
            const auto& overlay = *there;
            const int textureId = source.TextureId(overlay);
            if (!textureId) continue;
            if constexpr (!compact) {
                if (cull && !inView(overlay.rect)) {
                    source.OutOfView(overlay);
                    continue;
                }
            }
            const int x0 = std::max(0, overlay.rect.left), z0 = std::max(0, overlay.rect.top);
            // DrawRect (0x10072b342) hands the terrain view the rect with right / bottom + 1: the stored edges are inclusive cells
            const int x1 = std::min(maxX, overlay.rect.right + 1), z1 = std::min(maxZ, overlay.rect.bottom + 1);
            // Of those cells only the ones in view, as the original's subset draws clip each row to the view's columns
            // (DrawWaterSurfaceSubsetInViewFrustum 0x10074c446): a decal over the whole city costs what the view holds.
            // The same margin as inView, so every decal it lets through keeps at least one cell.
            const int zBegin = cull ? std::max(z0, rowBegin) : z0, zEnd = cull ? std::min(z1, rowEnd) : z1;
            const platform::GroundTimer build{perf ? &arrays : nullptr};
            source.Visiting(layer, i, overlay, textureId);
            if (x1 <= x0 || z1 <= z0) continue;
            const std::uint8_t rgba[4] = {byte(overlay.color[0]), byte(overlay.color[1]), byte(overlay.color[2]), byte(overlay.alpha)};
            if (rgba[3] == 0) continue;
            const auto vertex = [&](int x, int z) {
                const float wx = static_cast<float>(x) * 16.0f, wz = static_cast<float>(z) * 16.0f;
                float wy = source.Height(x, z);
                if (water) wy = std::max(wy, in.sea);
                const cS3DMatrix4& m = overlay.texMatrix;   // row vectors: (x, y, z, 1) * m
                GroundVertex out{wx, wy, wz, {rgba[0], rgba[1], rgba[2], rgba[3]}, 0, 0, 0, 0};
                out.u = wx * m.m[0][0] + wy * m.m[1][0] + wz * m.m[2][0] + m.m[3][0];
                out.v = wx * m.m[0][1] + wy * m.m[1][1] + wz * m.m[2][1] + m.m[3][1];
                return out;
            };
            const auto addCell = [&](int x, int z) {
                const GroundVertex a = vertex(x, z), b = vertex(x + 1, z), c = vertex(x, z + 1), d = vertex(x + 1, z + 1);
                AddCell(triangles, a, b, c, d, source.Flipped(x, z));
            };
            const std::size_t first = triangles.size();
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
            if (triangles.size() == first) continue;
            const int wrap = (overlay.flags & (kHeightMap | kTransformed)) ? 3 : 2;   // GD 2 clamp, 3 repeat
            draw(DecalDraw{layer, overlay.drawMode < 5 ? overlay.drawMode : 0, textureId, wrap, (overlay.flags & kHeightMap) ? 2 : wrap, first, triangles.size() - first});
        }
        if (perf) perf->search -= arrays;
    }
}

}  // namespace scene
