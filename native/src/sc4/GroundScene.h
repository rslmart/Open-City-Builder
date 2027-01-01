// The city's side of the ground's scene (built-in mod "simthread", port; the drawing's side is render/scene/GroundDrawing.h): the
// overlays of the five managers, the terrain's heights, the hills' shade and the light, sent when they change. Made with the city view while
// the mod is on (app/NativeModelMaker.cpp); every call is made with the city lock held.
//
// What changed: the overlay managers name the slots (OverlayChanges), the terrain the range of altitudes written, the lighting
// manager has a revision. Only what differs from the copy sent last is sent, so the whole-map redisplay at a light change costs
// nothing unless the hills' shade moved with it.
//
// The terrain view's part (scene::TerrainState, the vertices' colours, layers, flags and water, the levelled cells) goes with it. Its redraws still hold the city lock: CatchUp sends what the city wrote after the packet.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "platform/CityLock.h"
#include "render/scene/GroundDrawing.h"
#include "rz/cRZAutoRefCount.h"
#include "sc4/LightingManager.h"
#include "sc4/OverlayManager.h"
#include "sc4/StepCopy.h"
#include "sc4/TerrainFeed.h"
#include "sc4/cSTETerrain.h"

namespace sc4 {

static_assert(scene::kEnabled == kOverlayFlagEnabled && scene::kTransformed == kOverlayFlagTransformed && scene::kShadow == kOverlayFlagShadow &&
              scene::kDecal == kOverlayFlagDecal && scene::kHeightMap == kOverlayFlagHeightMap && scene::kSmoothDecal == kOverlayFlagSmoothDecal);

class cGroundScene {
public:
    // managers: by scene::GroundLayer; any may be null. They outlive the scene; the terrain it keeps, as the city and the model maker may
    // let it go first.
    cGroundScene(cSTETerrain& terrain, cSTEOverlayManager* const (&managers)[scene::kGroundLayers]) : drawing(ByteLimit(terrain)), terrain_(terrain) {
        feed.Resize(static_cast<int>(terrain.CellCountX()) + 1, static_cast<int>(terrain.CellCountZ()) + 1);
        terrain_.SetFeed(&feed);
        for (int layer = 0; layer < scene::kGroundLayers; ++layer) {
            layers_[layer].manager = managers[layer];
            if (managers[layer]) managers[layer]->SetChanges(&layers_[layer].changes);
        }
    }
    ~cGroundScene() {
        platform::AssertCityOwner("cGroundScene");
        terrain_.SetFeed(nullptr);
        for (Layer& layer : layers_)
            if (layer.manager) layer.manager->SetChanges(nullptr);
        drawing.Drop();
        FreeReturned();
    }
    cGroundScene(const cGroundScene&) = delete;
    cGroundScene& operator=(const cGroundScene&) = delete;

