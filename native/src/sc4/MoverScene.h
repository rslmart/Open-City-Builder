// The city's side of the dynamic view's scene (built-in mod "simthread", port; the drawing's side is render/scene/MoverDrawing.h).
// cSC43DRender owns one while the mod is on and calls it from its entry points and its extraction (ExtractMovingView); every call
// here is made with the city lock held, by the main thread or the simulation thread.
//
// A model joins when an extraction meets it in the dynamic view for the first time, and leaves when it leaves the grid or an
// extraction does not meet it any more (it went into the static view). SC43DGridElement::mover is its place in the list, plus one.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "platform/CityLock.h"
#include "render/scene/MoverDrawing.h"
#include "s3d/ModelInstance.h"
#include "sc4/DrawContext.h"

// What the scene needs to know of the models (the model maker: app/NativeModelMaker.cpp).
class IMoverModels {
public:
    virtual ~IMoverModels() = default;
    // The model's records, or null when its draw is more than cS3DModelInstance's own.
    virtual const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance* model) = 0;
    // The records with references of their own, and their end.
    virtual scene::MoverResource* Take(s3d::cIS3DModelInstance* model, const s3d::cS3DMeshAndMaterial& records) = 0;
    virtual void Free(scene::MoverResource* resource) = 0;
    // An animated sprite; then what it draws in the context's view (false: nothing at this zoom), refreshed as its draw does it
    // when it is in view and left alone otherwise.
    virtual bool IsSprite(s3d::cIS3DModelInstance* model) = 0;
    virtual bool ReadSprite(s3d::cIS3DModelInstance* model, SC4DrawContext& context, bool inView, scene::Sprite& out) = 0;
};

class cMoverScene {
public:
    explicit cMoverScene(IMoverModels& models) : drawing(kByteLimit), models_(models) { BeginEpoch(); }
    ~cMoverScene() { Drop(); }

    // Returns the model whose element now has the place `mover` (null: none).
    s3d::cIS3DModelInstance* Remove(std::uint32_t mover) {
        platform::AssertCityOwner("cMoverScene::Remove");
        if (mover == 0 || mover > entries_.size()) return nullptr;
        if (entries_[mover - 1].records) drawing.link.Remove(entries_[mover - 1].handle);
        entries_[mover - 1] = entries_.back();
        entries_.pop_back();
        return mover <= entries_.size() ? entries_[mover - 1].model : nullptr;
    }
    // Another city, or the end of this one: nothing sent before is drawn again, and no reference of it stays.
    void BeginEpoch() {
        static std::uint32_t epochs = 0;   // over all renderers
        Drop();
        drawing.link.BeginEpoch(++epochs);
    }
    void Drop() {
        platform::AssertCityOwner("cMoverScene::Drop");
        entries_.clear();
        drawing.Drop();
        FreeReturned();
    }

    std::size_t Count() const { return entries_.size(); }
    s3d::cIS3DModelInstance* Model(std::size_t i) const { return entries_[i].model; }

    // ---- one picture: Begin, Meet for each model of the dynamic view, Publish ----
    // allRecorded: no model has its usual draw (the debug view of the bounding boxes).
    scene::MoverPicture& Begin(bool allRecorded) {
        platform::AssertCityOwner("cMoverScene::Begin");
        FreeReturned();
        ++picture_;
        allRecorded_ = allRecorded;
        scene::MoverPicture& picture = drawing.link.PacketBody();
        picture.Clear();
        return picture;
    }
    // The model of the element whose `mover` this is; a new one gets its place there. Returns its place in picture.moving, and
    // whether it is met for the first time in this picture (then Read fills the rest).
    std::uint32_t Meet(std::uint32_t& mover, s3d::cIS3DModelInstance* model, scene::MoverPicture& picture, bool& first) {
        if (mover == 0) {
            entries_.push_back({model, nullptr, {}, nullptr, models_.IsSprite(model)});
            mover = static_cast<std::uint32_t>(entries_.size());
        }
        Entry& entry = entries_[mover - 1];
        first = entry.picture != picture_;
        if (first) {
            entry.picture = picture_;
            entry.place = static_cast<std::uint32_t>(picture.moving.size());
            picture.moving.emplace_back();
        }
        return entry.place;
    }
    // What the model draws. Recorded: the caller writes its calls down.
    void Read(std::uint32_t mover, SC4DrawContext& context, bool inView, scene::MoverPicture& picture) {
        Entry& entry = entries_[mover - 1];
        scene::Moving& moving = picture.moving[entry.place];
        using Kind = scene::Moving::Kind;
        const s3d::cS3DMeshAndMaterial* records = allRecorded_ || entry.sprite ? nullptr : models_.PlainRecords(entry.model);
        if (entry.records && !records) drawing.link.Remove(entry.handle);
        const bool joins = records && !entry.records;
        entry.records = records;
        if (records) {
            if (joins || !SameRecords(*records, *entry.sent)) Send(entry, joins);
            moving.kind = Kind::Plain;
            moving.at = static_cast<std::uint32_t>(picture.movers.size());
            scene::Mover& out = picture.movers.emplace_back();
            out.handle = entry.handle;
            entry.model->GetTransform(out.transform);
            out.attributes = entry.model->GetDrawAttributes();
            if (picture.view.cullSmall) {
                cS3DBoundingBox box;
                entry.model->GetWorldBounds(box);
                out.largestExtent = scene::LargestExtent(box);
            }
            if (inView) out.light = Light(entry, context, out.attributes);
        } else if (entry.sprite && !allRecorded_) {
            scene::Sprite sprite;
            if (!models_.ReadSprite(entry.model, context, inView, sprite)) return;
            if (inView) sprite.light = Light(entry, context, sprite.attributes);
            moving.kind = Kind::Sprite;
            moving.at = static_cast<std::uint32_t>(picture.sprites.size());
            picture.sprites.push_back(sprite);
        } else if (inView) {
            moving.kind = Kind::Recorded;
        }
    }
    bool Met(std::size_t i) const { return entries_[i].picture == picture_; }
    void Publish() {
        // Over the limit of what may wait: everything is sent again at once. The drawing is this same thread, so what it has not read is
        // read here, and no earlier baseline waits when this one is sent; a drawing thread of its own would keep its last picture until its next one.
        if (drawing.link.Lost()) {
            drawing.link.HoldBack();
            drawing.link.BeginBaseline();
            for (Entry& entry : entries_)
                if (entry.records) Send(entry, false);
            drawing.link.EndBaseline();
        }
        drawing.link.Publish();
    }

