// cSC4BuildingDevelopmentSimulator — owns the catalogue of building types (profiles loaded from building
// exemplars), the developers that grow lots, and the construction resources that bound how much can be
// under construction at once. 113 functions at 0x10014bddc..0x10015392a. This port covers the catalogue
// (exemplar scan, profiles, families, names, zone capacity map), the developer / wealth type mapping,
// construction resources, growth marks, cheats and the persisted state; the growth planner
// (PlanGrowth/ExecuteGrowthPlan) remains unrecovered (nothing selects the planned mode); Grow, PlanDecline and ExecuteDeclinePlan run.
// Object layout: +0x80 tract developer map, +0xb8 developers (map type -> growth developer),
// +0xe0 construction resource counter, +0x178 stage population multiplier, +0x188 day of last successful
// build per developer type, +0x1b0 stage multiplier table, +0x1c9..0x1cd cheat bools.
#pragma once
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <unordered_set>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

#include "gz/cGZPersistResourceKey.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZString.h"
#include "sc4/RecordTape.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/GrowthItem.h"
#include "sc4/SCProperty.h"

namespace sc4 {

template <class T> class cSC4SimGrid;
class cSC4Demand;

constexpr std::uint32_t kBuildingMapInstance = 0x49d5b678;
constexpr std::uint32_t kMessageLotStateChangedForBuildings = 0xe8bda2e7;
constexpr int kCityPlanningAdvisor = 23;                       // 0x17
constexpr std::uint32_t kEventNewHighestStage = 0x4a64a9cc;

constexpr std::uint32_t kGZCLSID_cSC4BuildingDevelopmentSimulator = 0x8990be7a;
constexpr std::uint32_t kExemplarTypeBuilding = 2;
constexpr std::uint32_t kExemplarTypeFoundation = 0x11;
constexpr std::uint32_t kExemplarTypeLotRetainingWall = 0x15;
constexpr std::uint32_t kMessageBuildingTypesUpdated = 0xa783ebc8;

// building exemplar property ids
constexpr std::uint32_t kBuildingPropWealth = 0x27812832;
constexpr std::uint32_t kBuildingPropPurpose = 0x27812833;
constexpr std::uint32_t kBuildingPropCapacities = 0x27812834;
constexpr std::uint32_t kBuildingPropPartialCapacity = 0x27812836;
constexpr std::uint32_t kBuildingPropGrowthStage = 0x499afa38;
constexpr std::uint32_t kBuildingPropCost = 0x49cac341;
constexpr std::uint32_t kBuildingPropName = 0x8a416a99;
constexpr std::uint32_t kBuildingPropCustomName = 0x899afbad;
constexpr std::uint32_t kBuildingPropFamilies = 0x27812870;
constexpr std::uint32_t kBuildingPropSize = 0x27812810;
constexpr std::uint32_t kBuildingPropGroups = 0xaa1dd396;

// cISC4BuildingDevelopmentSimulator::DeveloperType values (purpose x wealth)
enum DeveloperTypeValue : std::uint32_t {
    kDevResidentialLow = 0x1010, kDevResidentialMedium = 0x1020, kDevResidentialHigh = 0x1030,
    kDevCommercialServiceLow = 0x3110, kDevCommercialServiceMedium = 0x3120, kDevCommercialServiceHigh = 0x3130,
    kDevCommercialOfficeMedium = 0x3320, kDevCommercialOfficeHigh = 0x3330,
    kDevIndustrialAgriculture = 0x4100, kDevIndustrialDirty = 0x4200, kDevIndustrialManufacturing = 0x4300,
    kDevIndustrialHighTech = 0x4400,
};

// native ("Huge Cities Run at Large-City Pace", built-in mod hugegrowth): how many times a large city's daily development a
// city gets, so that it develops per unit of area like a 256 city: its cells / 65,536 with the mod on (512: 4, 1024: 16,
// 512x256: 2), else 1; never below 1, so cities of 256 cells and less keep the original.
inline std::uint32_t HugeGrowthScale(bool modOn, int cellsX, int cellsZ) {
    if (!modOn || cellsX <= 0 || cellsZ <= 0) return 1;
    const std::uint64_t scale = std::uint64_t(cellsX) * std::uint64_t(cellsZ) / 65536u;
    return scale < 1 ? 1u : static_cast<std::uint32_t>(scale);
}

class IConstructionResources {
public:
    virtual ~IConstructionResources() = default;
    virtual float Total() const = 0;                         // vslot 0x40
    virtual float Used() const = 0;                          // vslot 0x48
    virtual void Add(float amount) = 0;                      // vslot 0x88
    virtual void Update() = 0;                               // vslot 0xf0
    // Init (vslot 0x18) and the two setters Init / DoMonthlySimulation use (cSC4Demand vslots 0x90 / 0x98).
    virtual void Init() {}
    virtual void SetTotal(float total) { (void)total; }      // vslot 0x90 SetSupplyValue
    virtual void SetUsed(float used) { (void)used; }         // vslot 0x98 SetDemandValue
    // The cSC4Demand behind the counter: the construction node the city record references (+0x8c on i386); null = none.
    virtual cSC4Demand* Demand() { return nullptr; }
};

class IBuildingPlacementServices;
class ITractDeveloperRef;
class cSC4BuildingDevelopmentSimulator;
class IBuildingDevelopmentSimHost {
public:
    virtual ~IBuildingDevelopmentSimHost() = default;
    virtual void ForEachExemplarKey(const std::function<void(const cGZPersistResourceKey&)>& fn) = 0;
    virtual cISCPropertyHolder* AcquireExemplar(const cGZPersistResourceKey& key) = 0;     // borrowed
    virtual void ReleaseExemplar(cISCPropertyHolder* holder) = 0;
    virtual std::int64_t MaintenanceCost(cISCPropertyHolder* exemplar) = 0;                // budget sim vslot 0x190
    // native: the Mods window's Cheats rows "No Water Needed" / "No Power Needed": the cheat applies while the row is on and
    // is not written into the city (HowDryIAm / FightThePower set the saved flags for good)
    virtual bool NoPlumbingNeeded() { return false; }
    virtual bool NoPowerNeeded() { return false; }
    virtual bool LoadLocalizedName(cISCPropertyHolder* exemplar, std::uint32_t property, cRZString& out) = 0;
    virtual void CityCellSize(float& x, float& z) = 0;                                      // city vslot 0x2d8/0x2e0
    // SL::spTerrain vslots 0x1c / 0x20: the city's size in cells (Init keeps it at +0x74 / +0x78); false = not known
    virtual bool CityCellCounts(int& x, int& z) { (void)x; (void)z; return false; }
    virtual void PostBuildingTypesUpdated() = 0;
    virtual std::int32_t SimulatorDay() = 0;
    // The lot configurations the zone capacity map is computed from.
    struct LotConfigurationInfo {
        std::uint32_t sizeX = 0, sizeZ = 0;
        std::vector<std::uint32_t> buildingIds;               // primary building object ids (types or families)
        float objectX = 0, objectZ = 0;                       // primary building object position
        std::uint8_t objectOrientation = 0;
        std::vector<bool> zoneCompatibility;                  // 16 zone types
    };
    virtual void LotConfigurations(std::vector<LotConfigurationInfo>& out) = 0;
    // ---- what Init / DoMessage reach (0x10014ce64, 0x10014e84c)
    // The simulator's message target (+0x10): SL::spMS2 notifications 0xe8bda2e7, 0x278e6003, 0x99ef1142, 0x99ef1143,
    // 0xb99ae81, the command server's "PlaceBuilding" (0xb99ae81, GOG Windows 0x0069d515; unregistered by Shutdown 0x0069a2e7)
    // and SL::spSimulator vslot 0x98 agents 0, 4, 6, 10 ("cSC4BuildingDevelopmentSimulator", flags 2). The host owns the
    // cIGZMessageTarget2 that forwards to DoMessage (the port's class has no COM base).
    virtual void RegisterMessageTarget(cSC4BuildingDevelopmentSimulator* simulator) { (void)simulator; }
    virtual void UnregisterMessageTarget(cSC4BuildingDevelopmentSimulator* simulator) { (void)simulator; }
    virtual IBuildingPlacementServices* PlacementServices() { return nullptr; }
    virtual IConstructionResources* CreateConstructionResources() { return nullptr; }   // new cSC4Demand, one reference
    // native: puts the game's own (wealth type, count) capacities in place of a built-in mod's where the open city keeps them
    virtual void GameCapacities(const cGZPersistResourceKey& key, std::vector<std::uint32_t>& pairs) { (void)key; (void)pairs; }
    // native: what the lots under construction will give back: all of it, and how much of that a built-in mod makes
    virtual void ConstructionModShare(float& changed, float& whole) { (void)changed; (void)whole; }
    virtual void DestroyConstructionResources(IConstructionResources* resources) { (void)resources; }   // the simulator is going: what Create made
    // SL::spDemandSim vslot 0x30 GetDemand(type, 0) -> vslot 0x40: a demand channel's supply value
    virtual float DemandChannelSupply(std::uint32_t type) { (void)type; return 0.0f; }
    virtual ITractDeveloperRef* TractDeveloper() { return nullptr; }       // SL::spTractDeveloper (+0xd0)
    virtual std::uint32_t RandomBelow(std::uint32_t range) { (void)range; return 0; }   // sRandom.RandomUint32UniformBelow
    // cSC4DynamicLimitTimer(3 ms); native: 3 ms x `scale` (HugeGrowthScale), one deadline for the day's passes
    virtual std::uint64_t BeginGrowSlice(std::uint32_t scale) { (void)scale; return 0; }
    virtual bool GrowSliceExpired(std::uint64_t slice) { (void)slice; return true; }
    // native: the "Huge Cities Run at Large-City Pace" mod's growth scale for this city (HugeGrowthScale); 1 = the original
    virtual std::uint32_t GrowthScale() { return 1; }
    // ---- DoBuildingChanged (i386 0x000f99ca) and the building map (+0x48 on i386)
    // new cSC4SimGrid<uint8_t> (one reference) + Init; null = no grid
    virtual cSC4SimGrid<std::uint8_t>* CreateByteGrid() { return nullptr; }
    // The lot of a lot-state message (its object slot, QueryInterface cISC4Lot): the building type (lot vslot 0xc0
    // GetBuildingType(false)), the cell rectangle (GetBoundingRect, x0 z0 x1 z1 inclusive) and the growth stage of its
    // configuration (GetLotConfiguration -> GetGrowthStage). False = not a lot.
    struct ChangedLot {
        std::uint32_t buildingType = 0;
        std::int32_t rect[4] = {0, 0, 0, 0};
        std::uint8_t growthStage = 0;
        // The lot has a configuration (lot vslot 0x24). The original also stops without a building (vslot 0xc0); a lot entering
        // a built state always has one there, and the port's lot copy finds its building through the occupant manager, which
        // may not hold the new building yet when the message goes out, so that test is not repeated here.
        bool hasConfiguration = false;
    };
    virtual bool MessageLot(cIGZUnknown* object, ChangedLot& out) { (void)object; (void)out; return false; }
    // SL::spCity vslot 0x144 (the advisor system) -> GetAdvisor(id) -> cISC4Advisor::PushEvent(event, subject)
    virtual void PushAdvisorEvent(int advisor, std::uint32_t event) { (void)advisor; (void)event; }
};
// cISC4BuildingDevelopmentSimulator::ConstructionProfile (the fields IsSuitableForConstruction reads) and its failure codes.
struct ConstructionProfile {
    std::uint32_t purpose = 0;               // +0x00 building purpose / zone family (7..9 skip the land value comparison)
    std::uint32_t reserved04 = 0;            // +0x04
    std::int32_t landValueClass = 0;         // +0x08 compared with the land value simulator's class at the cell
    std::uint32_t reserved0c = 0;            // +0x0c
    std::uint8_t minLandValue = 0;           // +0x10
    std::uint8_t maxLandValue = 0;           // +0x11 (both 0 = compare the class instead of the range)
    std::uint8_t reserved12[2] = {};         // +0x12
    std::uint32_t buildingType = 0;          // +0x14 building type PlopBuilding places
    std::int32_t rotation = 0;               // +0x18
    std::int32_t x = 0;                      // +0x1c
    std::int32_t z = 0;                      // +0x20
};
static_assert(offsetof(ConstructionProfile, landValueClass) == 0x08 && offsetof(ConstructionProfile, minLandValue) == 0x10 &&
              offsetof(ConstructionProfile, buildingType) == 0x14 && offsetof(ConstructionProfile, rotation) == 0x18 &&
              offsetof(ConstructionProfile, x) == 0x1c && offsetof(ConstructionProfile, z) == 0x20);
enum ReasonForFailure : std::uint32_t {
    kReasonNone = 0,              // the building does not fit the zone type at the cell
    kReasonLandValueRange = 1,    // the land value is outside [min, max]
    kReasonLandValueClass = 2,    // the land value class differs from the profile's
    kReasonNoLot = 3,             // the cell has no lot
    kReasonLotNotReady = 4,       // the lot's state (vslot 0x108) is not 1
    kReasonNoPower = 5,           // the cell has no power (and the ignore-power cheat is off)
};

// The five city services IsSuitableForConstruction asks, one original call each (this+0x48..0x60 of the simulator).
class IConstructionLot {
public:
    virtual ~IConstructionLot() = default;
    virtual std::int32_t ConstructionState() = 0;                           // lot vslot 0x108
};
class IConstructionSuitabilityHost {
public:
    virtual ~IConstructionSuitabilityHost() = default;
    virtual std::int8_t ZoneTypeAt(int x, int z) = 0;                       // SL::spZoneManager vslot 0x60
    virtual IConstructionLot* LotAt(int x, int z) = 0;                      // SL::spLotManager vslot 0x28 (x, z, 1); borrowed
    virtual std::int32_t LandValueClassAt(int x, int z) = 0;                // SL::spLandValueSim vslot 0x28
    virtual std::uint8_t LandValueAt(int x, int z) = 0;                     // SL::spLandValueSim vslot 0x30
    virtual bool HasPowerAt(int x, int z) = 0;                              // SL::spPowerSim vslot 0x98
};

// ---- placement services (the city objects the original reaches through SL:: globals and this+0x30..0xd8) --------
class IBuildingTypeFilter {                                                 // cISC4BuildingTypeFilter
public:
    virtual ~IBuildingTypeFilter() = default;
    virtual bool Accepts(std::uint32_t buildingType) = 0;                   // vslot 0x18
};
class IPlacedOccupant {                                                     // a building / foundation occupant being added
public:
    virtual ~IPlacedOccupant() = default;
    virtual cISCPropertyHolder* PropertyHolder() = 0;                       // vslot 0x18 -> vslot 0x30
};
class IPlacedFoundation : public IPlacedOccupant {                          // cISC4FoundationOccupant
public:
    virtual std::uint32_t FoundationType() = 0;                             // vslot 0x20
    virtual void SetFoundationType(std::uint32_t type) = 0;                 // vslot 0x28
    virtual void SetHeight(float height) = 0;                               // vslot 0x38
    virtual void SetSize(const float size[3]) = 0;                          // vslot 0x40
    virtual void SetStyle(int style) = 0;                                   // vslot 0x50
    virtual void SetRotation(int rotation) = 0;                             // vslot 0x60
    virtual void SetPosition(const float position[3]) = 0;                  // vslot 0x98
    virtual void ApplyExemplar(cISCPropertyHolder* exemplar) = 0;           // the 0xac2b5f7 interface, vslot 0x18
    virtual void FinishPlacement() = 0;                                     // secondary base (+8) vslot 0x18
};
class IPlacedBuilding : public IPlacedOccupant {                            // cISC4BuildingOccupant slots AddNewBuildingOccupant uses
public:
    virtual void SetBuildingType(std::uint32_t type) = 0;                   // vslot 0x28
    virtual void SetBounds(const float minimum[3], const float maximum[3]) = 0;   // vslot 0x40
    virtual void SetRotation(int rotation) = 0;                             // vslot 0x78
    virtual void FinishPlacement() = 0;                                     // vslot 0xc8
    virtual void SetPosition(const float position[3]) = 0;                  // vslot 0xe0
    virtual void GetBounds(float minimum[3], float maximum[3]) = 0;         // vslot 0xe8
};
using GrowthTract = GrowthItem;                                             // its style is the byte Grow hands on
// The tracts one developer type has tried. The set is what a save holds, in its order; the bits answer Grow's search, which
// walks past every tried tract of the list each time. A tract outside the bits (a save may name any) is asked of the set.
class TractMarks {
public:
    void insert(const std::pair<int, int>& tract) {
        cells_.insert(tract);
        if (InBits(tract.first, tract.second)) bits_.set(Bit(tract.first, tract.second));
    }
    bool contains(int x, int z) const { return InBits(x, z) ? bits_.test(Bit(x, z)) : cells_.count({x, z}) != 0; }
    void clear() { cells_.clear(); bits_.reset(); }
    std::size_t size() const { return cells_.size(); }
    std::set<std::pair<int, int>>::const_iterator begin() const { return cells_.begin(); }
    std::set<std::pair<int, int>>::const_iterator end() const { return cells_.end(); }
private:
    static constexpr int kSide = 256;   // a 1024 city in tracts of 4 cells
    static bool InBits(int x, int z) { return x >= 0 && x < kSide && z >= 0 && z < kSide; }
    static std::size_t Bit(int x, int z) { return static_cast<std::size_t>(x * kSide + z); }
    std::set<std::pair<int, int>> cells_;
    std::bitset<kSide * kSide> bits_;
};
class IGrowthDeveloperRef {                                                 // cISC4GrowthDeveloper
public:
    virtual ~IGrowthDeveloperRef() = default;
    virtual void Init(cISCPropertyHolder* properties) = 0;                  // vslot 0x18
    virtual void StartMapUpdate() {}                                        // vslot 0xd8 (DoMonthlySimulation)
    virtual bool IsMapUpdateFinished() const { return true; }              // vslot 0xe0 (DoIdle)
    // what Grow reads (0x10014fb24)
    virtual std::uint32_t SubType() const { return 0; }                    // vslot 0x30
    virtual bool ListsValid() const { return false; }                      // vslot 0x50
    virtual const std::vector<GrowthTract>& GrowthList() const {           // vslot 0x58: the developer's own list, no copy
        static const std::vector<GrowthTract> none;
        return none;
    }
    virtual float ActiveDemand() const { return 0.0f; }                    // vslot 0x90 -> demand vslot 0x60
    // what PlanDecline reads (i386 0x000f8f2a)
    virtual std::int32_t Purpose() const { return 0; }                     // vslot 0x38
    virtual std::vector<GrowthTract> DeclineList() const { return {}; }    // vslot 0x60
    // The developer object (a cSC4GrowthDeveloper, class 0x0990c138) the city record references; null = none.
    virtual cIGZUnknown* Object() const { return nullptr; }
};
// One tract of the decline plan (cSC4BuildingDevelopmentSimulator::Plan, a node of the list at this+0x110): the day it may run
// from, the tract and the developer whose decline list named it.
struct DeclineEntry {
    std::uint32_t day = 0;                                                  // +0x10 first day the entry may run
    std::int32_t a = 0, b = 0;                                              // +0x14, +0x18 the tract x, z
    IGrowthDeveloperRef* source = nullptr;                                  // +0x20 the developer (its demand decides)
    std::uint8_t flag = 0;                                                  // +0x28
};
// The GrowthProfile ExecuteDeclinePlan hands to the tract developer's Decline (developer, tract x, z, the plan's flag byte; the
// outcome list it carries stays empty).
struct TractOutcome {
    IGrowthDeveloperRef* source = nullptr;
    std::int32_t a = 0, b = 0;
    std::uint8_t flag = 0;
};
class ITractDeveloperRef {                                                  // cISC4TractDeveloper
public:
    virtual ~ITractDeveloperRef() = default;
    // vslot 0x30 cSC4TractDeveloper::Decline(GrowthProfile): abandons the tract's buildings of the developer; the capacity abandoned
    virtual int ExecuteOutcome(const TractOutcome& outcome) = 0;
    // vslot 0x28 Grow(GrowthProfile{developer, x, z, style}, outcomes, declined): > 0 when something was built
    virtual int Grow(IGrowthDeveloperRef* developer, int x, int z, std::uint8_t style) { (void)developer; (void)x; (void)z; (void)style; return 0; }
};
class IBuildingPlacementServices {
public:
    virtual ~IBuildingPlacementServices() = default;
    virtual IPlacedBuilding* CreateBuilding() = 0;                          // new cSC4BuildingOccupant, one reference held
    virtual void ReleaseBuilding(IPlacedBuilding* building) = 0;            // vslot 0x10
    virtual IPlacedFoundation* CreateFoundation() = 0;                      // new cSC4FoundationOccupant, one reference held
    virtual void ReleaseFoundation(IPlacedFoundation* foundation) = 0;
    virtual float FoundationSurfaceHeight(const int cells[4], int which) = 0;   // this+0xd8 vslot 0x80(cells, which, 1)
    virtual void LoadBuildingProperties(IPlacedBuilding& building, std::uint32_t type) = 0;
    virtual IGrowthDeveloperRef* CreateGrowthDeveloper() = 0;               // new cSC4GrowthDeveloper (reference-initialised)
    // a developer the city file's record holds (a cSC4GrowthDeveloper the load made); null when the object is not one
    virtual IGrowthDeveloperRef* AdoptGrowthDeveloper(cIGZUnknown*) { return nullptr; }
    // Shutdown (Windows 0x0069a210) lets every developer of the map go: the developer's Shutdown (vslot 0x10), then its Release.
    virtual void ReleaseGrowthDeveloper(IGrowthDeveloperRef*) {}
    virtual float SurfaceHeightForFootprint(const float rect[4]) = 0;       // the lot developer (i386 +0x88) vslot 0x44(rect, 0, 1)
    virtual void CellToPosition(int x, int z, float& px, float& pz) = 0;    // city (this+0x30) vslot 0x308
    virtual void PositionToCell(float x, float z, int& cx, int& cz) = 0;    // city vslot 0x2f8
    virtual float TerrainHeight(float x, float z) = 0;                      // this+0x68 vslot 0x60
    virtual bool OccupantAtCell(int cx, int cz, std::uint32_t kindMask) = 0;   // occupant manager (this+0x38) vslot 0x100
    virtual bool AddOccupant(IPlacedOccupant* occupant, bool flag) = 0;     // occupant manager vslot 0xa0
    virtual bool RemoveOccupant(IPlacedOccupant* occupant, bool a, bool b) = 0;   // occupant manager vslot 0xa8
};

IBuildingDevelopmentSimHost* BuildingDevelopmentSimHost();
void SetBuildingDevelopmentSimHost(IBuildingDevelopmentSimHost* host);

// ---- what DoTerrainChanged reaches (Mac i386 0x000f77e8) ----------------------------------------------------------------
// A lot under ground that moved (cISC4Lot vslots 0x38, 0x3c, 0x4c, 0x9c).
class ITerrainChangedLot {
public:
    virtual ~ITerrainChangedLot() = default;
    virtual void GetBoundingRect(std::int32_t rect[4]) = 0;
    virtual void GetCenter(float xyz[3]) = 0;                               // the height is the one the lot was built at
    virtual float GetSlopeAtTimeOfConstruction() = 0;
    virtual bool IsInDemolishableState() = 0;
};
class ITerrainChangedHost {
public:
    virtual ~ITerrainChangedHost() = default;
    // the lot manager (+0x2c) vslot 0x1c GetLotsInCellRect(list, x0, z0, x1, z1, false); the lots stay valid until LotsDone
    virtual void LotsInCellRect(const std::int32_t rect[4], std::vector<ITerrainChangedLot*>& out) = 0;
    virtual void LotsDone() = 0;
    virtual float TerrainAltitude(float x, float z) = 0;                    // the terrain (+0x38) vslot 0x30
    virtual float LotSlope(ITerrainChangedLot* lot) = 0;                    // the lot developer (+0x88) vslot 0x78 (lot, false)
    virtual float CellWidthX() = 0;                                         // the city (+0x1c) vslot 0x16c
    virtual void UpdateLotElements(ITerrainChangedLot* lot, std::uint32_t reason) = 0;   // the lot developer vslot 0x94
    // the zone manager (+0x28) vslot 0x2c PlaceZone(the rect's cells, zone 0, true, mayorPays, false, true, true, null, null, null)
    virtual void ClearZone(const std::int32_t rect[4], bool mayorPays) = 0;
    // SL::spDemolition vslot 0x1c DemolishLots(true, lots, privilege 0, flags 1, true, null, &cost, null): what it cost
    virtual std::int64_t DemolishLots(const std::vector<ITerrainChangedLot*>& lots) = 0;
    virtual void ChargeFunds(std::int64_t cost) = 0;                        // SL::spBudgetSim: the total funds less the cost
};
ITerrainChangedHost* TerrainChangedHost();
void SetTerrainChangedHost(ITerrainChangedHost* host);
constexpr float kTerrainChangedMaxSink = -1.0f;            // 0x00a706e8: the ground may fall this far under a lot's center
constexpr float kTerrainChangedMaxRise = 2.0f;             // 0x00a7072c: ... and rise this far
constexpr float kTerrainChangedMaxSteepening = 0.0872665f; // 0x00a70880: 5 degrees more slope than the lot was built on
constexpr std::uint32_t kMessageTerrainChanged = 0x278e6003;   // data1 = x0 << 16 | x1, data2 = z0 << 16 | z1, data4 = the reason

class cSC4BuildingDevelopmentSimulator {
public:
    cSC4BuildingDevelopmentSimulator() = default;
    ~cSC4BuildingDevelopmentSimulator();   // gives the host-made construction resources back

