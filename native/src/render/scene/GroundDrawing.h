// The ground as the drawing keeps it (built-in mod "simthread", port): the overlays (shadows, decals), the terrain's heights and
// the hills' shade as resources, and in each picture's packet the light, the sea and the view. Prepare builds the shadow and decal
// arrays from them and needs no city lock: it reads the link only. The city's side is sc4/GroundScene.h.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "render/scene/GroundArrays.h"
#include "render/scene/SceneLink.h"

namespace scene {

constexpr int kTileShift = 5, kTileSide = 1 << kTileShift;   // vertices

struct GroundResource : Returnable {
    enum class Kind : std::uint8_t { Overlay, Heights, Crests, Splits, Water };
    explicit GroundResource(Kind k) : kind(k) {}
    const Kind kind;
};
struct OverlayResource : GroundResource {   // a copy of a cOverlay
    OverlayResource() : GroundResource(Kind::Overlay) {}
    std::uint8_t layer = 0, drawMode = 0;
    std::uint32_t slot = 0;
    int textureId = 0;
    std::uint64_t flags = 0;
    cRZRect rect;
    cS3DMatrix4 texMatrix, shadowMatrix;
    float alpha = 0.0f, color[3] = {};
    void* texture = nullptr;   // the city's references (only its side looks at what they are): a texture, or a label's text
    void* text = nullptr;
};
struct TileResource : GroundResource {   // of a grid with one value per terrain vertex: the altitude, how far the hills' shadow stands above it,
    // 1 where the cell's other diagonal is used, or the water's depth
    explicit TileResource(Kind k) : GroundResource(k) {}
    int tilesX = 0, tilesZ = 0, tile = 0;   // the grid, and the place in it (row by row)
    float values[kTileSide * kTileSide] = {};
};

// A view with row tables of its own.
template <class View>
class KeptView {
public:
    KeptView() = default;
    KeptView(const KeptView&) = delete;
    KeptView& operator=(const KeptView&) = delete;
    KeptView(KeptView&&) = default;   // the rows move with their memory: the view's pointers hold
    KeptView& operator=(KeptView&&) = default;
    void Set(const View& from) {
        view = from;
        const int begin = from.rows.rowBegin, end = from.rows.rowEnd;
        if (!from.rows.known || begin >= end) return;
        colStart_.resize(static_cast<std::size_t>(end));
        colEnd_.resize(static_cast<std::size_t>(end));
        std::copy(from.rows.colStart + begin, from.rows.colStart + end, colStart_.begin() + begin);
        std::copy(from.rows.colEnd + begin, from.rows.colEnd + end, colEnd_.begin() + begin);
        view.rows.colStart = colStart_.data();
        view.rows.colEnd = colEnd_.data();
    }
    View view;

private:
    std::vector<std::int32_t> colStart_, colEnd_;
};

struct GroundPicture {
    std::uint64_t serial = 0;   // counts the packets
    int vertsX = 0, vertsZ = 0;
    float lowest = 0.0f, highest = 0.0f;   // the terrain's range
    HillShade hill;
    KeptView<ShadowView> shadows;
    KeptView<DecalView> decals;
};
using GroundLink = SceneLink<GroundResource, GroundPicture>;

class GroundDrawing {
public:
    explicit GroundDrawing(std::size_t byteLimit) : link(byteLimit) {}

    // Takes the newest packet, if there is one, and builds what no longer fits it. The picture before is drawn by now.
    void Prepare() {
        link.FinishPicture(picture_);
        if (!link.Acquire(++picture_, [this](const GroundResource* before, const GroundResource* now) { Apply(before, now); })) return;
        ready_ = link.Current().complete;
        whole_ = ready_ && heights_.Whole(link.Current().body) && splits_.Whole(link.Current().body) && water_.Whole(link.Current().body);
        if (!ready_) return;
        const GroundPicture& in = link.Current().body;
        if (shadowsStale_ || !(in.hill == hill_) || !SameView(in.shadows.view, shadowView_.view)) {
            shadowView_.Set(in.shadows.view);
            hill_ = in.hill;
            shadows = {};
            shadowsUsed.clear();
            Source source{*this, in, shadowsUsed};
            BuildShadows(shadowView_.view, source, shadows);
            shadowsStale_ = false;
            ++shadowBuilds;
        }
        if (decalsStale_ || !SameView(in.decals.view, decalView_.view)) {
            decalView_.Set(in.decals.view);
            decals.draws.clear();
            decals.vertices.clear();
            decalsUsed.clear();
            Source source{*this, in, decalsUsed};
            BuildDecals(decalView_.view, source, decals.vertices, [this](const DecalDraw& draw) { decals.draws.push_back(draw); });
            decalsStale_ = false;
            ++decalBuilds;
        }
    }
    // The arrays are those of the packet with this number.
    bool Ready(std::uint64_t serial) { return ready_ && link.Current().body.serial == serial; }