    scene::MoverDrawing drawing;

private:
    static constexpr std::size_t kByteLimit = 8u << 20;   // tens of thousands of changes that nobody has read
    struct Entry {
        s3d::cIS3DModelInstance* model;
        const s3d::cS3DMeshAndMaterial* records;   // the model's own, live; null while it is not drawn from a resource
        scene::Handle handle;
        const scene::MoverResource* sent;          // what the drawing has or will read; alive until it is replaced or removed
        bool sprite;
        std::uint64_t picture = 0;                 // the last one it was met in,
        std::uint32_t place = 0;                   // and its place there
        cIGZUnknown* owner = nullptr;              // when its shadow was asked for; only compared
        scene::ModelShadow shadow = scene::ModelShadow::Model;
    };

    static scene::TakenLight Light(Entry& entry, const SC4DrawContext& context, const s3d::SC4DrawAttributes& attributes) {
        if ((attributes.flags & 4u) != 0) return {};   // self-lit
        cIGZUnknown* owner = entry.model->GetOwner();
        if (owner != entry.owner && context.LightingManager()) {   // which shadow it takes is its owner's for good
            entry.owner = owner;
            entry.shadow = context.LightingManager()->ShadowOf(owner);
        }
        return context.LightOf(entry.model, &entry.shadow);
    }
    static std::size_t Bytes(const scene::MoverResource& r) {
        return sizeof r + r.meshes.size() * (sizeof(s3d::MeshRecord) + sizeof(s3d::MaterialRecord) + sizeof(scene::MaterialTextures));
    }
    static scene::MaterialTextures Textures(const s3d::cS3DMeshAndMaterial& records, unsigned i) {
        s3d::cS3DMaterial material;
        std::memcpy(&material, records.Material(i).data(), sizeof material);
        return s3d::BoundTextures(material, false);
    }
    static bool SameRecords(const s3d::cS3DMeshAndMaterial& live, const scene::MoverResource& r) {
        const std::size_t count = r.meshes.size();
        if (static_cast<std::size_t>(live.MeshCount()) != count) return false;
        if (count == 0) return true;
        if (std::memcmp(&live.Mesh(0), r.meshes.data(), count * sizeof(s3d::MeshRecord)) != 0 ||
            std::memcmp(&live.Material(0), r.materials.data(), count * sizeof(s3d::MaterialRecord)) != 0)
            return false;
        for (unsigned i = 0; i < count; ++i) {
            const scene::MaterialTextures now = Textures(live, i);
            if (std::memcmp(&now, &r.textures[i], sizeof now) != 0) return false;
        }
        return true;
    }
    void Send(Entry& entry, bool joins) {
        scene::MoverResource* resource = models_.Take(entry.model, *entry.records);
        resource->textures.clear();
        for (unsigned i = 0; i < resource->materials.size(); ++i) resource->textures.push_back(Textures(*entry.records, i));
        entry.sent = resource;   // over the limit it is on its way back, but freed only after the baseline sent another
        if (joins) entry.handle = drawing.link.Insert(resource, Bytes(*resource));
        else drawing.link.Change(entry.handle, resource, Bytes(*resource));
    }
    void FreeReturned() {
        drawing.link.FreeReturned([this](scene::MoverResource* resource) { models_.Free(resource); });
    }

    IMoverModels& models_;
    std::vector<Entry> entries_;
    std::uint64_t picture_ = 0;
    bool allRecorded_ = false;
};