    std::uint32_t AddRef() { return ++refCount_; }
    std::uint32_t Release();
    bool QueryInterface(std::uint32_t iid, void** out);
    bool Init();
    bool Shutdown();
    std::uint32_t GetGZCLSID() const { return kGZCLSID_cSC4BuildingDevelopmentSimulator; }

    // ---- the simulation (0x10014e84c..0x10014f222)
    bool DoMessage(cIGZMessage2* message);                                  // @ 0x10014e84c
    void DoIdle();                                                          // @ 0x10014ecba
    // The ground moved under the cells of `rect` (x0, z0, x1, z1): for reasons 1..3 a lot whose ground left it (or
    // steepened too much) is demolished (its zone is cleared when it holds nothing to demolish) and the others are refitted;
    // reasons 1 and 2 charge the mayor. Any other reason only refits.
    void DoTerrainChanged(const std::int32_t rect[4], std::uint32_t reason);   // @ i386 0x000f77e8
    void DoDailySimulation();                                               // @ 0x10014edcc
    void DoMonthlySimulation();                                             // @ 0x10014ee44
    void ReadSimulatorTunableValues();                                      // @ 0x10014d71e
    static void InitDynamicDataFromExemplar(const cGZPersistResourceKey& key, void* context);   // @ 0x10014d666
    void Grow();                                                            // @ 0x10014fb24
    void PlanDecline();                                                     // @ 0x10015060c (Mac i386 0x000f8f2a)
    int GrowthStage() const { return stage_; }