    // The next picture's packet, with the changes that belong before it. The views' row tables are copied.
    void Extract(const scene::ShadowView& shadowView, const scene::DecalView& decalView, const cSC4LightingManager* lighting,
                 const scene::TerrainState& terrain = {}) {
        platform::AssertCityOwner("cGroundScene::Extract");
        FreeReturned();
        const int vertsX = static_cast<int>(terrain_.CellCountX()) + 1, vertsZ = static_cast<int>(terrain_.CellCountZ()) + 1;
        if (terrain_.Vertices().size() != static_cast<std::size_t>(vertsX) * static_cast<std::size_t>(vertsZ)) {   // shut down
            return Outdated();
        }
        bool everything = !begun_ || vertsX != vertsX_ || vertsZ != vertsZ_;
        for (const Layer& layer : layers_) everything |= layer.changes.all;
        everything |= drawing.link.Lost();
        if (everything && !drawing.link.MayResend()) return Publish();   // empty, but it lets the drawing read on
        if (everything) Begin(vertsX, vertsZ);
        SendHeights(everything);
        SendTerrain(terrain, everything);
        if (lighting) SendLighting(*lighting, everything);
        if (everything || terrain_.SplitRevision() != splitsAt_) {   // the cells' diagonals
            const std::vector<cSTETerrain::Vertex>& vertices = terrain_.Vertices();
            SendTiles(splits_, scene::GroundResource::Kind::Splits, 0, vertsZ - 1,
                      [&](int x, int z) { return (vertices[Index(x, z)].flags & (kVertexFlipInternal | kVertexFlipExternal)) != 0 ? 1.0f : 0.0f; });
            splitsAt_ = terrain_.SplitRevision();
        }
        for (int index = 0; index < scene::kGroundLayers; ++index) {
            Layer& layer = layers_[index];
            if (!layer.manager) continue;
            if (everything) {
                SendOverlays(index, layer.manager->Overlays().size(), [](std::size_t n) { return static_cast<std::uint32_t>(n); });
            } else {
                SendOverlays(index, layer.changes.slots.size(), [&](std::size_t n) { return layer.changes.slots[n]; });
                // A label's texture is made when it is asked for, and kept while it is asked for in every picture.
                // (The slots that stopped being labels are among the changed ones, so the set stays as it is here.)
                // Every other texture has its number for good (app/NativeModelMaker.cpp and NativeDecalOverlay.cpp make it before they
                // hand the texture out), so the overlays that did not change are not looked at.
                for (std::uint32_t slot : layer.labels) TakeOverlay(index, Look(index, slot, true));
            }
            layer.changes.Clear();
        }
        cellsAt_ = terrain_.CellRevision();   // SendTerrain sent them. Not in CatchUp: what was prepared before is then not used
        if (everything) drawing.link.EndBaseline();
        scene::GroundPicture& picture = drawing.link.PacketBody();
        picture.vertsX = vertsX;
        picture.vertsZ = vertsZ;
        picture.light = lighting ? lighting->ModelLightRevision() : 0;
        picture.lowest = terrain_.MinHeight();
        picture.highest = terrain_.MaxHeight();
        picture.hill = lighting ? lighting->HillShade() : scene::HillShade{};
        picture.shadows.Set(shadowView);
        picture.decals.Set(decalView);
        Publish();
    }

    // The prepared arrays, when the city still is as they were built from it and the picture is drawn with the same view; null: build
    // them from the live city.
    const scene::ShadowArrays* Shadows(const scene::ShadowView& now, const cSC4LightingManager* lighting) {
        const char* cause = nullptr;
        if (!drawing.Ready(serial_)) cause = "unready";
        else if (!scene::SameView(now, Current().shadows.view)) cause = "view";
        else if (lighting ? lighting->ShadowRevision() != crestsAt_ || !(lighting->HillShade() == Current().hill) : Current().hill.known) cause = "light";
        else cause = Moved(scene::kShadow, drawing.shadowsUsed);
        return Counted(shadowCount, cause) ? &drawing.shadows : nullptr;
    }
    const scene::DecalArrays* Decals(const scene::DecalView& now) {
        const char* cause = nullptr;
        if (!drawing.Ready(serial_)) cause = "unready";
        else if (!scene::SameView(now, Current().decals.view)) cause = "view";
        else cause = Moved(scene::kDecal, drawing.decalsUsed);
        return Counted(decalCount, cause) ? &drawing.decals : nullptr;
    }

    // Before the terrain is drawn with the city lock held: the drawing's copy is brought to this moment. False: there is no whole copy,
    // the terrain view draws the live terrain. What was prepared from the heights before is not used when they moved.
    bool CatchUp(const scene::TerrainState& state) {
        platform::AssertCityOwner("cGroundScene::CatchUp");
        const bool whole = begun_ && drawing.HasTerrain() && !drawing.link.Lost() &&
                           terrain_.Vertices().size() == static_cast<std::size_t>(vertsX_) * static_cast<std::size_t>(vertsZ_);
        if (!whole) return Counted(terrainCount, "no copy");
        const bool heights = terrain_.AltitudeRevision() != heightsAt_;
        if (!heights && !feed.any && feed.levelChanged.empty() && state == state_) return Counted(terrainCount, nullptr);
        if (heights) ++serial_;
        SendHeights(false);
        SendTerrain(state, false);
        Counted(terrainCount, "late");
        drawing.ReadOn();
        return !drawing.link.Lost();
    }

    // The same for the light, after CatchUp: one light and the hills' tiles that differ, however many things it shines on.
    void CatchUpLight(const cSC4LightingManager& lighting) {
        platform::AssertCityOwner("cGroundScene::CatchUpLight");
        const std::uint64_t revision = lighting.ModelLightRevision();
        if (!begun_ || drawing.link.Lost() || revision == drawing.LightRevision()) return;
        if (lighting.ShadowRevision() != crestsAt_) ++serial_;   // the shadows were prepared under the hills' shade before
        SendLighting(lighting, false);
        drawing.ReadOn();
        if (drawing.link.Lost()) return;
        drawing.TakeLight(revision);
        drawing.sentLight = revision;
    }

