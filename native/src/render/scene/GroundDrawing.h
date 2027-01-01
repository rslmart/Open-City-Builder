// The ground as the drawing keeps it (built-in mod "simthread", port): the overlays (shadows, decals), the terrain's heights and
// the hills' shade as resources, and in each picture's packet the light, the sea and the view. Prepare builds the shadow and decal
// arrays from them and needs no city lock: it reads the link only. The city's side is sc4/GroundScene.h.
//
// Also the city's light (Light.h), sent when it changes, with what it needs of the ground: the crests' own height with hill shadows,
// the vertices' normals without. LightColor, LightColorAt and ModelLight give the lighting manager's results to the bit.
//
// And what the terrain view draws with (sc4/cSTETerrainView3D, which keeps its arrays and fills them from here): the vertices' colours,
// texture layers, flags and water, the terrain's own values and the cells levelled under lots. `news` says what changed.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <vector>

#include "render/scene/GroundArrays.h"
#include "render/scene/Light.h"
#include "render/scene/SceneLink.h"

namespace scene {

constexpr int kTileShift = 5, kTileSide = 1 << kTileShift;   // vertices

struct GroundResource : Returnable {
    // The tiles of one number a vertex are those from Heights to Water.
    enum class Kind : std::uint8_t { Overlay, Heights, Crests, CrestLevels, NormalsX, NormalsY, NormalsZ, Splits, Water, Flags, Layers, Colours, Light, Terrain, Level, Pipes };
    explicit GroundResource(Kind k) : kind(k) {}
    const Kind kind;
};
struct OverlayResource : GroundResource {   // a copy of a cOverlay
    OverlayResource() : GroundResource(Kind::Overlay) {}
    std::uint8_t layer = 0, drawMode = 0;
    std::uint32_t slot = 0, added = 0;   // added: cOverlay's
    int textureId = 0;
    std::uint64_t resourceId = 0;   // of the texture
    std::uint64_t flags = 0;
    cRZRect rect;
    cS3DMatrix4 texMatrix, shadowMatrix;
    float alpha = 0.0f, color[3] = {};
    void* texture = nullptr;   // the city's references (only its side looks at what they are): a texture, or a label's text
    void* text = nullptr;
};
template <class Value>
struct TileOf : GroundResource {
    explicit TileOf(Kind k) : GroundResource(k) {}
    int tilesX = 0, tilesZ = 0, tile = 0;   // the grid, and the place in it (row by row)
    Value values[kTileSide * kTileSide] = {};
};
// Of a grid with one value per terrain vertex: the altitude, how far the hills' shadow stands above it, the height of that shadow, a
// component of the normal, 1 where the cell's other diagonal is used, or the water's depth.
using TileResource = TileOf<float>;
using FlagTile = TileOf<std::uint16_t>;          // kDrawnFlags of the vertex's flags
using SurfaceLayers = std::array<std::uint8_t, 12>;   // cSTETerrain::Vertex::surface from 6 on: three texture keys with their alphas
using LayerTile = TileOf<SurfaceLayers>;
using SurfaceColours = std::array<std::uint8_t, 6>;   // the surface's first six bytes: the two light colours
using ColourTile = TileOf<SurfaceColours>;
using PipeTile = TileOf<std::uint8_t>;   // what the view of the pipes draws in the cell that the vertex starts
constexpr std::uint16_t kDrawnFlags = 0x3260;    // the hidden triangles, their winding and the cell's diagonal
constexpr std::uint16_t kHiddenEven = 0x0020, kHiddenOdd = 0x0040;

// What the terrain view draws with besides the vertices.
struct TerrainState {
    std::int32_t type = 0;
    float sea = 0.0f, lowest = 0.0f, highest = 0.0f, night = 0.0f;
    float side[4][3] = {};                          // the light of the city's four edges
    bool grid = false, plumbing = false, water = true;   // what is shown
    std::uint32_t pipeColours[4] = {};                  // of the view of the pipes, while it is shown
    std::uint32_t lightings = 0, waterColours = 0;   // move when the surface was lit / the water is to be coloured anew
    friend bool operator==(const TerrainState&, const TerrainState&) = default;
};
struct TerrainResource : GroundResource {
    TerrainResource() : GroundResource(Kind::Terrain) {}
    TerrainState state;
};
struct LevelCell {   // a cell drawn level under a lot
    int x = 0, z = 0;
    float height = 0.0f;
    std::uint8_t light[3] = {};
};
struct LevelResource : GroundResource {
    LevelResource() : GroundResource(Kind::Level) {}
    LevelCell cell;
};
enum TerrainPart : std::uint8_t { kPartHeights = 1, kPartWater = 2, kPartFlags = 4, kPartLayers = 8, kPartColours = 16, kPartPipes = 32, kPartAll = 63 };   // of a tile

struct LightResource : GroundResource {
    LightResource() : GroundResource(Kind::Light) {}
    Light light;   // its maps point into the pixels below
    Daylight day;  // the clock's part of it; the night is the terrain's
    cS3DVector3 scatterFrom{0, 0, 0}, scatterAlong{0, 0, 0};   // the scatter colour's share grows with the way between them, squared; no way: there is none
    LightTuning tuning;
    struct Pixels { std::vector<std::uint32_t> of[2]; };
    std::shared_ptr<const Pixels> pixels;   // the same through the day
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
    std::uint64_t light = 0;    // cSC4LightingManager::ModelLightRevision; 0: no lighting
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
        if (Take()) Build();
    }
    // The first half: reads the link. True: there was a packet and it is whole. The arrays may be drawn as they are until the next Build: what
    // they were built from, and so its textures, stays that long.
    bool Take() {
        link.FinishPicture(arraysAt_);
        if (!link.Acquire(++picture_, [this](const GroundResource* before, const GroundResource* now) { Apply(before, now); })) return false;
        built_ = false;
        ready_ = link.Current().complete;
        whole_ = ready_ && grids_[kHeights].Whole(link.Current().body) && grids_[kSplits].Whole(link.Current().body) && grids_[kWater].Whole(link.Current().body);
        lightRevision_ = 0;
        if (!ready_) return false;
        const GroundPicture& in = link.Current().body;
        if (light_) lightRevision_ = in.light;
        vertsX_ = in.vertsX;
        vertsZ_ = in.vertsZ;
        return true;
    }
    // The second: the arrays, which hold only what is within the rows in view. They read no link, so this may be done for every picture
    // while the drawing's own view moves; drawn: its rows, in place of the packet's.
    void Build(const ViewRows* drawn = nullptr) {
        if (!ready_) return;
        auto* perf = platform::OnMainThread() && platform::timingGroundBuild ? &platform::groundFrameStats : nullptr;
        built_ = !drawn;
        const GroundPicture& in = link.Current().body;
        if (levelsStale_ || levelled_.size() != static_cast<std::size_t>(in.vertsX) * static_cast<std::size_t>(in.vertsZ)) {   // before both: the arrays are built on the cells' heights
            levelled_.assign(static_cast<std::size_t>(in.vertsX) * static_cast<std::size_t>(in.vertsZ), kNotLevel);
            for (const auto& [at, cell] : levels_)
                if (at.first < in.vertsZ && at.second < in.vertsX) levelled_[static_cast<std::size_t>(at.first) * static_cast<std::size_t>(in.vertsX) + static_cast<std::size_t>(at.second)] = cell->height;
            levelsStale_ = false;
        }
        ShadowView shadowView = in.shadows.view;
        DecalView decalView = in.decals.view;
        if (drawn) shadowView.rows = decalView.rows = *drawn;
        if (shadowsStale_ || !(in.hill == hill_) || !SameView(shadowView, shadowView_.view)) {
            shadowView_.Set(shadowView);
            hill_ = in.hill;
            shadows.batches.clear();
            shadowsRoom_.Empty(shadows.vertices);   // a hundred megabytes at the farthest view
            shadows.live = 0;
            shadowsUsed.clear();
            Source source{*this, in, shadowsUsed};
            BuildShadows(shadowView_.view, source, shadows, perf);
            shadowsStale_ = false;
            ++shadowBuilds;
        }
        if (decalsStale_ || !SameView(decalView, decalView_.view)) {
            decalView_.Set(decalView);
            decals.draws.clear();
            decalsRoom_.Empty(decals.vertices);
            decalsUsed.clear();
            Source source{*this, in, decalsUsed};
            BuildDecals(decalView_.view, source, decals.vertices, [this](const DecalDraw& draw) { decals.draws.push_back(draw); }, perf);
            decalsStale_ = false;
            ++decalBuilds;
        }
        arraysAt_ = picture_;
    }
    // The arrays are those of the packet with this number, and for its own view.
    bool Ready(std::uint64_t serial) { return built_ && ready_ && link.Current().body.serial == serial; }

