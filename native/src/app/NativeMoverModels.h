#pragma once

#include <typeinfo>

#include "s3d/ModelInstance.h"
#include "s3d/ModelInstanceAnimatedMesh.h"
#include "s3d/ModelInstanceAnimatedSprite.h"
#include "s3d/ModelProcessor.h"
#include "sc4/Automaton.h"
#include "sc4/CellTextureModel.h"
#include "sc4/MoverScene.h"

namespace native {

// The dynamic view's scene (built-in mod "simthread", sc4/MoverScene.h). The records point into the model resource (index
// groups, draw lists) and at counted vertex arrays, which a frame change swaps: a copy counts both, so neither a removed model
// nor the resource manager's collection (it drops what only its cache still counts) frees what a picture draws. The model
// resource also holds the texture bindings that the records point at.
class MoverModels final : public IMoverModels {
public:
    bool PlainClass(s3d::cIS3DModelInstance* model, const s3d::cS3DModelInstance*& instance) override {
        const std::type_info& type = typeid(*model);
        const bool plain = type == typeid(s3d::cS3DModelInstance) || type == typeid(s3d::cS3DModelInstanceAnimated);
        instance = plain ? dynamic_cast<const s3d::cS3DModelInstance*>(model) : nullptr;
        return plain;
    }
    const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance* model) override {
        const s3d::cS3DModelInstance* instance = nullptr;
        return PlainClass(model, instance) ? InstanceRecords(*instance) : nullptr;
    }
    scene::MoverResource* Take(s3d::cIS3DModelInstance* model, const s3d::cS3DMeshAndMaterial& records) override {
        auto* copy = new scene::MoverResource;
        const int count = records.MeshCount();
        for (int i = 0; i < count; ++i) {
            copy->meshes.push_back(records.Mesh(i));
            copy->materials.push_back(records.Material(i));
            if (s3d::cS3DVertexArray* vertices = s3d::MeshRecordAt(records, i).vertexArray) vertices->AddRef();
        }
        s3d::cIS3DResModel* resource = model->GetResModel();
        resource->AddRef();
        copy->cityReference = resource;
        return copy;
    }
    void Free(scene::MoverResource* copy) override {
        for (s3d::MeshRecord& record : copy->meshes)
            s3d::AssignMeshVertexArray(reinterpret_cast<s3d::ModelProcessorMesh*>(record.data())->vertexArray, nullptr);
        static_cast<s3d::cIS3DResModel*>(copy->cityReference)->Release();
        delete copy;
    }
    bool IsSprite(s3d::cIS3DModelInstance* model) override { return typeid(*model) == typeid(s3d::cS3DModelInstanceAnimatedSprite); }
    bool ReadSprite(s3d::cIS3DModelInstance* model, SC4DrawContext& context, bool inView, scene::Sprite& out) override {
        return dynamic_cast<s3d::cS3DModelInstanceAnimatedSprite*>(model)->Look(&context, inView, out);
    }
    cS3DVector3 SpriteBehind(s3d::cIS3DModelInstance* model) override {
        const auto& sprite = *dynamic_cast<const s3d::cS3DModelInstanceAnimatedSprite*>(model);
        const auto& corner = sprite.Vertices()[0];
        const float *from = sprite.CornerOffsets()[0], *at = sprite.Transform().translation;
        return {corner.x - from[0] - at[0], corner.y - from[1] - at[1], corner.z - from[2] - at[2]};
    }
    bool IsAnimated(s3d::cIS3DModelInstance* model) override { return typeid(*model) == typeid(s3d::cS3DModelInstanceAnimated); }
    // The rows of the automata (render/scene/MovingRow.h). A train's cars go by the flags of the engine that pulls them.
    static inline sc4::cSC4Automaton* (*followed)() = nullptr;   // the one the view follows (app/NativeModelMaker.cpp)
    // By its state: the flag of that name is also a queue's, a riot's and an attractor's.
    static bool PlayerDrives(const sc4::cSC4Automaton& leads) { return leads.FindState(sc4::kStatePlayerDrive) != nullptr; }
    scene::MovingMark* ReadPlace(cIGZUnknown* owner, scene::MovingPlace& out, const s3d::cIS3DModelInstance*& copy) override {
        void* raw = nullptr;
        if (!owner->QueryInterface(sc4::kAutomatonIid, &raw) || !raw) return nullptr;
        auto* automaton = static_cast<sc4::cSC4Automaton*>(raw);   // cSC4Automaton::QueryInterface hands out `this` for it
        automaton->Release();   // the model holds it
        const cS3DVector3 &at = automaton->Position(), &heading = automaton->Orientation();
        out.type = automaton->GetGZCLSID();
        out.place[0] = at.x, out.place[1] = at.y, out.place[2] = at.z;
        out.heading[0] = heading.x, out.heading[1] = heading.y, out.heading[2] = heading.z;
        if (const sc4::cSC4Automaton* leads = automaton->FindDrivingAutomaton()) {
            if (PlayerDrives(*leads)) out.flags |= scene::MovingPlace::kDriven;
            if (followed && leads == followed()) out.flags |= scene::MovingPlace::kFollowed;
        }
        if (const sc4::IAutomatonModel* ghost = automaton->GhostModel()) copy = ghost->Instance();
        return &automaton->Mark();
    }
    bool Drives() override {
        sc4::cSC4Automaton* const target = followed ? followed() : nullptr;
        const sc4::cSC4Automaton* const leads = target ? target->FindDrivingAutomaton() : nullptr;
        return leads && PlayerDrives(*leads);
    }
    bool IsCell(s3d::cIS3DModelInstance* model) override { return typeid(*model) == typeid(sc4::cSC4CellTextureModel); }
    bool ReadCell(s3d::cIS3DModelInstance* model, bool again, std::uint32_t& told, bool drawnLiveToo, scene::GroundCell& out) override {
        return dynamic_cast<sc4::cSC4CellTextureModel*>(model)->ReadRecord(again, told, drawnLiveToo, out);
    }
    void CellDrawn(s3d::cIS3DModelInstance* model, const scene::GroundCell& cell) override { dynamic_cast<sc4::cSC4CellTextureModel*>(model)->DrawnFromRecord(cell); }
    int DrawCell(SC4DrawContext& context, scene::GroundCell& cell) override { return sc4::cSC4CellTextureModel::DrawRecord(context, cell); }
    void ReadyCell(scene::GroundCell& cell, int zoom) override { sc4::cSC4CellTextureModel::ReadyRecord(cell, zoom); }
};

}  // namespace native