    const cSTETerrain& Terrain() const { return terrain_; }
    std::size_t TableBytes() const {   // the city's side's, by overlay
        std::size_t bytes = seen_.capacity() * sizeof(Seen);
        for (const Layer& layer : layers_) bytes += layer.sent.capacity() * sizeof(Sent);
        return bytes;
    }
    void Outdated() {   // what is prepared is not used: the city goes
        ++serial_;
        drawing.sentLight = 0;
        if (platform::OnMainThread()) least_ = serial_;
    }
    // Main thread: the drawing has a whole ground. With the city it has to be that of the last turn's packet or a newer one; without, that
    // of the picture that is kept.
    bool HasSurface() { return drawing.HasSurface(platform::OwnsCityLock() ? least_ : 0); }

    struct Count {
        unsigned prepared = 0, live = 0;   // pictures drawn from the prepared arrays / from the live city after all
        unsigned differences = 0;          // SC4_SCENECHECK: batches that differ from fresh ones
        const char* cause = "";            // of the last live one
    };
    Count shadowCount, decalCount, pickCount;   // pickCount: picks, not pictures (app/NativeGroundScene.h)
    Count terrainCount;   // draws of the terrain; live: "late", after CatchUp had something to send, or "no copy"
    scene::GroundDrawing drawing;
    TerrainFeed feed;     // the terrain's and its view's notes

private:
    // Of changes that nobody has read; the first copy of a city is not counted. One picture's always fit, also when a rotation lights
    // the whole surface and a zoom textures it anew.
    static std::size_t ByteLimit(const cSTETerrain& terrain) { return (16u << 20) + terrain.VertexCount() * std::size_t{32}; }
    struct Sent {
        scene::Handle handle;
        const scene::OverlayResource* copy = nullptr;   // what the drawing has or will read; alive until it is replaced or removed
    };
    template <class Value>
    struct SentOf {
        scene::Handle handle;
        const scene::TileOf<Value>* copy = nullptr;
    };
    using SentTile = SentOf<float>;
    struct Layer {
        cSTEOverlayManager* manager = nullptr;
        OverlayChanges changes;
        std::vector<Sent> sent;            // by slot
        std::set<std::uint32_t> labels;    // the slots with a text, in the order they are drawn
    };