    // type / wealth mapping
    static std::uint32_t GetDeveloperType_Static(std::uint32_t purpose, std::int32_t wealth);
    static std::uint32_t GetWealth_Static(std::uint32_t developerType);
    std::uint32_t GetDeveloperType(std::uint32_t purpose, std::int32_t wealth) const { return GetDeveloperType_Static(purpose, wealth); }
    std::uint32_t GetWealth(std::uint32_t developerType) const { return GetWealth_Static(developerType); }
    std::uint8_t GetBuildingMapKey(std::uint32_t purpose, std::uint32_t wealth) const {
        return static_cast<std::uint8_t>(wealth + 1 + purpose * 4);
    }
    std::uint8_t GetBuildingMapKey(std::uint32_t buildingType) const;
    static void SetBuildingCategoryFlags(BuildingProfile& profile, const cISCPropertyHolder& exemplar);

    // catalogue
    static void InitStaticDataFromExemplar(const cGZPersistResourceKey& key, void* context);   // @ 0x10014c46a
    static void PostBuildingTypesUpdatedMessage();                                           // @ 0x10014c534
    static bool StaticInit();
    static bool StaticShutdown();
    static bool AddBuildingData(const cGZPersistResourceKey& key);
    static bool AddFoundationData(const cGZPersistResourceKey& key);
    static bool AddLotRetainingWallData(const cGZPersistResourceKey& key);
    static void LoadBuildingProperties(cISCPropertyHolder& exemplar, std::uint32_t type, bool firstLoad);
    static void CalculateMaxCapacity();
    static void ReloadCapacities();   // native: every profile and the zone capacities again, after GameCapacities' answer changed
    void GetAllBuildingTypes(std::vector<std::uint32_t>& out) const;
    void GetAllBuildingFamilyTypes(std::vector<std::uint32_t>& out) const;
    bool GetBuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) const;
    bool IsBuildingTypeValid(std::uint32_t type) const;
    bool IsBuildingFamilyTypeValid(std::uint32_t type) const;
    int GetBuildingTypesByFamily(std::vector<std::uint32_t>& out, std::uint32_t family) const;
    bool IsBuildingInFamily(std::uint32_t type, std::uint32_t family) const;
    void GetAllFoundationTypes(std::vector<std::uint32_t>& out) const;
    bool GetFoundationKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) const;
    void GetAllLotRetainingWallTypes(std::vector<std::uint32_t>& out) const;
    bool GetLotRetainingWallKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) const;
    BuildingProfile& GetBuildingProfile(std::uint32_t type) const;
    const BuildingProfile* GetBuildingProfilePtr(std::uint32_t type) const;
    cRZString& GetBuildingName(std::uint32_t type) const;
    cRZString& GetExemplarName(std::uint32_t type) const;
    float GetMaxCapacity(int zoneType, std::uint32_t purpose, std::uint32_t wealth) const;   // @ 0x1001533ee: returns a float (the stored value truncated to int, then converted back)
    // vslot 0x160 GetSpecialBuildings: the civic occupants (+0x88) the growth developers' landmark pass walks
    const std::list<cIGZUnknown*>& GetSpecialBuildings() const { return civicOccupants_; }

    // placement
    void SetPlacementServices(IBuildingPlacementServices* services) { placement_ = services; }
    void SetCityCells(int x, int z) { cityCellsX_ = x; cityCellsZ_ = z; }                       // +0x74, +0x78
    bool LocationIsOKForNewBuilding(std::uint32_t type, float x, float z);                     // @ 0x100150c2a (vslot 0x28)
    bool AddNewBuildingOccupant(IPlacedBuilding* building);                                     // @ 0x100150d3e (vslot 0x30)
    IPlacedBuilding* AddNewBuildingOccupant(std::uint32_t type, float* position, int rotation); // @ 0x100150d7a (vslot 0x38)
    void AddNewBuildingOccupant(std::uint32_t type, int x, int z, int rotation);                // @ 0x100151146 (vslot 0x40)
    void PlopBuilding(const ConstructionProfile& profile);                                      // @ 0x100150c0c (vslot 0x178)
    void GetStandardCityCellArea(const float rect[4], int out[4]) const;                        // @ 0x100150cc6
    bool AddNewFoundationOccupant(IPlacedOccupant* foundation);
    bool AddNewFoundationOccupant(std::uint32_t type, int style, float* position, float width, float depth,
                                  int rotation, float baseHeight);                              // @ 0x100151d84 (vslot 0xb8)
    bool LoadFoundationProperties(IPlacedFoundation* foundation, std::uint32_t type);           // @ 0x100151fc4 (vslot 0xd0)                                 // @ 0x100151d48 (vslot 0xb0)
    void DemolishFoundationOccupant(IPlacedOccupant* foundation, std::uint32_t reason);        // @ 0x1001522ce (vslot 0xc0)
    std::int64_t GetCostOfOccupantDemolition(IPlacedBuilding* building, std::uint32_t) const;   // @ 0x1001511da (vslot 0x48)
    std::int64_t GetCostOfOccupantDemolition(IPlacedFoundation*, std::uint32_t) const { return 0; }   // @ 0x100152302 (vslot 0xc8)
    int GetBuildingTypesByFilter(std::unordered_set<std::uint32_t>& out, IBuildingTypeFilter* filter) const;   // @ 0x1001513ca

    // developers
    void CreateDeveloper(cISCPropertyHolder* properties);                                       // @ 0x10014e664
    IGrowthDeveloperRef* GetDeveloper(std::uint32_t developerType) const;                       // @ 0x10015359a (vslot 0x108)
    IGrowthDeveloperRef* GetDeveloper(std::uint32_t purpose, std::int32_t wealth) const;        // @ 0x100153572 (vslot 0x100)
    const std::map<std::uint32_t, IGrowthDeveloperRef*>& GetDevelopers() const { return developers_; }   // +0xb8
    std::uint32_t GrowthScale() const { return growthScale_; }
    void SetDeveloperForTest(std::uint32_t type, IGrowthDeveloperRef* developer) {
        if (developer) developers_[type] = developer; else developers_.erase(type);
    }
    ITractDeveloperRef* GetTractDeveloper() const { return tractDeveloper_; }                   // +0xd0
    void SetTractDeveloper(ITractDeveloperRef* developer) { tractDeveloper_ = developer; }
    // the building map: per city cell, GetBuildingMapKey of the building standing there (0 = none); i386 +0x48
    cSC4SimGrid<std::uint8_t>* GetBuildingMap() const { return buildingMap_; }
    void SetBuildingMap(cSC4SimGrid<std::uint8_t>* map);                                        // takes a reference
    // the highest growth stage seen per developer type (i386 +0x54, saved with the city)
    const std::map<std::uint32_t, std::uint8_t>& StagesReached() const { return stagesReached_; }
    void DoBuildingChanged(const IBuildingDevelopmentSimHost::ChangedLot& lot, std::int32_t wealth, bool added);   // i386 0x000f99ca
    void AddDeclineEntry(const DeclineEntry& entry) { declinePlan_.push_back(entry); }          // list at +0x110
    bool ExecuteDeclinePlan();   // @ 0x10015001a; native: true when it stopped on a success, false when nothing due is left
    const std::list<DeclineEntry>& DeclinePlan() const { return declinePlan_; }

    // construction resources (the counter object is owned by the city)
    void SetConstructionResources(IConstructionResources* resources) { resources_ = resources; resourcesFromHost_ = false; }
    std::uint16_t GetFreeConstructionResources() const;
    std::uint16_t GetTotalConstructionResources() const;
    bool ClaimConstructionResources(std::uint16_t amount);
    void ReleaseConstructionResources(std::uint16_t amount);
    void AddConstructionModShare();   // native: once, after a load
    float GetStagePopulationMultiplier(int stage) const { return stageMultipliers_[stage]; }
    int StagePopulationMultiplierCount() const { return static_cast<int>(stageMultipliers_.size()); }
    void SetStagePopulationMultipliers(const std::vector<float>& values) { stageMultipliers_ = values; }
    std::int32_t GetDayOfLastSuccessfulBuild(std::int32_t developerType) const;
    void NoteSuccessfulBuild(std::int32_t developerType, std::int32_t day) { lastBuildDay_[developerType] = day; }

    // growth marks
    void MarkTract(std::uint32_t developerType, int x, int z) { growthMarks_[developerType].insert({x, z}); }
    bool IsTractUnmarked(std::uint32_t developerType, int x, int z) const;
    void ClearGrowthMarks() { growthMarks_.clear(); }

    // growth predicates
    static bool GrowthStageFitsInZone(int stage, std::uint32_t zoneType);                        // @ 0x100150a4c
    static bool BuildingFitsInZone(std::uint32_t buildingPurpose, std::uint32_t zoneType);       // @ 0x100150a86
    void SetSuitabilityHost(IConstructionSuitabilityHost* host) { suitability_ = host; }          // +0x48..0x60 services
    bool IsSuitableForConstruction(const ConstructionProfile& profile, ReasonForFailure& reason) const;   // @ 0x100150b0c (vslot 0x170)

    // cheats
    bool CheatIgnorePlumbing() const;   // the saved cheat flag, or the native Cheats row
    bool CheatIgnorePower() const;
    bool CheatIgnoreCaps() const { return cheatCaps_; }
    bool CheatDebugGrowth() const { return cheatDebug_; }
    bool CheatCoffeeBar() const { return cheatCoffee_; }
    void SetCheats(bool plumbing, bool power, bool caps) { cheatPlumbing_ = plumbing; cheatPower_ = power; cheatCaps_ = caps; }

    // persisted state: version 4 -- growth marks, last-build days, cheats (the developer objects are
    // serialized by the growth developer classes through the host)
    bool Write(cIGZOStream& stream) const;
    bool Read(cIGZIStream& stream);
    bool ReadCityRecord(cIGZIStream& stream);   // @ 0x10014e064
    bool WriteFreshCityRecord(cIGZOStream& stream) const;   // i386 0x000f7e0c for a city that did not come from a file

