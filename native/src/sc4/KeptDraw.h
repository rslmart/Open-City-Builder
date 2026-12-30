// Models with a draw of their own that the drawing keeps (built-in mod "simthread", port; sc4/MoverScene.h): the calls of such a
// draw are written down once, with everything they use, and played in every picture until something the draw reads has changed.
#pragma once

#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

#include "render/scene/DrawTape.h"
#include "render/scene/MovingRow.h"
#include "s3d/MaterialManager.h"
#include "s3d/ModelInstance.h"
#include "sc4/DrawContext.h"

namespace scene {
struct GroundCell;
struct MoverResource;
struct Sprite;
}

// What the scene needs to know of the models (the model maker: app/NativeModelMaker.cpp).
class IMoverModels {
public:
    virtual ~IMoverModels() = default;
    // The model's records, or null when its draw is more than cS3DModelInstance's own.
    virtual const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance* model) = 0;
    // What of that goes by the model's class, which never changes, so that the movers ask once a model: false, it never has records; true
    // with `instance`, it has that one's (InstanceRecords); true without, PlainRecords is asked every time.
    virtual bool PlainClass(s3d::cIS3DModelInstance*, const s3d::cS3DModelInstance*& instance) { instance = nullptr; return true; }
    static const s3d::cS3DMeshAndMaterial* InstanceRecords(const s3d::cS3DModelInstance& instance) {
        return instance.CountedVertexArrays() && instance.GetResModel() ? &instance : nullptr;
    }
    // The records with references of their own, and their end.
    virtual scene::MoverResource* Take(s3d::cIS3DModelInstance* model, const s3d::cS3DMeshAndMaterial& records) = 0;
    virtual void Free(scene::MoverResource* resource) = 0;
    // An animated sprite; then what it draws in the context's view (false: nothing at this zoom), refreshed as its draw does it
    // when it is in view and left alone otherwise.
    virtual bool IsSprite(s3d::cIS3DModelInstance* model) = 0;
    virtual bool ReadSprite(s3d::cIS3DModelInstance* model, SC4DrawContext& context, bool inView, scene::Sprite& out) = 0;
    // What its Pick goes by, its corners, stands where it was looked at last: how far that is from its place.
    virtual cS3DVector3 SpriteBehind(s3d::cIS3DModelInstance*) { return {}; }
    // An animation: its records change without a report to the renderer.
    virtual bool IsAnimated(s3d::cIS3DModelInstance*) { return false; }
    // Whether a model's owner is an automaton: its mark, and in `out` its row but for the number; copy: its see-through copy, which has no
    // owner, if there is one. Null: it is something else.
    virtual scene::MovingMark* ReadPlace(cIGZUnknown* /*owner*/, scene::MovingPlace& /*out*/, const s3d::cIS3DModelInstance*& /*copy*/) { return nullptr; }
    virtual bool Drives() { return false; }   // the player drives the one that the view follows
    // A ground texture (sc4::cSC4CellTextureModel). ReadCell: its record; false: `again`, and nothing that `told` does not cover has
    // changed. drawnLiveToo: SC4_SCENECHECK, where the model goes on drawing itself beside its record. DrawCell needs no city; 2: it
    // wants another pass.
    virtual bool IsCell(s3d::cIS3DModelInstance*) { return false; }
    virtual bool ReadCell(s3d::cIS3DModelInstance*, bool /*again*/, std::uint32_t& /*told*/, bool /*drawnLiveToo*/, scene::GroundCell&) { return false; }
    virtual void CellDrawn(s3d::cIS3DModelInstance*, const scene::GroundCell&) {}   // it leaves the static view: what its record came to
    virtual int DrawCell(SC4DrawContext&, scene::GroundCell&) { return 1; }
    virtual void ReadyCell(scene::GroundCell&, int /*zoom*/) {}   // with the city: its texture at that zoom
};

// All the values a draw depends on, as one number: two pictures with the same one get the same calls.
class DrawState {
public:
    explicit DrawState(IMoverModels& models) : models_(models) {}
    std::uint64_t Value() const { return sum_; }

    void Add(const void* values, std::size_t bytes) { sum_ = scene::Mix(sum_, values, bytes); }
    template <class T>
    void Add(const T& value) {   // a type without padding
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        Add(&value, sizeof value);
    }
    template <class T>
    void Add(const std::vector<T>& values) {
        Add(values.size());
        Add(values.data(), values.size() * sizeof(T));
    }
    void Add(const cS3DTransform& t) {   // its change counter is no part of the value
        Add(t.flags);
        Add(t.scale);
        Add(t.rotation);
        Add(t.translation);
    }
    // A plain model that is drawn along (null: none). False: it has a draw of its own.
    bool AddModel(s3d::cIS3DModelInstance* model, const SC4DrawContext& context) {
        Add(model != nullptr);
        if (!model) return true;
        const s3d::cS3DMeshAndMaterial* records = models_.PlainRecords(model);
        if (!records) return false;
        AddRecords(*model, records, context);
        return true;
    }
    // What cS3DModelInstance's own draw takes from a model with these records.
    void AddRecords(s3d::cIS3DModelInstance& model, const s3d::cS3DMeshAndMaterial* records, const SC4DrawContext& context) {
        cS3DTransform transform;
        model.GetTransform(transform);
        Add(transform);
        Add(model.GetDrawAttributes());
        cS3DBoundingBox box;   // for its light and whether it is too small to be drawn
        model.GetWorldBounds(box);
        Add(box);
        const scene::ModelView view = context.ModelDrawView();
        Add(view.cullSmall);
        if (view.cullSmall) {
            Add(view.unitsPerWorld);
            Add(view.smallest);
        }
        // The records' own bytes: the vertices, indices and draws a mesh record points at are taken as never changing.
        for (int i = 0; i < records->MeshCount(); ++i) {
            Add(records->Mesh(i));
            Add(records->Material(i));
            s3d::cS3DMaterial material;
            std::memcpy(&material, records->Material(i).data(), sizeof material);
            Add(s3d::BoundTextures(material, false));
        }
    }

private:
    IMoverModels& models_;
    std::uint64_t sum_ = 0;
};

class IKeptDraw {
public:
    // Adds everything that Draw(&context, false) takes from the model and the city, whatever its render pass; the view's matrices,
    // the light and the context's own state are not part of it, they are the picture's. False: it is written down anew in every picture.
    virtual bool AddDrawState(const SC4DrawContext& context, DrawState& state) = 0;

protected:
    ~IKeptDraw() = default;
};