    const scene::GroundPicture& Current() { return drawing.link.Current().body; }
    void Publish() {
        drawing.link.PacketBody().serial = ++serial_;
        drawing.sentLight = drawing.link.Lost() ? 0 : drawing.link.PacketBody().light;
        if (!drawing.link.Lost()) drawing.sent = serial_;
        if (platform::OnMainThread()) least_ = serial_;
        drawing.link.Publish();
    }
    // Everything is sent anew, in an epoch of its own: every handle given out before is dead.
    void Begin(int vertsX, int vertsZ) {
        static std::uint32_t epochs = 0;   // over all cities
        drawing.link.BeginEpoch(++epochs);
        drawing.link.BeginBaseline();
        begun_ = true;
        vertsX_ = vertsX;
        vertsZ_ = vertsZ;
        tilesX_ = (vertsX + scene::kTileSide - 1) >> scene::kTileShift;
        tilesZ_ = (vertsZ + scene::kTileSide - 1) >> scene::kTileShift;
        heights_.assign(static_cast<std::size_t>(tilesX_) * static_cast<std::size_t>(tilesZ_), {});
        crests_ = splits_ = crestLevels_ = normals_[0] = normals_[1] = normals_[2] = water_ = heights_;
        flags_.assign(heights_.size(), {});
        surfaceLayers_.assign(heights_.size(), {});
        colours_.assign(heights_.size(), {});
        pipes_.assign(heights_.size(), {});
        stateHandle_ = {};
        levels_.clear();
        feed.Resize(vertsX, vertsZ);
        light_ = {};
        for (Layer& layer : layers_) {
            layer.sent.clear();
            layer.labels.clear();
        }
    }
    template <class Value>
    void SendTiles(std::vector<SentTile>& sent, scene::GroundResource::Kind kind, int firstRow, int lastRow, Value&& value) {
        for (int tileZ = firstRow >> scene::kTileShift; firstRow <= lastRow && tileZ <= lastRow >> scene::kTileShift; ++tileZ)
            for (int tileX = 0; tileX < tilesX_; ++tileX) SendTile(sent, kind, tileZ * tilesX_ + tileX, value);
    }
    template <class Value, class Fn>
    void SendTile(std::vector<SentOf<Value>>& sent, scene::GroundResource::Kind kind, int tile, Fn&& value) {
        Value values[scene::kTileSide * scene::kTileSide] = {};
        const int left = tile % tilesX_ << scene::kTileShift, top = tile / tilesX_ << scene::kTileShift;
        for (int z = top; z < std::min(top + scene::kTileSide, vertsZ_); ++z)
            for (int x = left; x < std::min(left + scene::kTileSide, vertsX_); ++x) values[(z - top) * scene::kTileSide + x - left] = value(x, z);
        SentOf<Value>& last = sent[static_cast<std::size_t>(tile)];
        if (last.copy && std::memcmp(last.copy->values, values, sizeof values) == 0) return;
        auto* copy = new scene::TileOf<Value>(kind);
        copy->tilesX = tilesX_;
        copy->tilesZ = tilesZ_;
        copy->tile = tile;
        std::memcpy(copy->values, values, sizeof values);
        Send(last, copy, sizeof *copy);
    }
    std::size_t Index(int x, int z) const { return static_cast<std::size_t>(z) * static_cast<std::size_t>(vertsX_) + static_cast<std::size_t>(x); }
    void SendHeights(bool everything) {
        if (!everything && terrain_.AltitudeRevision() == heightsAt_) return;
        const cSTETerrain::AltitudeRange range = terrain_.TakeChangedAltitudes();
        const std::uint32_t last = everything ? 0xffffffffu : range.last, first = everything ? 0u : range.first;
        const auto row = static_cast<std::uint32_t>(vertsX_);
        const int firstRow = static_cast<int>(first / row), lastRow = static_cast<int>(std::min<std::uint32_t>(last / row, static_cast<std::uint32_t>(vertsZ_ - 1)));
        const std::vector<cSTETerrain::Vertex>& vertices = terrain_.Vertices();
        SendTiles(heights_, scene::GroundResource::Kind::Heights, firstRow, lastRow, [&](int x, int z) { return vertices[Index(x, z)].altitude; });
        if (firstRow <= lastRow) feed.Note(scene::kPartWater, 0, firstRow, vertsX_ - 1, lastRow);   // whoever writes an altitude writes its water
        heightsAt_ = terrain_.AltitudeRevision();
    }
    // The terrain view's part: the noted tiles that differ, the state, the levelled cells.
    void SendTerrain(const scene::TerrainState& state, bool everything) {
        using Kind = scene::GroundResource::Kind;
        everything |= !stateHandle_;   // the first the drawing hears of it is whole
        if (everything) {
            feed.Note(scene::kPartAll, 0, 0, vertsX_ - 1, vertsZ_ - 1);
            feed.levelChanged.clear();
            for (const auto& [at, cell] : feed.levelled) feed.levelChanged.insert(at);
        }
        if (everything || !(state == state_)) {
            auto* copy = new scene::TerrainResource;
            copy->state = state_ = state;
            SendTo(stateHandle_, copy, sizeof *copy);
        }
        const std::vector<cSTETerrain::Vertex>& vertices = terrain_.Vertices();
        const std::vector<float>& depths = terrain_.WaterDepth();
        for (std::size_t n = 0; feed.any && n < feed.tiles.size(); ++n) {
            const std::uint8_t parts = std::exchange(feed.tiles[n], std::uint8_t{0});
            const int tile = static_cast<int>(n);
            if (parts & scene::kPartWater) SendTile(water_, Kind::Water, tile, [&](int x, int z) { return depths[Index(x, z)]; });
            if (parts & scene::kPartFlags)
                SendTile(flags_, Kind::Flags, tile, [&](int x, int z) { return static_cast<std::uint16_t>(vertices[Index(x, z)].flags & scene::kDrawnFlags); });
            if (parts & scene::kPartLayers) SendTile(surfaceLayers_, Kind::Layers, tile, [&](int x, int z) { return Bytes<scene::SurfaceLayers>(vertices[Index(x, z)].surface + 6); });
            if ((parts & scene::kPartPipes) && feed.pipes.size() == vertices.size()) SendTile(pipes_, Kind::Pipes, tile, [&](int x, int z) { return feed.pipes[Index(x, z)]; });
            if (parts & scene::kPartColours) SendTile(colours_, Kind::Colours, tile, [&](int x, int z) { return Bytes<scene::SurfaceColours>(vertices[Index(x, z)].surface); });
        }
        feed.any = false;
        for (const auto& at : std::exchange(feed.levelChanged, {})) {
            const auto found = feed.levelled.find(at);
            scene::Handle& handle = levels_[at];
            if (found == feed.levelled.end()) {
                if (handle) drawing.link.Remove(handle);
                levels_.erase(at);
                continue;
            }
            auto* copy = new scene::LevelResource;
            copy->cell = found->second;
            SendTo(handle, copy, sizeof *copy);
        }
    }
    template <class Array>
    static Array Bytes(const std::uint8_t* from) {
        Array bytes;
        std::memcpy(bytes.data(), from, bytes.size());
        return bytes;
    }
    void SendLighting(const cSC4LightingManager& lighting, bool everything) {
        if (everything || lighting.ShadowRevision() != crestsAt_) {
            SendTiles(crests_, scene::GroundResource::Kind::Crests, 0, vertsZ_ - 1, [&](int x, int z) { return lighting.CrestAbove(x, z); });
            if (lighting.HillShadowsEnabled())
                SendTiles(crestLevels_, scene::GroundResource::Kind::CrestLevels, 0, vertsZ_ - 1, [&](int x, int z) { return lighting.Crest(x, z); });
            crestsAt_ = lighting.ShadowRevision();
        }
        if (everything || lighting.LightRevision() != lightAt_) {
            SendLight(lighting);
            lightAt_ = lighting.LightRevision();
        }
        // Only the light without hill shadows (shadow quality off or low) reads the normals.
        if (!lighting.HillShadowsEnabled() && (everything || terrain_.NormalRevision() != normalsAt_)) {
            const std::vector<cSTETerrain::Vertex>& vertices = terrain_.Vertices();
            for (int axis = 0; axis < 3; ++axis)
                SendTiles(normals_[axis], static_cast<scene::GroundResource::Kind>(static_cast<int>(scene::GroundResource::Kind::NormalsX) + axis), 0, vertsZ_ - 1,
                          [&](int x, int z) { return vertices[Index(x, z)].normal[axis]; });
            normalsAt_ = terrain_.NormalRevision();
        }
    }
    void SendLight(const cSC4LightingManager& lighting) {
        auto* copy = new scene::LightResource;
        copy->light = lighting.SceneLight();
        copy->tuning = LightingManagerTunables();
        copy->day = {copy->light.global, lighting.FloorLight(), lighting.ScatterColour(), 0.0f};
        if (lighting.HillShadowsEnabled()) copy->scatterFrom = lighting.HillCentre(), copy->scatterAlong = lighting.HillAxis();
        const auto same = [&](int i) {
            const scene::LightMap& live = copy->light.maps[i];
            const std::vector<std::uint32_t>& kept = pixels_->of[i];
            return kept.size() == live.count && std::equal(kept.begin(), kept.end(), live.pixels);
        };
        std::size_t bytes = sizeof *copy;
        if (!pixels_ || !same(0) || !same(1)) {
            auto pixels = std::make_shared<scene::LightResource::Pixels>();
            for (int i = 0; i < 2; ++i) {
                const scene::LightMap& live = copy->light.maps[i];
                pixels->of[i].assign(live.pixels, live.pixels + live.count);
                bytes += live.count * sizeof(std::uint32_t);
            }
            pixels_ = std::move(pixels);
        }
        copy->pixels = pixels_;
        for (int i = 0; i < 2; ++i) copy->light.maps[i].pixels = pixels_->of[i].data();
        SendTo(light_, copy, bytes);
    }
    void SendTo(scene::Handle& handle, scene::GroundResource* copy, std::size_t bytes) {
        if (handle) drawing.link.Change(handle, copy, bytes);
        else handle = drawing.link.Insert(copy, bytes);
    }
    template <class Last, class Copy>
    void Send(Last& last, Copy* copy, std::size_t bytes) {
        SendTo(last.handle, copy, bytes);
        if (!drawing.link.Lost()) last.copy = copy;   // else it came straight back, and everything will be sent again
    }