    // The ground of the picture being drawn, for the walks of sc4/TerrainWalks.h. Only while HasSurface(serial).
    struct Surface {
        const GroundDrawing& ground;
        const GroundPicture& in;
        int CellsX() const { return in.vertsX - 1; }
        int CellsZ() const { return in.vertsZ - 1; }
        float Altitude(int x, int z) const { return ground.heights_.At(x, z); }
        float WaterDepth(int x, int z) const { return ground.water_.At(x, z); }
        bool Flipped(int x, int z) const { return ground.splits_.At(x, z) != 0.0f; }
    };
    bool HasSurface(std::uint64_t serial) { return whole_ && Ready(serial); }   // false: no packet with this number, or a tile is missing
    Surface CurrentSurface() { return {*this, link.Current().body}; }

    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        ready_ = whole_ = false;
        shadowsStale_ = decalsStale_ = true;
        shadows = {};
        decals = {};
        shadowsUsed.clear();
        decalsUsed.clear();
        for (auto& layer : overlays_) layer.clear();
        heights_ = crests_ = splits_ = water_ = {};
        link.Drop();
    }

    GroundLink link;
    ShadowArrays shadows;
    DecalArrays decals;
    std::vector<const OverlayResource*> shadowsUsed, decalsUsed;   // whose textures the arrays name; alive as long as the arrays stand
    unsigned shadowBuilds = 0, decalBuilds = 0;

private:
    struct Grid {
        int tilesX = 0, tilesZ = 0;
        std::vector<const TileResource*> tiles;
        float At(int x, int z) const {
            const TileResource* tile = tiles[static_cast<std::size_t>((z >> kTileShift) * tilesX + (x >> kTileShift))];
            return tile->values[(z & (kTileSide - 1)) * kTileSide + (x & (kTileSide - 1))];
        }
        bool Whole(const GroundPicture& in) const {
            return !tiles.empty() && tilesX == (in.vertsX + kTileSide - 1) >> kTileShift && tilesZ == (in.vertsZ + kTileSide - 1) >> kTileShift &&
                   std::find(tiles.begin(), tiles.end(), nullptr) == tiles.end();
        }
        void Set(const TileResource& tile) {
            if (tile.tilesX != tilesX || tile.tilesZ != tilesZ) {
                tilesX = tile.tilesX;
                tilesZ = tile.tilesZ;
                tiles.assign(static_cast<std::size_t>(tilesX) * static_cast<std::size_t>(tilesZ), nullptr);
            }
            tiles[static_cast<std::size_t>(tile.tile)] = &tile;
        }
        void Forget(const TileResource& tile) {
            if (static_cast<std::size_t>(tile.tile) < tiles.size() && tiles[static_cast<std::size_t>(tile.tile)] == &tile) tiles[static_cast<std::size_t>(tile.tile)] = nullptr;
        }
    };
    struct Source {
        const GroundDrawing& ground;
        const GroundPicture& in;
        std::vector<const OverlayResource*>& used;
        std::uint32_t Slots(int layer) const { return static_cast<std::uint32_t>(ground.overlays_[layer].size()); }
        const OverlayResource* Overlay(int layer, std::uint32_t slot) const { return ground.overlays_[layer][slot]; }
        int TextureId(const OverlayResource& overlay) { used.push_back(&overlay); return overlay.textureId; }
        float Height(int x, int z) const { return ground.heights_.At(x, z); }
        bool Flipped(int x, int z) const { return ground.splits_.At(x, z) != 0.0f; }
        float Falloff(const cS3DVector2& position) const {
            if (!in.hill.known) return 1.0f;
            const int x = static_cast<int>(std::floor(position.x * 0.0625f)), z = static_cast<int>(std::floor(position.y * 0.0625f));
            return x < 0 || z < 0 || x >= in.vertsX || z >= in.vertsZ ? 0.0f : in.hill.Strength(ground.crests_.At(x, z));
        }
        void Visiting(int, std::uint32_t, const OverlayResource&, int) const {}
        void OutOfView(const OverlayResource&) const {}
    };

    void Apply(const GroundResource* before, const GroundResource* now) {
        for (const GroundResource* r : {before, now}) {
            if (!r) continue;
            if (r->kind == GroundResource::Kind::Overlay) {
                const auto& overlay = *static_cast<const OverlayResource*>(r);
                auto& slots = overlays_[overlay.layer];
                if (overlay.slot >= slots.size()) slots.resize(overlay.slot + 1, nullptr);
                if (r == now) slots[overlay.slot] = &overlay;
                else if (slots[overlay.slot] == &overlay) slots[overlay.slot] = nullptr;
                if (overlay.flags & kShadow) shadowsStale_ = true;
                if (overlay.flags & kDecal) decalsStale_ = true;
            } else {
                const auto& tile = *static_cast<const TileResource*>(r);
                using Kind = GroundResource::Kind;
                Grid& grid = r->kind == Kind::Heights ? heights_ : r->kind == Kind::Crests ? crests_ : r->kind == Kind::Splits ? splits_ : water_;
                if (r == now) grid.Set(tile);
                else grid.Forget(tile);
                if (r->kind != Kind::Water) shadowsStale_ = true;
                if (r->kind == Kind::Heights || r->kind == Kind::Splits) decalsStale_ = true;
            }
        }
    }

    std::uint64_t picture_ = 0;
    bool ready_ = false, whole_ = false, shadowsStale_ = true, decalsStale_ = true;
    KeptView<ShadowView> shadowView_;   // what the arrays were built for
    KeptView<DecalView> decalView_;
    HillShade hill_;
    std::vector<const OverlayResource*> overlays_[kGroundLayers];   // by slot: the draw order
    Grid heights_, crests_, splits_, water_;
};

}  // namespace scene
