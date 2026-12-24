// cSC4ViewInputControlTollBooth (Mac i386 0x004948bc..0x004950dc, 0x007fb724 / 0x007fb792): the toll cheat's tool. As the
// mouse moves over the city it looks for a straight piece of road, street, one-way road, highway, avenue or ground highway
// (exactly two opposite sides joined) under the cursor and previews the toll booth lot of that network type there: a
// "building_footprint_ok" effect (or "building_footprint_notok" off a straight piece) and the booth building as a generic
// prop, turned along the piece. The tool has no click handler: it only previews (the booths are placed by the place-lot
// tool, cSC4ViewInputControlPlaceLot's toll booth mode).
// Layout (i386, 0x38 bytes): cSC4ViewInputControl, +0x28 the preview prop (referenced), +0x2c the footprint effect
// (referenced), +0x30 the cursor state (0 not OK, 1 a booth on the piece, 2 a booth beside it; Init sets 1), +0x34 the lot
// configuration previewed (0 none).
#pragma once
#include <cstdint>

#include "gz/StreamOps.h"
#include "sc4/ViewInputControl.h"

struct cGZPersistResourceKey;

namespace sc4 {

class cSC4LotConfiguration;

constexpr std::uint32_t kTollBoothToolId = 0x8bfc65a7;
constexpr std::uint32_t kTollBoothCursorId = 0x88e70b76;

// cISC4NetworkOccupant as far as the tool asks it (i386 vslots).
class ITollBoothNetworkPiece {
public:
    virtual ~ITollBoothNetworkPiece() = default;
    virtual bool IsOfType(int networkType) = 0;                         // 0x58
    virtual std::uint32_t GetNetworkFlag() = 0;                         // 0x30
    virtual std::uint32_t GetEdgeTypesFlag(int networkType) = 0;        // 0x98
};

// cISC4VisualEffect (i386 vslots 0xc / 0x10 / 0x14 / 0x3c / 0x20).
class ITollBoothEffect : public cIGZUnknown {
public:
    virtual void Start(int transition) = 0;
    virtual void Stop(int transition) = 0;
    virtual bool IsStarted() = 0;
    virtual void GetSourceTransform(cS3DTransform& out) = 0;
    virtual void SetSourceTransform(const cS3DTransform& transform) = 0;
};

// cISC4PropOccupant and its occupant (AsOccupant, i386 vslot 0xc) as far as the tool uses them.
class ITollBoothProp : public cIGZUnknown {
public:
    virtual void SetFlag(std::uint32_t flag) = 0;                       // occupant 0x74
    virtual void SetBoolProperty(std::uint32_t property, bool value) = 0;   // occupant 0x18 -> cSCPropertyHelp::SetPropertyValue
    virtual void SetPosition(const float position[3]) = 0;              // occupant 0x24
    virtual void SetOrientation(int orientation) = 0;                   // prop 0x28
};

class ITollBoothHost {
public:
    virtual ~ITollBoothHost() = default;
    virtual bool PickTerrain(int x, int y, float out[3]) = 0;                       // SL::spView3D 0x90 (x, y, out, false)
    virtual void PositionToCell(float x, float z, int& cellX, int& cellZ) = 0;      // SL::spCity 0x17c
    virtual void CellCenterToPosition(int cellX, int cellZ, float& x, float& z) = 0;   // SL::spCity 0x184
    // SL::spTrafficNetworkMap 0x28 FindNetworkOccupant(x, z, mask, flag): borrowed, or null.
    virtual ITollBoothNetworkPiece* FindNetworkOccupant(int cellX, int cellZ, std::uint32_t mask, bool flag) = 0;
    virtual float TerrainAltitude(float x, float z) = 0;                           // SL::spTerrain 0x30
    // SL::spEffectsManager 0x18 CreateVisualEffect(name, out): one reference, or null.
    virtual ITollBoothEffect* CreateVisualEffect(const char* name) = 0;
    virtual cSC4LotConfiguration* GetLotConfiguration(std::uint32_t id) = 0;       // SL::spLotConfigurationManager 0x20
    virtual bool BuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) = 0;   // spBuildingDevelopmentSim 0x34
    // SL::spPropManager 0x40 CreateGenericProp(key, out) (one reference, or null) and 0x74 RemovePropA(prop->AsOccupant()).
    virtual ITollBoothProp* CreateGenericProp(const cGZPersistResourceKey& key) = 0;
    virtual void RemoveProp(ITollBoothProp* prop) = 0;
};
ITollBoothHost* TollBoothHost();
void SetTollBoothHost(ITollBoothHost* host);

class cSC4ViewInputControlTollBooth final : public cSC4ViewInputControl {
public:
    enum TollCursorState : int { kTollNotOk = 0, kTollOnPiece = 1, kTollBesidePiece = 2 };

    cSC4ViewInputControlTollBooth();                                      // @ 0x004950dc
    ~cSC4ViewInputControlTollBooth() override;                           // @ 0x007fb724 / 0x007fb792

    bool Init() override;                                                 // @ 0x004948bc
    bool Shutdown() override;                                             // @ 0x00494bf8
    bool OnMouseMove(int x, int y, std::uint32_t modifiers) override;     // @ 0x00494c4c
    bool HoverOnSimThread() override { return true; }
    bool PressOnSimThread() override { return true; }
    bool KeysOnSimThread() override { return true; }
    bool StacksOnSimThread() override { return true; }

    // @ 0x004948f4: the state, the lot configuration and the orientation of a booth at a city cell; `position` comes in
    // empty and goes out as the cell centre, moved half a cell off the piece for a booth beside it.
    void PickLotAndState(int cellX, int cellZ, TollCursorState& state, std::uint32_t& lotConfiguration,
                         std::uint32_t& orientation, float position[3]);

    int State() const { return state_; }
    std::uint32_t LotConfiguration() const { return lotConfiguration_; }
    bool HasPreviewProp() const { return prop_ != nullptr; }
    bool HasEffect() const { return effect_ != nullptr; }

private:
    ITollBoothProp* prop_ = nullptr;          // +0x28
    ITollBoothEffect* effect_ = nullptr;      // +0x2c
    int state_ = 0;                           // +0x30
    std::uint32_t lotConfiguration_ = 0;      // +0x34
};

}  // namespace sc4