    const cOverlay* Live(const Layer& layer, std::uint32_t slot) const {
        auto& overlays = layer.manager->Overlays();
        return slot < overlays.size() && overlays[slot].freeLink == -1 ? &overlays[slot] : nullptr;
    }
    // As the passes ask for it: a label's only while it is shown, since asking makes the texture.
    static int TextureId(const cOverlay& overlay) {
        if (overlay.texture) return overlay.texture->GlTextureId();
        constexpr std::uint64_t shown = scene::kEnabled | scene::kDecal;
        return overlay.stringTexture && (overlay.flags & shown) == shown ? overlay.stringTexture->GlTextureId() : 0;
    }
    static bool Same(const cOverlay& live, const scene::OverlayResource& copy) {
        return live.added == copy.added && live.flags == copy.flags && live.drawMode == copy.drawMode && std::memcmp(&live.rect, &copy.rect, sizeof live.rect) == 0 &&
               std::memcmp(&live.texMatrix, &copy.texMatrix, sizeof live.texMatrix) == 0 &&
               std::memcmp(&live.shadowMatrix, &copy.shadowMatrix, sizeof live.shadowMatrix) == 0 && std::memcmp(&live.alpha, &copy.alpha, sizeof live.alpha) == 0 &&
               std::memcmp(live.color, copy.color, sizeof live.color) == 0 && live.texture == copy.texture && live.stringTexture == copy.text &&
               TextureId(live) == copy.textureId;
    }
    struct Seen {
        std::uint32_t slot = 0;
        bool live = false, label = false;
        scene::OverlayResource* copy = nullptr;   // null: as it was sent, or a label that is still to be looked at
    };
    // What there is to send of a slot. Reads only: any thread, except of a label, whose texture is made when it is asked for (`labels`).
    Seen Look(int index, std::uint32_t slot, bool labels) const {
        const Layer& layer = layers_[index];
        const cOverlay* live = Live(layer, slot);
        Seen seen{slot, live != nullptr, live && !live->texture && live->stringTexture};
        const scene::OverlayResource* last = slot < layer.sent.size() ? layer.sent[slot].copy : nullptr;
        if (!live || (seen.label && !labels) || (last && Same(*live, *last))) return seen;
        auto* copy = seen.copy = new scene::OverlayResource;
        copy->layer = static_cast<std::uint8_t>(index);
        copy->slot = slot;
        copy->added = live->added;
        copy->flags = live->flags;
        copy->drawMode = live->drawMode;
        copy->rect = live->rect;
        copy->texMatrix = live->texMatrix;
        copy->shadowMatrix = live->shadowMatrix;
        copy->alpha = live->alpha;
        std::memcpy(copy->color, live->color, sizeof copy->color);
        copy->textureId = TextureId(*live);
        copy->resourceId = live->texture ? live->texture->ResourceId() : 0;
        copy->texture = live->texture;
        copy->text = live->stringTexture;
        return seen;
    }
    void TakeOverlay(int index, const Seen& seen) {
        Layer& layer = layers_[index];
        if (seen.slot >= layer.sent.size()) layer.sent.resize(seen.slot + 1);
        Sent& last = layer.sent[seen.slot];
        if (!seen.live) {
            if (last.handle) drawing.link.Remove(last.handle);
            last = {};
            layer.labels.erase(seen.slot);
            return;
        }
        if (!seen.copy) return;
        if (seen.copy->texture) static_cast<IOverlayTexture*>(seen.copy->texture)->AddRef();
        if (seen.copy->text) static_cast<IOverlayStringTexture*>(seen.copy->text)->AddRef();
        Send(last, seen.copy, sizeof *seen.copy);
        if (seen.label) layer.labels.insert(seen.slot);
        else if (!layer.labels.empty()) layer.labels.erase(seen.slot);
    }
    // Looked at on several threads (sc4/StepCopy.h), sent in the slots' order. No slot comes twice.
    template <class SlotAt>
    void SendOverlays(int index, std::size_t count, SlotAt&& slotAt) {
        seen_.resize(count);
        CopyInParts(count, [&](std::size_t begin, std::size_t end) {
            for (std::size_t n = begin; n < end; ++n) seen_[n] = Look(index, slotAt(n), false);
        });
        for (const Seen& seen : seen_) TakeOverlay(index, seen.label ? Look(index, seen.slot, true) : seen);
    }
    void FreeReturned() {
        drawing.link.FreeReturned([](scene::GroundResource* resource) {
            using Kind = scene::GroundResource::Kind;
            switch (resource->kind) {
            case Kind::Overlay: break;
            case Kind::Light: delete static_cast<scene::LightResource*>(resource); return;
            case Kind::Terrain: delete static_cast<scene::TerrainResource*>(resource); return;
            case Kind::Level: delete static_cast<scene::LevelResource*>(resource); return;
            case Kind::Flags: delete static_cast<scene::FlagTile*>(resource); return;
            case Kind::Layers: delete static_cast<scene::LayerTile*>(resource); return;
            case Kind::Colours: delete static_cast<scene::ColourTile*>(resource); return;
            case Kind::Pipes: delete static_cast<scene::PipeTile*>(resource); return;
            default: delete static_cast<scene::TileResource*>(resource); return;
            }
            auto* overlay = static_cast<scene::OverlayResource*>(resource);
            if (overlay->texture) static_cast<IOverlayTexture*>(overlay->texture)->Release();
            if (overlay->text) static_cast<IOverlayStringTexture*>(overlay->text)->Release();
            delete overlay;
        });
    }

