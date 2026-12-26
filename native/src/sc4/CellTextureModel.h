// cSC4CellTextureModel (0x1000b5146..0x1000b5f5c, 0x100 bytes, iid 0xa9e2831d): the model a lot base texture
// occupant shows for one of its cells - a single textured quad on the cell, drawn in the static view. It is a
// cS3DModelInstanceBasic (no meshes or materials of its own): Draw sets the render state itself.
//
// Original layout (from +0x3c): +0x3c initialised, +0x40 the specification (LotBaseTextureSpecification: texture id,
// cell x / z at +0x44 / +0x45, rotation / flip at +0x46 / +0x47, RGBA at +0x48..+0x4b, combine mode +0x4c, frame +0x4d),
// +0x50 texture has alpha, +0x51 the zoom the textures were loaded for (0xff = none), +0x52 the view rotation,
// +0x58 cS3DTextureBinding*, +0x60 / +0x6c world bounds min / max, +0x78 four V3F_C4UB_T2F vertices (0x18 each, a
// strip over (x0, z0), (x1, z0), (x0, z1), (x1, z1)), +0xd8 "on a locked lot" (the quad is flat at the lot's altitude),
// +0xdc the four uv pairs again for the terrain cell draw.
//
// Seams: the lot manager / lot developer / terrain / texture binding factory (ICellTextureModelHost). The lighting
// manager colours the locked-lot quad's corners (SetupVertices' second half).
//
// Port notes:
//  * The unlocked path draws through the draw context's terrain cell helper (+0x78 vslot 0x78) in the original, which
//    is not recovered; the port draws the same cell as its quad over the four terrain vertex altitudes.
//  * The combine path (a combine mode other than 0xff) tints with the spec colour, times the draw context's global light,
//    through the lot texture combiner (0x21020000 with the mode in the first byte, then 0x0001 / 0x03); mode 3 falls back
//    to mode 1 at half alpha without add-signed (render properties +0x778).
#pragma once
#include <cstdint>

#include "s3d/ModelInstance.h"
#include "sc4/LotBaseTextureOccupant.h"

namespace scene { struct GroundCell; }

namespace sc4 {

// cS3DTextureBinding as this model reads it: +0 the frame texture ids, +8 the frame count.
struct CellTextureBinding {
    const std::uint32_t* frames = nullptr;
    std::uint32_t frameCount = 0;
    bool hasAlpha = false;   // the binding factory's texture info (vslot 0x40) flag
    bool late = false;       // port: DrawnTexture's: it was asked for and comes with a later picture
    mutable int uses = 0;    // port: the models that hold it
};

class ICellTextureModelHost {
public:
    virtual ~ICellTextureModelHost() = default;
    // SL::spLotDeveloper vslot 0x170 false and SL::spLotManager vslot 0x28 (x, z, 0) gives a lot whose vslot 0x60 bit 0
    // (vertices locked) is set: true with the lot's altitude (vslot 0x80).
    virtual bool LockedLotAltitude(int cellX, int cellZ, float& altitude) = 0;
    // SL::spTerrain vslot 0x88: the four corner altitudes of a cell, (x, z), (x + 1, z), (x, z + 1), (x + 1, z + 1).
    virtual void CellCornerAltitudes(int cellX, int cellZ, float out[4]) = 0;
    // The draw context's terrain view (context +0x4c) vslot 0x3c, cSTETerrainView3D::DrawTexturedTerrainQuad (Windows
    // 0x00752940): the cell of the terrain drawn with the texture and state the context has now. The view uses its own
    // vertices for the four corners, so the cell has the ground's lit colours as they are at this draw and is split along the
    // ground's diagonal; `uvs` = u, v per corner, (x, z), (x + 1, z), (x, z + 1), (x + 1, z + 1). Unless `force`, a cell outside
    // the terrain's draw region is not drawn.
    virtual void DrawTerrainQuad(SC4DrawContext& context, int cellX, int cellZ, const float uvs[8], float alpha, bool force) = 0;
    // SL::spLightingManager vslot 0xc0 GetColor(position, normal, r, g, b): the lit colour of a locked lot's corner.
    // False without a lighting manager.
    virtual bool LightColor(const cS3DVector3& position, const cS3DVector3& normal, std::uint8_t rgb[3]) {
        (void)position; (void)normal; (void)rgb;
        return false;
    }
    // SL::spTextureBindingFactory vslot 0x20 with {0x7ab50e44, 0x0986135e, instance}; null when missing. Not owned.
    virtual const CellTextureBinding* TextureBinding(std::uint32_t instance) = 0;
    // Port (built-in mod "simthread"): the same for the drawing, from its own table. False: there is none (yet).
    virtual bool DrawnTexture(std::uint32_t instance, CellTextureBinding& out) {
        const CellTextureBinding* binding = TextureBinding(instance);
        if (binding) out = *binding;
        return binding != nullptr;
    }
};
ICellTextureModelHost* CellTextureModelHost();
void SetCellTextureModelHost(ICellTextureModelHost* host);

class cSC4CellTextureModel final : public s3d::cS3DModelInstanceBasic, public ILotCellTextureModel {
public:
    cSC4CellTextureModel() = default;   // @ 0x1000b5146
    ~cSC4CellTextureModel() override { SetBinding(nullptr); }