    // ---- the terrain view's part ----
    // What came since the view last looked. It takes them out; the cells only while it follows this copy.
    struct News {
        std::vector<std::uint8_t> tiles;   // TerrainPart, by tile
        std::vector<std::pair<LevelCell, bool>> levels;   // true: drawn level, false: no longer
        bool any = false, wantLevels = false;
        void All() {
            tiles.assign(tiles.size(), kPartAll);
            any = true;
        }
    } news;
    bool HasTerrain() const { return terrain_ != nullptr; }   // a baseline has it whole
    const TerrainState& Terrain() const { return terrain_->state; }
    int TilesX() const { return flags_.tilesX; }
    float Altitude(int x, int z) const { return grids_[kHeights].At(x, z); }
    float WaterDepth(int x, int z) const { return grids_[kWater].At(x, z); }
    std::uint16_t Flags(int x, int z) const { return flags_.At(x, z); }
    const SurfaceLayers& Layers(int x, int z) const { return layers_.At(x, z); }
    const SurfaceColours& Colours(int x, int z) const { return colours_.At(x, z); }
    std::uint8_t Pipe(int x, int z) const {   // 0: nothing, also where none was sent
        const auto tile = static_cast<std::size_t>((z >> kTileShift) * pipes_.tilesX + (x >> kTileShift));
        return tile < pipes_.tiles.size() && pipes_.tiles[tile] ? pipes_.At(x, z) : 0;
    }
    // Changes sent after the packet, read on while the caller holds the city lock. What Prepare built stays as it is.
    void ReadOn() {
        link.ReadOn(picture_, [this](const GroundResource* before, const GroundResource* now) { Apply(before, now); });
    }