    // Why arrays of overlays with this flag no longer show the city, or null.
    const char* Moved(std::uint64_t flag, const std::vector<const scene::OverlayResource*>& used) {
        if (terrain_.AltitudeRevision() != heightsAt_ || terrain_.SplitRevision() != splitsAt_ || terrain_.CellRevision() != cellsAt_) return "terrain";
        for (int index = 0; index < scene::kGroundLayers; ++index) {
            const Layer& layer = layers_[index];
            if (layer.changes.all) return "overlays";
            for (std::uint32_t slot : layer.changes.slots) {
                const cOverlay* live = Live(layer, slot);
                const scene::OverlayResource* copy = slot < layer.sent.size() ? layer.sent[slot].copy : nullptr;
                if ((((live ? live->flags : 0) | (copy ? copy->flags : 0)) & flag) == 0) continue;
                if (!live || !copy || !Same(*live, *copy)) return "overlays";
            }
        }
        const char* cause = nullptr;
        for (const scene::OverlayResource* overlay : used) {   // a texture's number can change without its overlay
            const int id = overlay->texture ? static_cast<const IOverlayTexture*>(overlay->texture)->GlTextureId()
                           : overlay->text  ? static_cast<const IOverlayStringTexture*>(overlay->text)->GlTextureId() : 0;
            if (id == overlay->textureId) continue;
            layers_[overlay->layer].changes.Add(overlay->slot);
            cause = "texture";
        }
        return cause;
    }
    static bool Counted(Count& count, const char* cause) {
        ++(cause ? count.live : count.prepared);
        if (cause) count.cause = cause;
        return !cause;
    }

