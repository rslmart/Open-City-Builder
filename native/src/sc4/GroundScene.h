// The city's side of the ground's scene (built-in mod "simthread", port; the drawing's side is render/scene/GroundDrawing.h): the
// overlays of the five managers, the terrain's heights, the hills' shade and the light, sent when they change. Made with the city view while
// the mod is on (app/NativeModelMaker.cpp); every call is made with the city lock held.
//
// What changed: the overlay managers name the slots (OverlayChanges), the terrain the range of altitudes written, the lighting
// manager has a revision. Only what differs from the copy sent last is sent, so the whole-map redisplay at a light change costs
// nothing unless the hills' shade moved with it.
#pragma once

#include <cstdint>
#include <cstring>
#include <set>
#include <vector>

#include "platform/CityLock.h"
#include "render/scene/GroundDrawing.h"
#include "sc4/LightingManager.h"
#include "sc4/OverlayManager.h"
#include "sc4/cSTETerrain.h"

namespace sc4 {

static_assert(scene::kEnabled == kOverlayFlagEnabled && scene::kTransformed == kOverlayFlagTransformed && scene::kShadow == kOverlayFlagShadow &&
              scene::kDecal == kOverlayFlagDecal && scene::kHeightMap == kOverlayFlagHeightMap && scene::kSmoothDecal == kOverlayFlagSmoothDecal);

class cGroundScene {
public:
    // managers: by scene::GroundLayer; any may be null. They and the terrain outlive the scene.
    cGroundScene(cSTETerrain& terrain, cSTEOverlayManager* const (&managers)[scene::kGroundLayers]) : drawing(kByteLimit), terrain_(terrain) {
        for (int layer = 0; layer < scene::kGroundLayers; ++layer) {
            layers_[layer].manager = managers[layer];
            if (managers[layer]) managers[layer]->SetChanges(&layers_[layer].changes);
        }
    }
    ~cGroundScene() {
        platform::AssertCityOwner("cGroundScene");
        for (Layer& layer : layers_)
            if (layer.manager) layer.manager->SetChanges(nullptr);
        drawing.Drop();
        FreeReturned();
    }
    cGroundScene(const cGroundScene&) = delete;
    cGroundScene& operator=(const cGroundScene&) = delete;

