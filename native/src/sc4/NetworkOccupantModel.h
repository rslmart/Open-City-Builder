// The drawable half of cSC4NetworkOccupant: in the original the occupant *is* a cS3DModelInstanceBasic (its +0x68
// subobject) and GetModelInstances (0x10019eb90) hands that subobject to the model maker; Draw (0x10019e09a) paints the
// tile's quad (an under texture, then the piece texture at the occupant's variation) and its add-on triangles, with
// GetTexture (0x10019d976) resolving the network textures {0x7ab50e44, 0x1abe787d, id + zoom}. The port's occupant is not
// a model instance, so cSC4NetworkOccupantModel stands in for that subobject: a model instance that draws its occupant.
//
// A piece is lit where it is drawn or written down for drawing, when it is due (cSC4NetworkOccupant::LightForView).
#pragma once
#include <cstdint>

#include "s3d/ModelInstance.h"
#include "sc4/KeptDraw.h"
#include "sc4/NetworkOccupant.h"

struct cSC4PackedRenderState;

namespace sc4 {

// SL::spTextureBindingFactory as GetTexture uses it: the driver texture id of frame 0 of {0x7ab50e44, 0x1abe787d,
// instance}, or 0 when the texture does not exist.
class INetworkModelHost {
public:
    virtual ~INetworkModelHost() = default;
    virtual std::uint32_t NetworkTexture(std::uint32_t instance) = 0;
    // port (mod "roadstyles"): that picture with a turning lane, whose lines close into the ordinary one at `closes`, the picture's
    // sides (bits 0 left, 1 top, 2 right, 3 bottom); 0: it has none, a crossing's or the farthest zoom's
    virtual std::uint32_t TurningLaneTexture(std::uint32_t instance, unsigned closes) { (void)instance; (void)closes; return 0; }
    virtual INetworkOccupantLighting* Lighting() { return nullptr; }   // SL::spLightingManager; null: the colours stay
    // SL::spTerrain vslot 0x14c GetWaterSurfaceDisplayState / vslot 0x7c GetWaterLevel(x, z): the add-on parts' water test
    virtual bool WaterShown() { return false; }
    virtual float WaterLevel(float x, float z) { (void)x; (void)z; return 0.0f; }
};
INetworkModelHost* NetworkModelHost();
void SetNetworkModelHost(INetworkModelHost* host);

class cSC4NetworkOccupantModel final : public s3d::cS3DModelInstanceBasic, public IKeptDraw {
public:
    explicit cSC4NetworkOccupantModel(cSC4NetworkOccupant& occupant);
    ~cSC4NetworkOccupantModel() override;

    void GetWorldBounds(cS3DBoundingBox& out) override;          // 0x10019ef44
    bool OnlyReads() const override { return true; }   // port
    void GetTransform(cS3DTransform& out) override;
    int Draw(SC4DrawContext* context, bool highlight) override;  // 0x10019e09a
    bool AddDrawState(const SC4DrawContext& context, DrawState& state) override;   // port: what Draw reads
    bool Pick(cSC4PickContext* context) override;                // the piece's own pick (cSC4NetworkOccupant::Pick, i386 0x00133abc)
    void GetSortValue(std::uint32_t& out) const override;        // 0x10019ed38
    // The occupant's translucency (flag 2 and the alpha) over this model's own attributes: in the original they are one
    // record, the occupant's model instance.
    s3d::SC4DrawAttributes GetDrawAttributes() const override {
        s3d::SC4DrawAttributes attributes = cS3DModelInstanceBasic::GetDrawAttributes();
        const s3d::SC4DrawAttributes& own = occupant_.ModelDrawAttributes();
        attributes.flags = (attributes.flags & ~2u) | (own.flags & 2u);
        attributes.shade[3] = own.shade[3];
        return attributes;
    }

    // GetTexture (0x10019d976): the texture for `id` (plus the zoom when its low nibble is free), else `fallback`.
    static std::uint32_t GetTexture(std::uint32_t id, std::uint32_t fallback, int zoom);

private:
    // DrawOneWayArrow (i386 0x0013270a): the arrow decal over a one-way piece.
    void DrawOneWayArrow(SC4DrawContext* context, bool highlight, const cSC4PackedRenderState& state, int zoom);

    // Referenced: the renderer can hold this model after the occupant's placeable object has let go of it.
    cSC4NetworkOccupant& occupant_;
};

}  // namespace sc4