    // The light of the last packet, as the manager with this revision gives it; 0: there is none, and nothing below may be asked.
    std::uint64_t LightRevision() const { return lightRevision_; }
    void TakeLight(std::uint64_t revision) { lightRevision_ = light_ ? revision : 0; }   // read on to this one
    cS3DVector3 GlobalLight() const { return Shown().global; }
    bool HillShadows() const { return Shown().hillShadows; }
    Daylight Day() const {
        if (holds_) return heldDay_;
        Daylight day = light_ ? light_->day : Daylight{};
        if (terrain_) day.night = terrain_->state.night;
        return day;
    }
    // All that is asked here goes by this daylight until null. Taken back before the next Take.
    void HoldDaylight(const Daylight* day) {
        holds_ = day && light_;
        if (!holds_) return;
        heldDay_ = *day;
        held_ = light_->light;
        held_.global = day->global;
    }
    // The second light colour of a vertex. The city's is of the newest light; for another one it is made from the first (cSC4LightingManager::GetTerrainVertexColors).
    std::array<std::uint8_t, 3> FloorColour(int x, int z) const {
        const SurfaceColours& own = Colours(x, z);
        if (!holds_ || (SameVector(heldDay_.floor, light_->day.floor) && SameVector(heldDay_.scatter, light_->day.scatter))) return {own[3], own[4], own[5]};
        const cS3DVector3 &from = light_->scatterFrom, &along = light_->scatterAlong, &floor = heldDay_.floor, &scatter = heldDay_.scatter;
        const float way = (static_cast<float>(z) * 16.0f - from.z) * along.z - from.y * along.y + (static_cast<float>(x) * 16.0f - from.x) * along.x;
        const float share = way * way, whole = share < 0.99f ? 1.0f / (255.0f * (1.0f - share)) : 0.0f;
        return {LightByte(static_cast<float>(own[0]) * whole * floor.x + scatter.x * share), LightByte(static_cast<float>(own[1]) * whole * floor.y + scatter.y * share),
                LightByte(static_cast<float>(own[2]) * whole * floor.z + scatter.z * share)};
    }
    cS3DVector3 LightColor(const cS3DVector3& direction) const { return scene::LightColor(light_->light, light_->tuning, direction); }
    cS3DVector3 LightColorAt(const cS3DVector3& normal, const cS3DVector3& position) const {
        return scene::LightColorAt(light_->light, light_->tuning, LightSource{*this}, normal, position);
    }
    cS3DVector3 ModelLight(const cS3DBoundingBox& box, ModelShadow shadow) const {
        return scene::ModelLight(Shown(), light_->tuning, LightSource{*this}, box, shadow);
    }