    // The next picture's packet, with the changes that belong before it. The views' row tables are copied.
    void Extract(const scene::ShadowView& shadowView, const scene::DecalView& decalView, const cSC4LightingManager* lighting) {
        platform::AssertCityOwner("cGroundScene::Extract");
        FreeReturned();
        const int vertsX = static_cast<int>(terrain_.CellCountX()) + 1, vertsZ = static_cast<int>(terrain_.CellCountZ()) + 1;
        if (terrain_.Vertices().size() != static_cast<std::size_t>(vertsX) * static_cast<std::size_t>(vertsZ)) {   // shut down
            ++serial_;   // what is prepared is not used
            return;
        }
        bool everything = !begun_ || vertsX != vertsX_ || vertsZ != vertsZ_;
        for (const Layer& layer : layers_) everything |= layer.changes.all;
        if (drawing.link.Lost()) {
            if (!drawing.link.WantsBaseline()) return Publish();   // empty, but it lets the drawing read on
            everything = true;
        }
        if (everything) Begin(vertsX, vertsZ);
        if (everything || terrain_.AltitudeRevision() != heightsAt_) {
            const cSTETerrain::AltitudeRange range = terrain_.TakeChangedAltitudes();
            const std::uint32_t last = everything ? 0xffffffffu : range.last, first = everything ? 0u : range.first;
            const std::vector<cSTETerrain::Vertex>& vertices = terrain_.Vertices();
            SendTiles(heights_, scene::GroundResource::Kind::Heights, static_cast<int>(first / static_cast<std::uint32_t>(vertsX)),
                      static_cast<int>(std::min<std::uint32_t>(last / static_cast<std::uint32_t>(vertsX), static_cast<std::uint32_t>(vertsZ - 1))),
                      [&](int x, int z) { return vertices[static_cast<std::size_t>(z) * static_cast<std::size_t>(vertsX) + static_cast<std::size_t>(x)].altitude; });
            heightsAt_ = terrain_.AltitudeRevision();
        }
        if (lighting && (everything || lighting->ShadowRevision() != crestsAt_)) {
            SendTiles(crests_, scene::GroundResource::Kind::Crests, 0, vertsZ - 1, [&](int x, int z) { return lighting->CrestAbove(x, z); });
            if (lighting->HillShadowsEnabled())
                SendTiles(crestLevels_, scene::GroundResource::Kind::CrestLevels, 0, vertsZ - 1, [&](int x, int z) { return lighting->Crest(x, z); });
            crestsAt_ = lighting->ShadowRevision();
        }
        if (lighting && (everything || lighting->LightRevision() != lightAt_)) {
            SendLight(*lighting);
            lightAt_ = lighting->LightRevision();
        }
        // Only the light without hill shadows (shadow quality off or low) reads the normals.
        if (lighting && !lighting->HillShadowsEnabled() && (everything || terrain_.NormalRevision() != normalsAt_)) {
            const std::vector<cSTETerrain::Vertex>& vertices = terrain_.Vertices();
            for (int axis = 0; axis < 3; ++axis)
                SendTiles(normals_[axis], static_cast<scene::GroundResource::Kind>(static_cast<int>(scene::GroundResource::Kind::NormalsX) + axis), 0, vertsZ - 1,
                          [&](int x, int z) { return vertices[static_cast<std::size_t>(z) * static_cast<std::size_t>(vertsX) + static_cast<std::size_t>(x)].normal[axis]; });
            normalsAt_ = terrain_.NormalRevision();
        }
        for (int index = 0; index < scene::kGroundLayers; ++index) {
            Layer& layer = layers_[index];
            if (!layer.manager) continue;
            if (everything) {
                const auto slots = static_cast<std::uint32_t>(layer.manager->Overlays().size());
                for (std::uint32_t slot = 0; slot < slots; ++slot) SendOverlay(index, slot);
            } else {
                for (std::uint32_t slot : layer.changes.slots) SendOverlay(index, slot);
                // A label's texture is made when it is asked for, and kept while it is asked for in every picture.
                // (The slots that stopped being labels are among the changed ones, so the set stays as it is here.)
                for (std::uint32_t slot : layer.labels) SendOverlay(index, slot);
            }
            layer.changes.Clear();
        }
        if (everything) drawing.link.EndBaseline();
        scene::GroundPicture& picture = drawing.link.PacketBody();
        picture.vertsX = vertsX;
        picture.vertsZ = vertsZ;
        picture.light = lighting ? lighting->ModelLightRevision() : 0;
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

    const cSTETerrain& Terrain() const { return terrain_; }

    struct Count {
        unsigned prepared = 0, live = 0;   // pictures drawn from the prepared arrays / from the live city after all
        unsigned differences = 0;          // SC4_SCENECHECK: batches that differ from fresh ones
        const char* cause = "";            // of the last live one
    };
    Count shadowCount, decalCount;
    scene::GroundDrawing drawing;

private:
    static constexpr std::size_t kByteLimit = 16u << 20;   // of changes that nobody has read; the first copy of a city is not counted
    struct Sent {
        scene::Handle handle;
        const scene::OverlayResource* copy = nullptr;   // what the drawing has or will read; alive until it is replaced or removed
    };
    struct SentTile {
        scene::Handle handle;
        const scene::TileResource* copy = nullptr;
    };
    struct SentLight {
        scene::Handle handle;
        const scene::LightResource* copy = nullptr;
    };
    struct Layer {
        cSTEOverlayManager* manager = nullptr;
        OverlayChanges changes;
        std::vector<Sent> sent;            // by slot
        std::set<std::uint32_t> labels;    // the slots with a text, in the order they are drawn
    };

    const scene::GroundPicture& Current() { return drawing.link.Current().body; }
    void Publish() {
        drawing.link.PacketBody().serial = ++serial_;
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
        crests_ = crestLevels_ = normals_[0] = normals_[1] = normals_[2] = heights_;
        light_ = {};
        for (Layer& layer : layers_) {
            layer.sent.clear();
            layer.labels.clear();
        }
    }
    template <class Value>
    void SendTiles(std::vector<SentTile>& sent, scene::GroundResource::Kind kind, int firstRow, int lastRow, Value&& value) {
        for (int tileZ = firstRow >> scene::kTileShift; firstRow <= lastRow && tileZ <= lastRow >> scene::kTileShift; ++tileZ)
            for (int tileX = 0; tileX < tilesX_; ++tileX) {
                float values[scene::kTileSide * scene::kTileSide] = {};
                const int left = tileX << scene::kTileShift, top = tileZ << scene::kTileShift;
                for (int z = top; z < std::min(top + scene::kTileSide, vertsZ_); ++z)
                    for (int x = left; x < std::min(left + scene::kTileSide, vertsX_); ++x) values[(z - top) * scene::kTileSide + x - left] = value(x, z);
                const int tile = tileZ * tilesX_ + tileX;
                SentTile& last = sent[static_cast<std::size_t>(tile)];
                if (last.copy && std::memcmp(last.copy->values, values, sizeof values) == 0) continue;
                auto* copy = new scene::TileResource(kind);
                copy->tilesX = tilesX_;
                copy->tilesZ = tilesZ_;
                copy->tile = tile;
                std::memcpy(copy->values, values, sizeof values);
                Send(last, copy, sizeof *copy);
            }
    }
    void SendLight(const cSC4LightingManager& lighting) {
        auto* copy = new scene::LightResource;
        copy->light = lighting.SceneLight();
        copy->tuning = LightingManagerTunables();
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
        Send(light_, copy, bytes);
    }
    template <class Last, class Copy>
    void Send(Last& last, Copy* copy, std::size_t bytes) {
        if (last.handle) drawing.link.Change(last.handle, copy, bytes);
        else last.handle = drawing.link.Insert(copy, bytes);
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
        return live.flags == copy.flags && live.drawMode == copy.drawMode && std::memcmp(&live.rect, &copy.rect, sizeof live.rect) == 0 &&
               std::memcmp(&live.texMatrix, &copy.texMatrix, sizeof live.texMatrix) == 0 &&
               std::memcmp(&live.shadowMatrix, &copy.shadowMatrix, sizeof live.shadowMatrix) == 0 && std::memcmp(&live.alpha, &copy.alpha, sizeof live.alpha) == 0 &&
               std::memcmp(live.color, copy.color, sizeof live.color) == 0 && live.texture == copy.texture && live.stringTexture == copy.text &&
               TextureId(live) == copy.textureId;
    }
    void SendOverlay(int index, std::uint32_t slot) {
        Layer& layer = layers_[index];
        if (slot >= layer.sent.size()) layer.sent.resize(slot + 1);
        Sent& last = layer.sent[slot];
        const cOverlay* live = Live(layer, slot);
        if (!live) {
            if (last.handle) drawing.link.Remove(last.handle);
            last = {};
            layer.labels.erase(slot);
            return;
        }
        if (last.copy && Same(*live, *last.copy)) return;
        const bool label = !live->texture && live->stringTexture;
        auto* copy = new scene::OverlayResource;
        copy->layer = static_cast<std::uint8_t>(index);
        copy->slot = slot;
        copy->flags = live->flags;
        copy->drawMode = live->drawMode;
        copy->rect = live->rect;
        copy->texMatrix = live->texMatrix;
        copy->shadowMatrix = live->shadowMatrix;
        copy->alpha = live->alpha;
        std::memcpy(copy->color, live->color, sizeof copy->color);
        copy->textureId = TextureId(*live);
        if ((copy->texture = live->texture)) live->texture->AddRef();
        if ((copy->text = live->stringTexture)) live->stringTexture->AddRef();
        Send(last, copy, sizeof *copy);
        if (label) layer.labels.insert(slot);
        else layer.labels.erase(slot);
    }
    void FreeReturned() {
        drawing.link.FreeReturned([](scene::GroundResource* resource) {
            if (resource->kind == scene::GroundResource::Kind::Light) {
                delete static_cast<scene::LightResource*>(resource);
                return;
            }
            if (resource->kind != scene::GroundResource::Kind::Overlay) {
                delete static_cast<scene::TileResource*>(resource);
                return;
            }
            auto* overlay = static_cast<scene::OverlayResource*>(resource);
            if (overlay->texture) static_cast<IOverlayTexture*>(overlay->texture)->Release();
            if (overlay->text) static_cast<IOverlayStringTexture*>(overlay->text)->Release();
            delete overlay;
        });
    }

    // Why arrays of overlays with this flag no longer show the city, or null.
    const char* Moved(std::uint64_t flag, const std::vector<const scene::OverlayResource*>& used) {
        if (terrain_.AltitudeRevision() != heightsAt_) return "terrain";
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
    Layer layers_[scene::kGroundLayers];
    std::vector<SentTile> heights_, crests_, crestLevels_, normals_[3];
    SentLight light_;
    std::shared_ptr<const scene::LightResource::Pixels> pixels_;   // of the light sent last
    std::uint64_t heightsAt_ = 0, crestsAt_ = 0, lightAt_ = 0, normalsAt_ = 0, serial_ = 0;
    int vertsX_ = 0, vertsZ_ = 0, tilesX_ = 0, tilesZ_ = 0;
    bool begun_ = false;
};

}  // namespace sc4