    bool QueryInterface(std::uint32_t iid, void** out) override;   // @ 0x1000b5408
    std::uint32_t AddRef() override { return s3d::cS3DModelInstanceBasic::AddRef(); }     // @ 0x1000b5f26
    std::uint32_t Release() override { return s3d::cS3DModelInstanceBasic::Release(); }   // @ 0x1000b5f34

    void Init(const LotBaseTextureSpecification& spec);             // @ 0x1000b5252

    // cIS3DModelInstance
    void GetWorldBounds(cS3DBoundingBox& out) override;             // @ 0x1000b5482
    bool OnlyReads() const override { return true; }   // port
    bool Pick(cSC4PickContext*) override { return false; }          // @ 0x1000b54dc
    int Draw(SC4DrawContext* context, bool highlight) override;     // @ 0x1000b54f4
    void GetSortValue(std::uint32_t& out) const override;           // @ 0x1000b57f8
    void SetDrawAttributes(const s3d::SC4DrawAttributes&) override {}   // @ 0x1000b5f42

    // ILotCellTextureModel
    void UpdateTextures(int zoom, const LotBaseTextureSpecification& spec) override;   // @ 0x1000b5968
    void SetupVertices(bool updateVertices, bool updateLighting, void* terrain, void* lighting) override;   // @ 0x1000b5b60
    void SetupVertexPositions();   // SetupVertices' first half (updateVertices)
    sc4::cIS3DModelInstance* ModelInstance() override {
        return reinterpret_cast<sc4::cIS3DModelInstance*>(static_cast<s3d::cIS3DModelInstance*>(this));
    }

    const std::uint8_t* VertexColor(int corner) const;   // the test's view of a corner's rgba

    // Port (built-in mod "simthread"): IMoverModels::ReadCell and DrawCell.
    bool ReadRecord(bool again, std::uint32_t& told, bool drawnLiveToo, scene::GroundCell& out);
    void DrawnFromRecord(const scene::GroundCell& cell);   // it draws itself again from here on
    static int DrawRecord(SC4DrawContext& context, scene::GroundCell& cell);
    static void ReadyRecord(scene::GroundCell& cell, int zoom);

private:
    struct Vertex {   // V3F_C4UB_T2F
        float x = 0, y = 0, z = 0;
        std::uint8_t rgba[4] = {0, 0, 0, 0};
        float u = 0, v = 0;
    };
    static_assert(sizeof(Vertex) == 0x18, "vertex stride");

    void DoZoomChange(int zoom);                                    // @ 0x1000b579e
    void SetBinding(const CellTextureBinding* binding) {            // the old one is released
        if (binding) ++binding->uses;
        if (binding_) --binding_->uses;
        binding_ = binding;
    }
    bool LoadTextures(int zoom);                                    // @ 0x1000b5994
    void UpdateTextureRotation();                                   // @ 0x1000b5a7e
    // Draw's second half, the calls; `light`: the global one, null: the context's manager is asked.
    static int Submit(SC4DrawContext& context, const LotBaseTextureSpecification& spec, std::uint32_t texture, bool hasAlpha, const Vertex* lockedQuad,
                      const float* cellUVs, const cS3DVector3* light);

    bool initialized_ = false;                       // +0x3c
    LotBaseTextureSpecification spec_{};             // +0x40 (the constructor sets combine mode / frame to 0xff)
    bool textureHasAlpha_ = false;                   // +0x50
    std::uint8_t loadedZoom_ = 0xff;                 // +0x51
    std::uint8_t viewRotation_ = 0xff;               // +0x52
    const CellTextureBinding* binding_ = nullptr;    // +0x58
    float boundsMin_[3] = {1, 1, 1};                 // +0x60
    float boundsMax_[3] = {0, 0, 0};                 // +0x6c
    Vertex vertices_[4];                             // +0x78
    bool onLockedLot_ = false;                       // +0xd8
    float cellUVs_[8] = {};                          // +0xdc
    bool texturesLoaded_ = false;                    // port: since the last record of it
    std::uint32_t sortValue_ = 0;                    // port: of the texture it was last drawn with, also by its record
    std::uint32_t changes_ = 0;                      // port: counts what ReadRecord has to tell
};

}  // namespace sc4