    // The ground of the picture being drawn, for the walks of sc4/TerrainWalks.h. Only while HasSurface(serial).
    struct Surface {
        const GroundDrawing& ground;
        const GroundPicture& in;
        int CellsX() const { return in.vertsX - 1; }
        int CellsZ() const { return in.vertsZ - 1; }
        float Altitude(int x, int z) const { return ground.grids_[kHeights].At(x, z); }
        float WaterDepth(int x, int z) const { return ground.grids_[kWater].At(x, z); }
        bool Flipped(int x, int z) const { return ground.grids_[kSplits].At(x, z) != 0.0f; }
    };
    bool HasSurface(std::uint64_t serial) { return whole_ && ready_ && link.Current().body.serial >= serial; }   // false: only older packets, or a tile is missing
    Surface CurrentSurface() { return {*this, link.Current().body}; }

    std::size_t ArrayBytes() const {   // of the prepared shadows and decals
        return (decals.vertices.capacity() + shadows.vertices.capacity()) * sizeof(GroundVertex);
    }
    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        ready_ = whole_ = false;
        shadowsStale_ = decalsStale_ = levelsStale_ = true;
        shadows = {};
        decals = {};
        shadowsUsed.clear();
        decalsUsed.clear();
        for (auto& layer : overlays_) layer.clear();
        for (auto& layer : places_) layer.clear();
        for (auto& grid : grids_) grid = {};
        flags_ = {};
        layers_ = {};
        colours_ = {};
        pipes_ = {};
        levels_.clear();
        terrain_ = nullptr;
        news = {};
        light_ = nullptr;
        holds_ = false;
        lightRevision_ = 0;
        link.Drop();
    }

    GroundLink link;
    ShadowArrays shadows;
    DecalArrays decals;
    std::vector<const OverlayResource*> shadowsUsed, decalsUsed;   // whose textures the arrays name; alive as long as the arrays stand
    unsigned shadowBuilds = 0, decalBuilds = 0;
    std::uint64_t sentLight = 0;   // the city's: the light revision of its last packet; 0: that packet is not whole
    std::uint64_t sent = 0;        // the city's: the serial of the last whole one

