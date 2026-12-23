// The city's side of the moving plain models' scene (built-in mod "simthread", port; the drawing's side is
// render/scene/MoverDrawing.h). cSC43DRender owns one while the mod is on and calls it from its entry points; every call here is
// made with the city lock held, by the main thread or the simulation thread.
//
// A model joins when it moves for the first time (MoveModel of an element outside the static view) and leaves when it leaves the
// grid or goes into the static view. SC43DGridElement::mover is its place in the list, plus one.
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
};

class cMoverScene {
public:
    explicit cMoverScene(IMoverModels& models) : drawing(kByteLimit), models_(models) { BeginEpoch(); }
    ~cMoverScene() { Drop(); }

    // Every returned index is the element's new `mover`.
    std::uint32_t Add(s3d::cIS3DModelInstance* model) {
        platform::AssertCityOwner("cMoverScene::Add");
        const s3d::cS3DMeshAndMaterial* records = models_.PlainRecords(model);
        if (!records) return 0;
        Entry entry{model, records, {}, nullptr, nullptr, scene::ModelShadow::Model};
        scene::MoverResource* resource = models_.Take(model, *records);
        entry.handle = drawing.link.Insert(resource, Bytes(*resource));
        if (!drawing.link.Lost()) entry.sent = resource;   // else it came straight back; the baseline sends another
        entries_.push_back(entry);
        return static_cast<std::uint32_t>(entries_.size());
    }
    // Returns the model whose element now has the place `mover` (null: none).
    s3d::cIS3DModelInstance* Remove(std::uint32_t mover) {
        platform::AssertCityOwner("cMoverScene::Remove");
        if (mover == 0 || mover > entries_.size()) return nullptr;
        drawing.link.Remove(entries_[mover - 1].handle);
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

    // The packet of the next picture: every mover's transform and draw attributes, with the changes of their records sent before.
    void Extract(const scene::ModelView& view, IS4LightingManager* lighting) {
        platform::AssertCityOwner("cMoverScene::Extract");
        FreeReturned();
        if (drawing.link.WantsBaseline()) {
            drawing.link.BeginBaseline();
            for (Entry& entry : entries_) Send(entry);
            drawing.link.EndBaseline();
        }
        scene::MoverPicture& picture = drawing.link.PacketBody();
        picture.view = view;
        picture.movers.clear();
        for (Entry& entry : entries_) {
            if (drawing.link.Lost()) break;
            if (!SameRecords(*entry.records, *entry.sent)) Send(entry);
            scene::Mover& mover = picture.movers.emplace_back();
            mover.handle = entry.handle;
            entry.model->GetTransform(mover.transform);
            mover.attributes = entry.model->GetDrawAttributes();
            entry.model->GetWorldBounds(mover.box);
            if (view.cullSmall) mover.largestExtent = scene::LargestExtent(mover.box);
            if (cIGZUnknown* owner = entry.model->GetOwner(); owner != entry.owner) {   // which light it takes is its owner's for good
                entry.owner = owner;
                entry.shadow = lighting ? lighting->ShadowOf(owner) : scene::ModelShadow::Model;
            }
            mover.shadow = entry.shadow;
        }
        if (drawing.link.Lost()) picture.movers.clear();
        drawing.link.Publish();
    }

    // The prepared draw of a model, when the city has not changed it since: the same model with the same owner, transform, attributes and
    // records. Null: draw it live. (Its bounds are its resource's and never change.)
    const scene::MoverDrawing::Prepared* Match(std::uint32_t mover) const {
        if (mover == 0 || mover > entries_.size()) return nullptr;
        const Entry& entry = entries_[mover - 1];
        const scene::MoverDrawing::Prepared* p = drawing.Find(entry.handle);
        if (!p) return nullptr;
        cS3DTransform transform;
        entry.model->GetTransform(transform);
        const s3d::SC4DrawAttributes attributes = entry.model->GetDrawAttributes();
        return entry.model->GetOwner() == entry.owner && scene::SameTransform(transform, p->mover->transform) && std::memcmp(&attributes, &p->mover->attributes, sizeof attributes) == 0 &&
                       SameRecords(*entry.records, *p->resource)
                   ? p
                   : nullptr;
    }

    scene::MoverDrawing drawing;

private:
    static constexpr std::size_t kByteLimit = 8u << 20;   // tens of thousands of changes that nobody has read
    struct Entry {
        s3d::cIS3DModelInstance* model;
        const s3d::cS3DMeshAndMaterial* records;   // the model's own, live
        scene::Handle handle;
        const scene::MoverResource* sent;          // what the drawing has or will read; alive until it is replaced or removed
        cIGZUnknown* owner = nullptr;              // when its shadow was asked for; only compared
        scene::ModelShadow shadow = scene::ModelShadow::Model;
    };

    static std::size_t Bytes(const scene::MoverResource& r) {
        return sizeof r + r.meshes.size() * sizeof(s3d::MeshRecord) + r.materials.size() * sizeof(s3d::MaterialRecord);
    }
    static bool SameRecords(const s3d::cS3DMeshAndMaterial& live, const scene::MoverResource& r) {
        const std::size_t count = r.meshes.size();
        return static_cast<std::size_t>(live.MeshCount()) == count &&
               (count == 0 || (std::memcmp(&live.Mesh(0), r.meshes.data(), count * sizeof(s3d::MeshRecord)) == 0 &&
                               std::memcmp(&live.Material(0), r.materials.data(), count * sizeof(s3d::MaterialRecord)) == 0));
    }
    void Send(Entry& entry) {
        scene::MoverResource* resource = models_.Take(entry.model, *entry.records);
        drawing.link.Change(entry.handle, resource, Bytes(*resource));
        if (!drawing.link.Lost()) entry.sent = resource;
    }
    void FreeReturned() {
        drawing.link.FreeReturned([this](scene::MoverResource* resource) { models_.Free(resource); });
    }

    IMoverModels& models_;
    std::vector<Entry> entries_;
};
