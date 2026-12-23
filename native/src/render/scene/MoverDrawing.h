// The moving plain models as the drawing keeps them (built-in mod "simthread", port): one resource per model (its mesh and
// material records) and, for each picture, a transform and draw attributes in a packet. Prepare needs no city lock: it reads the
// link only. The city's side is sc4/MoverScene.h.
#pragma once

#include <cstdint>
#include <vector>

#include "render/scene/GroundDrawing.h"
#include "render/scene/ModelDraw.h"
#include "render/scene/SceneLink.h"
#include "s3d/MeshAndMaterial.h"

namespace scene {

struct MoverResource : Returnable {
    std::vector<s3d::MeshRecord> meshes;
    std::vector<s3d::MaterialRecord> materials;
    void* cityReference = nullptr;   // the city's: what keeps the records' pointers alive (only its side looks at it)
};

struct Mover {
    Handle handle;
    cS3DTransform transform;
    s3d::SC4DrawAttributes attributes;
    float largestExtent = 0.0f;      // of its world bounds; 0 while small models are not left out
    cS3DBoundingBox box;             // its world bounds
    ModelShadow shadow = ModelShadow::Model;
};
struct MoverPicture {
    ModelView view;
    std::vector<Mover> movers;
};
using MoverLink = SceneLink<MoverResource, MoverPicture>;

class MoverDrawing {
public:
    struct Prepared {
        const Mover* mover = nullptr;
        const MoverResource* resource = nullptr;
        PreparedModel model;
    };

    explicit MoverDrawing(std::size_t byteLimit) : link(byteLimit) {}

    // Takes the newest packet, if there is one, and works its movers out for its view and, prepared before, the ground's light (null
    // or without one: the models stay unlit). The picture before is drawn by now.
    void Prepare(const GroundDrawing* ground = nullptr) {
        link.FinishPicture(picture_);
        if (!link.Acquire(++picture_)) return;
        const MoverPicture& picture = link.Current().body;
        lightRevision_ = ground ? ground->LightRevision() : 0;
        count_ = 0;
        slots_.clear();
        if (prepared_.size() < picture.movers.size()) prepared_.resize(picture.movers.size());
        for (const Mover& mover : picture.movers) {
            const MoverResource* resource = link.Find(mover.handle);
            if (!resource) continue;
            Prepared& p = prepared_[count_];
            p.mover = &mover;
            p.resource = resource;
            PrepareModel(picture.view, mover.transform, mover.largestExtent, p.model);
            p.model.lit = p.model.drawn && lightRevision_ != 0;
            if (p.model.lit) p.model.light = ground->ModelLight(mover.box, mover.shadow);
            if (mover.handle.index >= slots_.size()) slots_.resize(mover.handle.index + 1, 0);
            slots_[mover.handle.index] = ++count_;
        }
    }
    const ModelView& View() { return link.Current().body.view; }
    std::uint32_t PreparedCount() const { return count_; }
    std::uint64_t LightRevision() const { return lightRevision_; }   // of the light they are prepared with; 0: none
    const Prepared* Find(const Handle& handle) const {
        if (handle.index >= slots_.size() || slots_[handle.index] == 0) return nullptr;
        const Prepared& p = prepared_[slots_[handle.index] - 1];
        return p.mover->handle == handle ? &p : nullptr;
    }
    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        slots_.clear();
        count_ = 0;
        lightRevision_ = 0;
        link.Drop();
    }

    MoverLink link;

private:
    std::uint64_t picture_ = 0;
    std::vector<Prepared> prepared_;       // the first count_ are this picture's
    std::vector<std::uint32_t> slots_;     // by handle index: 1 + the place in prepared_
    std::uint32_t count_ = 0;
    std::uint64_t lightRevision_ = 0;
};

}  // namespace scene