private:
    template <class Value>
    struct GridOf {
        using Tile = TileOf<Value>;
        int tilesX = 0, tilesZ = 0;
        std::vector<const Tile*> tiles;
        const Value& At(int x, int z) const {
            const Tile* tile = tiles[static_cast<std::size_t>((z >> kTileShift) * tilesX + (x >> kTileShift))];
            return tile->values[(z & (kTileSide - 1)) * kTileSide + (x & (kTileSide - 1))];
        }
        bool Whole(const GroundPicture& in) const {
            return !tiles.empty() && tilesX == (in.vertsX + kTileSide - 1) >> kTileShift && tilesZ == (in.vertsZ + kTileSide - 1) >> kTileShift &&
                   std::find(tiles.begin(), tiles.end(), nullptr) == tiles.end();
        }
        void Set(const Tile& tile) {
            if (tile.tilesX != tilesX || tile.tilesZ != tilesZ) {
                tilesX = tile.tilesX;
                tilesZ = tile.tilesZ;
                tiles.assign(static_cast<std::size_t>(tilesX) * static_cast<std::size_t>(tilesZ), nullptr);
            }
            tiles[static_cast<std::size_t>(tile.tile)] = &tile;
        }
        void Forget(const Tile& tile) {
            if (static_cast<std::size_t>(tile.tile) < tiles.size() && tiles[static_cast<std::size_t>(tile.tile)] == &tile) tiles[static_cast<std::size_t>(tile.tile)] = nullptr;
        }
    };
    struct Source {
        const GroundDrawing& ground;
        const GroundPicture& in;
        std::vector<const OverlayResource*>& used;
        std::uint32_t Slots(int layer) const { return static_cast<std::uint32_t>(ground.overlays_[layer].size()); }
        const OverlayResource* Overlay(int layer, std::uint32_t slot) const { return ground.overlays_[layer][slot]; }
        const OverlayPlace& Place(int layer, std::uint32_t slot) const { return ground.places_[layer][slot]; }
        // Offscreen decals still name their textures, including those whose id is zero.
        void KeepDecal(int layer, std::uint32_t slot) { used.push_back(Overlay(layer, slot)); }
        int TextureId(const OverlayResource& overlay) { used.push_back(&overlay); return overlay.textureId; }
        std::uint64_t ResourceId(const OverlayResource& overlay) const { return overlay.resourceId; }
        float Height(int x, int z) const { return ground.grids_[kHeights].At(x, z); }
        bool Flipped(int x, int z) const { return ground.grids_[kSplits].At(x, z) != 0.0f; }
        MeshCell Mesh(int x, int z) const { return ground.Mesh(x, z, in.vertsX); }
        float Falloff(const cS3DVector2& position) const {   // a centre off the map: 0; the city would read a crest beside the array
            if (!in.hill.known) return 1.0f;
            const int x = static_cast<int>(std::floor(position.x * 0.0625f)), z = static_cast<int>(std::floor(position.y * 0.0625f));
            return x < 0 || z < 0 || x >= in.vertsX || z >= in.vertsZ ? 0.0f : in.hill.Strength(ground.grids_[kCrests].At(x, z));
        }
        void Visiting(int, std::uint32_t, const OverlayResource&, int) const {}
    };

    struct LightSource {
        const GroundDrawing& ground;
        // The manager's crest array runs along the view: its place back to the vertex.
        bool Crest(std::int32_t index, float& crest) const {
            const Light& light = ground.light_->light;
            if (index < 0 || index >= ground.vertsX_ * ground.vertsZ_) return false;
            const int byX = std::abs(light.strideX), byZ = std::abs(light.strideZ), major = std::max({byX, byZ, 1});
            int x = byX > byZ ? index / major : index % major, z = byX > byZ ? index % major : index / major;
            if (light.strideX < 0) x = ground.vertsX_ - 1 - x;
            if (light.strideZ < 0) z = ground.vertsZ_ - 1 - z;
            crest = ground.grids_[kCrestLevels].At(x, z);
            return true;
        }
        cS3DVector3 Normal(float x, float z) const {
            return LerpedNormal(x, z, [this](int cx, int cz, int axis) { return ground.grids_[kNormals + axis].At(cx, cz); });
        }
    };

    void Apply(const GroundResource* before, const GroundResource* now) {
        for (const GroundResource* r : {before, now}) {
            if (!r) continue;
            if (r->kind == GroundResource::Kind::Overlay) {
                const auto& overlay = *static_cast<const OverlayResource*>(r);
                auto& slots = overlays_[overlay.layer];
                auto& places = places_[overlay.layer];
                if (overlay.slot >= slots.size()) {
                    slots.resize(overlay.slot + 1, nullptr);
                    places.resize(slots.size());
                }
                if (r == now) {
                    slots[overlay.slot] = &overlay;
                    constexpr auto mask = kEnabled | kShadow | kDecal | kSmoothDecal;
                    places[overlay.slot] = {overlay.rect, static_cast<std::uint32_t>(overlay.flags & mask) |
                                                         (overlay.texture ? OverlayPlace::kHasTexture : 0)};
                } else if (slots[overlay.slot] == &overlay) {
                    slots[overlay.slot] = nullptr;
                    places[overlay.slot] = {};
                }
                if (overlay.flags & kShadow) shadowsStale_ = true;
                if (overlay.flags & kDecal) decalsStale_ = true;
            } else if (r->kind == GroundResource::Kind::Light) {
                light_ = static_cast<const LightResource*>(now);
            } else if (r->kind == GroundResource::Kind::Terrain) {
                terrain_ = static_cast<const TerrainResource*>(now);
                news.any = true;
            } else if (r->kind == GroundResource::Kind::Level) {
                const LevelCell& cell = static_cast<const LevelResource*>(r)->cell;
                if (r == now) levels_[{cell.z, cell.x}] = &cell;
                else if (const auto at = levels_.find({cell.z, cell.x}); at != levels_.end() && at->second == &cell) levels_.erase(at);
                shadowsStale_ = decalsStale_ = levelsStale_ = true;
                if (news.wantLevels && (r == now || !now)) news.levels.emplace_back(cell, r == now);
                news.any = true;
            } else if (r->kind == GroundResource::Kind::Flags) {
                Apply(flags_, *static_cast<const FlagTile*>(r), r == now, kPartFlags);
                shadowsStale_ = decalsStale_ = true;   // the hidden triangles
            } else if (r->kind == GroundResource::Kind::Layers) {
                Apply(layers_, *static_cast<const LayerTile*>(r), r == now, kPartLayers);
            } else if (r->kind == GroundResource::Kind::Colours) {
                Apply(colours_, *static_cast<const ColourTile*>(r), r == now, kPartColours);
            } else if (r->kind == GroundResource::Kind::Pipes) {
                Apply(pipes_, *static_cast<const PipeTile*>(r), r == now, 0);   // read where it is drawn
            } else {
                const int grid = static_cast<int>(r->kind) - static_cast<int>(GroundResource::Kind::Heights);
                Apply(grids_[grid], *static_cast<const TileResource*>(r), r == now, grid == kHeights ? kPartHeights : grid == kWater ? kPartWater : 0);
                if (r->kind <= GroundResource::Kind::Crests || grid == kSplits) shadowsStale_ = true;
                if (grid == kHeights || grid == kSplits) decalsStale_ = true;
            }
        }
    }

    template <class Value>
    void Apply(GridOf<Value>& grid, const TileOf<Value>& tile, bool comes, int part) {
        if (!comes) return grid.Forget(tile);
        grid.Set(tile);
        if (!part) return;
        news.tiles.resize(grid.tiles.size());
        news.tiles[static_cast<std::size_t>(tile.tile)] |= static_cast<std::uint8_t>(part);
        news.any = true;
    }

    // The cell as the terrain view draws it. (A copy that has no flags yet: the whole ground.)
    MeshCell Mesh(int x, int z, int vertsX) const {
        MeshCell cell;
        cell.height = levelled_[static_cast<std::size_t>(z) * static_cast<std::size_t>(vertsX) + static_cast<std::size_t>(x)];
        cell.level = cell.height != kNotLevel;
        const auto tile = static_cast<std::size_t>((z >> kTileShift) * flags_.tilesX + (x >> kTileShift));
        if (cell.level || tile >= flags_.tiles.size() || !flags_.tiles[tile]) return cell;
        const std::uint16_t flags = flags_.At(x, z);
        cell.even = (flags & kHiddenEven) == 0;
        cell.odd = (flags & kHiddenOdd) == 0;
        return cell;
    }

    std::uint64_t picture_ = 0, arraysAt_ = 0;   // the second: when the arrays were last built, or were right
    bool ready_ = false, built_ = false, whole_ = false, shadowsStale_ = true, decalsStale_ = true, levelsStale_ = true;
    SpareRoom shadowsRoom_, decalsRoom_;   // of the arrays' vertices
    KeptView<ShadowView> shadowView_;   // what the arrays were built for
    KeptView<DecalView> decalView_;
    HillShade hill_;
    std::vector<const OverlayResource*> overlays_[kGroundLayers];   // by slot: the draw order
    std::vector<OverlayPlace> places_[kGroundLayers];   // same slots, in draw order
    enum { kHeights, kCrests, kCrestLevels, kNormals, kSplits = kNormals + 3, kWater, kGrids };   // the tiles' kinds, in their order
    GridOf<float> grids_[kGrids];
    GridOf<std::uint16_t> flags_;
    static constexpr float kNotLevel = std::numeric_limits<float>::lowest();
    std::map<std::pair<int, int>, const LevelCell*> levels_;   // levelled under lots, by z, x
    std::vector<float> levelled_;   // their heights by vertex, for the arrays; kNotLevel: none
    GridOf<SurfaceLayers> layers_;
    GridOf<SurfaceColours> colours_;
    GridOf<std::uint8_t> pipes_;
    const TerrainResource* terrain_ = nullptr;
    const Light& Shown() const { return holds_ ? held_ : light_->light; }
    const LightResource* light_ = nullptr;
    Light held_;
    Daylight heldDay_;
    bool holds_ = false;
    std::uint64_t lightRevision_ = 0;
    int vertsX_ = 0, vertsZ_ = 0;
};

}  // namespace scene
