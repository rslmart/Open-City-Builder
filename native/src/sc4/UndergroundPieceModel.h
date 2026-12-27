// An underground piece's model: in the original the piece is its own model instance; here the model forwards to it
// (bounds, position, sort value and its two-pass Draw: trench and walls, then the piece).
#pragma once

#include "s3d/ModelInstance.h"
#include "sc4/KeptDraw.h"
#include "sc4/UndergroundOccupant.h"

namespace sc4 {

class cSC4UndergroundPieceModel final : public s3d::cS3DModelInstanceBasic, public IKeptDraw {
public:
    explicit cSC4UndergroundPieceModel(cSC4UndergroundOccupant& piece) : piece_(piece) {
        piece_.AddRef();
        SetOwner(static_cast<cISC4Occupant*>(&piece));
    }
    ~cSC4UndergroundPieceModel() override { piece_.Release(); }
    void GetWorldBounds(cS3DBoundingBox& out) override { piece_.GetBoundingBox(out.min, out.max); }
    void GetTransform(cS3DTransform& out) override {
        cS3DModelInstanceBasic::GetTransform(out);
        float position[3];
        piece_.GetPosition(position);
        for (int i = 0; i < 3; ++i) out.translation[i] = position[i];
    }
    int Draw(SC4DrawContext* context, bool highlight) override { return context ? piece_.Draw(context, highlight) : 1; }
    void GetSortValue(std::uint32_t& out) const override { piece_.GetSortValue(out); }
    bool AddDrawState(const SC4DrawContext& context, DrawState& state) override { return piece_.AddDrawState(context, state); }

private:
    // Referenced for as long as the model is, as in the original, where a reference to the model is one to the piece (GetModelInstances
    // 0x1001aba4a, Windows 0x00659d70). The owner's reference ends with the placeable object's RemoveAll, but the renderer keeps a removed
    // model until its queue of changes is worked off, and a view that scrolls is drawn before that.
    cSC4UndergroundOccupant& piece_;
};

}  // namespace sc4
