// What a class with a kept draw (sc4/KeptDraw.h) says its draw depends on. A change it does not name would leave a stale picture.
#pragma once
#include "sc4/KeptDraw.h"

namespace sc4test {

inline std::uint64_t KeptState(IKeptDraw& model, const SC4DrawContext& context) {   // 0: written down for every picture
    struct Models final : IMoverModels {   // every model is a plain one without meshes
        s3d::cS3DMeshAndMaterial none;
        const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance*) override { return &none; }
        scene::MoverResource* Take(s3d::cIS3DModelInstance*, const s3d::cS3DMeshAndMaterial&) override { return nullptr; }
        void Free(scene::MoverResource*) override {}
        bool IsSprite(s3d::cIS3DModelInstance*) override { return false; }
        bool ReadSprite(s3d::cIS3DModelInstance*, SC4DrawContext&, bool, scene::Sprite&) override { return false; }
    } models;
    DrawState state(models);
    return model.AddDrawState(context, state) ? state.Value() : 0;
}
// True: the change moves the state.
template <class Change>
bool Moves(IKeptDraw& model, const SC4DrawContext& context, Change&& change) {
    const std::uint64_t before = KeptState(model, context);
    change();
    const std::uint64_t after = KeptState(model, context);
    return before != 0 && after != 0 && before != after;
}

}  // namespace sc4test