private:
    void WriteConstructionNode(cIGZOStream& stream) const;  // the record's +0xe0 reference (0x10014dd6a)
    bool AdoptLoadedConstructionNode();                     // Init: the read node becomes the counter's state

    std::uint32_t refCount_ = 0;
    bool initialized_ = false;
    IConstructionResources* resources_ = nullptr;                              // +0xe0
    bool resourcesFromHost_ = false;   // port: resources_ came from the host's CreateConstructionResources (given back at destruction)
    IBuildingPlacementServices* placement_ = nullptr;
    int cityCellsX_ = 0, cityCellsZ_ = 0;                                       // +0x74, +0x78
    std::map<std::uint32_t, IGrowthDeveloperRef*> developers_;                  // +0xb8
    std::vector<std::pair<std::uint32_t, cIGZUnknown*>> loadedDevelopers_;     // the record's developers by key until Init adopts them (the tape holds them)
    ITractDeveloperRef* tractDeveloper_ = nullptr;                              // +0xd0
    cSC4SimGrid<std::uint8_t>* buildingMap_ = nullptr;                          // +0x80 (i386 +0x48), one reference
    std::map<std::uint32_t, std::uint8_t> stagesReached_;                       // i386 +0x54
    std::list<DeclineEntry> declinePlan_;                                       // +0x110
    IConstructionSuitabilityHost* suitability_ = nullptr;                      // +0x48..0x60 (zone, lot, land value, power)
    std::vector<float> stageMultipliers_ = std::vector<float>(8, 1.0f);        // +0x1b0
    std::map<std::int32_t, std::int32_t> lastBuildDay_;                         // +0x180
    std::map<std::uint32_t, TractMarks> growthMarks_;                          // mGrowthMarks
    // the city-file record's tables the port does not model (kept as read, saved back around the growth marks)
    bool fromCityFile_ = false;
    bool loadedFromSave_ = false;       // a Read took place: Init keeps the highest-stage map (spec 1.3 step 4)
    cRecordTape fileHead_, fileTail_;   // around the live civic list and growth marks
    cRetainedReference loadedNode_;     // the city record's construction node (+0xe0), adopted by Init; null = none
    bool cheatPlumbing_ = false, cheatPower_ = false, cheatCaps_ = false;       // +0x1c9..0x1cb
    bool cheatDebug_ = false, cheatCoffee_ = false;                             // +0x1cc, +0x1cd
    bool plannedGrowth_ = false;                                                // +0x1c8 (never set: Grow, not PlanGrowth)
    int stage_ = 0;                                                             // +0xe8 the idle stage machine
    std::uint32_t idleCursor_ = 0;                                              // +0xf0 the developer DoIdle waits on (its type)
    bool idleCursorValid_ = false;
    bool GrowPass(bool first, std::uint64_t& slice);                            // native: one of Grow's k passes
    std::uint32_t minResources_ = 100, maxResources_ = 2000;                    // +0x19c, +0x1a0
    float resourcesPerDemand_ = 0.5f;                                           // +0x1a4
    std::uint32_t developerWeightBonus_ = 10;                                   // +0x1a8
    std::uint32_t growthScale_ = 1;     // native: the host's GrowthScale, taken by Init and kept until the next city
    std::list<cIGZUnknown*> civicOccupants_;                                    // +0x88 (families 0x150a / 0x150b; one reference each)
    bool messageTargetRegistered_ = false;
};

}  // namespace sc4