    cSTETerrain& terrain_;
    const cRZAutoRefCount<cSTETerrain> kept_{&terrain_};
    Layer layers_[scene::kGroundLayers];
    std::vector<Seen> seen_;
    std::vector<SentTile> heights_, crests_, crestLevels_, normals_[3], splits_, water_;
    std::vector<SentOf<std::uint16_t>> flags_;
    std::vector<SentOf<scene::SurfaceLayers>> surfaceLayers_;
    std::vector<SentOf<scene::SurfaceColours>> colours_;
    std::vector<SentOf<std::uint8_t>> pipes_;
    scene::TerrainState state_;   // sent last
    scene::Handle stateHandle_;
    std::map<std::pair<int, int>, scene::Handle> levels_;
    scene::Handle light_;
    std::shared_ptr<const scene::LightResource::Pixels> pixels_;   // of the light sent last
    std::uint64_t heightsAt_ = 0, crestsAt_ = 0, lightAt_ = 0, normalsAt_ = 0, splitsAt_ = 0, cellsAt_ = 0, serial_ = 0;
    std::uint64_t least_ = 0;   // the main thread's: the last turn's packet
    int vertsX_ = 0, vertsZ_ = 0, tilesX_ = 0, tilesZ_ = 0;
    bool begun_ = false;
};

}  // namespace sc4
