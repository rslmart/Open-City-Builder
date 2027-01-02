// cSC4ViewInputControlQuery — the query / lot-inspection input tool of the 3D view (222 symbols,
// 0x1002c1dca..0x1002dc5a2, class id 0xc6bb8345 on the primary interface and 0x452294aa message target on the
// sub-object). The user hovers a cell or an occupant, the tool keeps the hovered occupant highlighted, gathers the
// text the tip shows and, on a left click, opens the query dialog (a script window) or the neighbour-connection
// dialog. Two flavours share the class (EQueryType): kQueryBuilding (0) inspects buildings, kQueryNetwork (1)
// inspects network pieces and draws their routes into a cSC4PathView.
//
// Object layout of the original (the offsets this port documents in its fields):
//   +0x00 cSC4ViewInputControl vptr            +0x40 message-target (cIGZMessageTarget2) vptr
//   +0x48 hovered occupant (cISC4Occupant*, referenced)   +0x50 SC4Rect<int> city-cell rect of the pick
//   +0x60 previous highlight value                        +0x68 callout box (cISC4WinCalloutBox*)
//   +0x70 / +0x78 minimised / expanded legend windows (network mode)
//   +0x80 cRZCallbackTimer (0x38 bytes; the "mouse tip" timer)
//   +0xb8 tip enabled   +0xbc/+0xc0/+0xc4 last pick position (x, y, z)   +0xc8 hover valid   +0xc9 mouse down
//   +0xcc EQueryType   +0xd0 tip timer period   +0xd4 show coordinates   +0xd8 = 3 (written, never read)
//   +0xe0 cSC4PathView* (network mode)
// Class statics: the query dialog window / its enum callback, and the three tip strings gsQueryString(1..3).
//
// Everything the class needs from an unrecovered neighbour goes through the seams below. Slot numbers are the
// original vtable offsets; where the original reached a global (SL::spPowerSim, ...) the comment names it.
//
// PARTIAL (see notes/ledger_pending/cSC4ViewInputControlQuery.txt): the row handlers for the simulators that are not recovered yet (the RCI building rows and the air and water pollution volumes) are declared but not
// implemented. The fire, police/jail, park/occupant-cost and neighbour-connection rows — everything whose simulator
// (cSC4FireProtectionSimulator, cSC4PoliceSimulator, cSC4BudgetSimulator, cSC4NeighborsSimulator) is recovered — are
// ported, as are the school, hospital, library, landfill, incinerator, recycling, waste-to-energy, power plant, water building, landmark and transit station rows, the airport and seaport rows (usage, capacity, traffic meter, maintenance), the dialog enumeration callbacks (EnumFunc*) and the recovered control-id -> row handler table.
#pragma once
#include <atomic>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <vector>

#include "gz/WinInterfaces.h"
#include "gz/WinProc.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZCallbackTimer.h"
#include "sc4/WinProcs.h"
#include "rz/cRZString.h"
#include "sc4/ISC4WinCalloutBox.h"
#include "sc4/Occupant.h"
#include "sc4/ViewInputControl.h"
#include "sc4/cSC4ResponseCurve.h"

namespace gz { class cIGZWinBMP; }

namespace sc4 {
struct cSC4TripData;   // sc4/Lot.h
struct TractGrowthAttemptRecord;   // sc4/TractDeveloper.h
struct TractGrowthRecord;
class cISC4BuildingOccupant;   // sc4/BuildingOccupant.h
class cISC4MySim;              // sc4/MySim.h
class cISC4PathInfo;           // sc4/PathInfo.h

constexpr std::uint32_t kGZIID_cSC4ViewInputControlQuery = 0x452294aa;   // cIGZMessageTarget2 sub-object

// --- the query tool's seams ---------------------------------------------------------------------------------

// cISC4View3DWin as the query tool uses it. The two slots the base tool already uses (EndInput 0xd0, TopControl
// 0xc0) come from IViewInputView.
class IQueryView : public IViewInputView {
public:
    virtual cIGZWin* ViewWindow() = 0;                                                    // vslot 0x18
    virtual bool PickTerrain(int x, int y, float out[3], bool flag) = 0;                  // 0x120
    virtual bool ShowCoordinates() = 0;                                                   // 0x138
    virtual void ToolsPointer(int& x, int& y) { x = y = 0; }                              // port: cSC4View3DWin::ToolsPointer
    // 0x140: SetTip(id, 0, title, text, 0)
    virtual void SetTip(std::uint32_t id, int unused, const cIGZString* title, const cIGZString* text, int flags) = 0;
    virtual void ClearTip(std::uint32_t id) = 0;                                          // 0x148
    // 0x188 (i386 0xc4): the view's cSC4CoverageRadiusEffectHelper: RecalcCoverage, its categories (+0x14) and SetCategories,
    // and GetCategoriesForOccupant. A view without one draws no rings.
    virtual void RecalcCoverage() = 0;
    virtual std::uint32_t CoverageCategories() { return 0; }
    virtual void SetCoverageCategories(std::uint32_t categories) { (void)categories; }
    virtual std::uint32_t CoverageCategoriesForOccupant(cISC4Occupant* occupant) { (void)occupant; return 0; }
};

// cSC4OccupantFilter: the picking filter. The original builds one per query (a cSC4OccupantFilter subclass with the
// right virtual IsValid), hands it to the renderer and releases it afterwards.
class IOccupantFilter : public cIGZUnknown {
public:
    virtual bool IsValid(const cISC4Occupant* occupant) = 0;
};

// The renderer's pick result: the original keeps the returned object alive, asks it for the picked object
// (vslot 0x18) and queries that for the interface it wants.
class IPickResult : public cIGZUnknown {
public:
    virtual cIGZUnknown* GetObject() = 0;                                                 // vslot 0x18
};

// SL::spRenderer
class IQueryRenderer {
public:
    virtual ~IQueryRenderer() = default;
    // cSC4OccupantFilter subclass: 0 traffic query, 1 hover queriable, 2 automaton, 3 stoplight prop, 4 queriable
    virtual IOccupantFilter* CreateFilter(int kind) = 0;
    virtual IPickResult* Pick(int x, int y, IOccupantFilter* filter) = 0;                 // vslot 0x200
    virtual void AddLayer(cIGZUnknown* layer) = 0;                                        // vslot 0x100
    virtual void RemoveLayer(cIGZUnknown* layer) = 0;                                     // vslot 0x108
};

// cSC4PathView (app/NativePathView.cpp; Mac i386 0x0051b1f0..0x0051c0ba, OpenSC4 overlay-views.md §1).
class IQueryPathView : public cIGZUnknown {
public:
    virtual void ClearPaths() = 0;
    virtual bool ShutdownView() = 0;
    virtual void SetThickness(float thickness) = 0;
    // A new path (the packed vertex colour, its priority, flags: 1 arrowhead at the start, 2 at the end), selected for AddPathVertex.
    virtual void NewPath(std::uint32_t color, float priority, std::uint32_t flags) = 0;
    virtual void AddPathVertex(const float* xyz) = 0;
    // SetPathTexture (i386 0x0051b25c): the selected path's texture (the texture binding factory's instance) and its repeat.
    virtual void SetPathTexture(std::uint32_t instance, float repeat) { (void)instance; (void)repeat; }
};

// SL::spCity
class IQueryCity {
public:
    virtual ~IQueryCity() = default;
    // 0x2f8: terrain position -> city cell (the original: (float x, float z, this, int* cellX, int* cellZ)).
    virtual void PositionToCell(float x, float z, int& cellX, int& cellZ) = 0;
    virtual int CellCountX() = 0;                              // vslot 0x2e8
    virtual int CellCountZ() = 0;                              // vslot 0x2f0
    virtual void FollowAutomaton(cIGZUnknown* automaton) = 0;   // 0x158 -> automaton manager vslot 0x110
    virtual void SelectStoplightProp(cIGZUnknown* prop) = 0;    // 0x140 -> prop manager vslot 0x128
};

// cISC4Lot as the query reads it.
class IQueryLot : public cIGZUnknown {
public:
    virtual void GetOccupants(std::vector<cISC4Occupant*>& out) = 0;                  // vslot 0x188
    virtual void GetCellRect(SC4CellRect& rect) = 0;                                  // 0x70
    virtual int GetState() = 0;                                                       // 0x108 (4 = abandoned)
    virtual bool IsHistorical() = 0;                                                  // 0x158
    virtual void SetHistorical(bool on) = 0;                                          // 0x160
    virtual int GetAbandonReason() = 0;                                               // 0x168 (1..6)
    // The RCI rows (defaults answer "nothing"):
    virtual int GetOccupantWealth() { return 0; }                                     // 0x148
    virtual std::uint32_t GetBuildingType(bool flag) { (void)flag; return 0; }        // 0x170
    virtual std::uint16_t GetCapacity(int wealth) { (void)wealth; return 0; }         // 0x190
    virtual float GetOccupancy() { return 0.0f; }                                     // 0x1e8
    virtual void GetCenter(float* xyz) { xyz[0] = xyz[1] = xyz[2] = 0.0f; }           // 0x78
    virtual bool GetNeedsPower() { return false; }                                    // 0x208
    virtual bool GetHasPower() { return false; }                                      // 0x210
    virtual cISCPropertyHolder* AsPropertyHolder() { return nullptr; }                // 0x18
    // vslot 0xc0 GetBuilding, then the building's AsOccupant (vslot 0xc): the lot's building occupant (borrowed), or null.
    virtual cISC4Occupant* GetBuildingOccupant() { return nullptr; }
};

// The growth developer the rating rows read (cSC4GrowthDeveloper, recovered): the rating thresholds (vslot 0xf0 with a kind
// 0..6) and the response curves it keeps (+0x88[0..3] pollution, +0xd0 school, +0xd8 hospital, +0xe0 crime, +0xe8 trip length,
// +0xf0 traffic); a missing curve is null.
class IQueryGrowthDeveloper {
public:
    virtual ~IQueryGrowthDeveloper() = default;
    virtual void GetRatingThresholds(int kind, int& low, int& high) = 0;
    virtual const cSC4ResponseCurve* PollutionCurve(int index) = 0;
    virtual const cSC4ResponseCurve* SchoolCurve() = 0;
    virtual const cSC4ResponseCurve* HospitalCurve() = 0;
    virtual const cSC4ResponseCurve* CrimeCurve() = 0;
    virtual const cSC4ResponseCurve* TripLengthCurve() = 0;
    virtual const cSC4ResponseCurve* TrafficCurve() = 0;
};

// SL::spAuraSim: the per-cell aura value (a signed byte) the mayor rating averages over a lot.
class IQueryAuraSim {
public:
    virtual ~IQueryAuraSim() = default;
    virtual std::int8_t GetAura(int cellX, int cellZ) = 0;   // vslot 0x28
    virtual std::int8_t GetMayorRating() { return 0; }       // vslot 0x40 (the goofy stat rows feed it to a curve)
};
// cISC4NetworkOccupant (iid 0xa821ef94) as the network tip reads it: vslot 0xb0 IsOfType(network type).
class IQueryNetworkOccupant : public cIGZUnknown {
public:
    virtual bool IsOfType(std::uint32_t networkType) const = 0;
    // vslot 0x178 (i386 0xbc) ConnectsToNeighbor(edge 0 west / 1 north / 2 east / 3 south, network type): the debug dump's edges
    virtual bool ConnectsToNeighbor(int edge, std::uint32_t networkType) const { (void)edge; (void)networkType; return false; }
};

// SL::spLandValueSim vslot 0x28 GetLandValueType(x, z): 0..3.
class IQueryLandValueSim {
public:
    virtual ~IQueryLandValueSim() = default;
    virtual int GetLandValueType(int cellX, int cellZ) { (void)cellX; (void)cellZ; return 0; }
};

// SL::spLotManager
class IQueryLotManager {
public:
    virtual ~IQueryLotManager() = default;
    virtual IQueryLot* GetLotForOccupant(cISC4Occupant* occupant) = 0;   // vslot 0x70
    virtual IQueryLot* GetLotAtCell(int cellX, int cellZ, int unused) = 0;   // vslot 0x28
    // SL::spOccupantManager vslot 0xa0 GetOccupantsByStandardCityCells(list, min, max, no filter, all types): one reference
    // each, which the caller releases (vslot 0xc0 ReleaseOccupants).
    virtual void GetOccupantsInCellRect(const SC4CellRect& rect, std::vector<cISC4Occupant*>& out) { (void)rect; out.clear(); }
};

// SL::spPowerSim / SL::spPlumbingSim booleans used by the "is powered" / "is watered" rows.
class IQueryPowerSim {
public:
    virtual ~IQueryPowerSim() = default;
    virtual bool IsPowered(cISC4Occupant* occupant) = 0;   // vslot 0xf8
    // The power plant rows (cSC4PowerSimulator, recovered). Defaults answer "nothing" so a host only overrides what it has.
    virtual void GetOccupantPowerProduced(cISC4Occupant*, std::uint32_t& capacity, std::uint32_t& used) { capacity = used = 0; }   // 0x108
    virtual void GetOccupantMaxPowerProduced(cISC4Occupant*, std::uint32_t& out) { out = 0; }                                   // 0x110
    virtual float GetCurrentPlantEfficiencyPercent(cISC4Occupant*) { return 0.0f; }                                              // 0x168
    virtual float GetCurrentPlantConditionPercent(cISC4Occupant*) { return 0.0f; }                                               // 0x170
    virtual bool GetMonthlyPowerGenerationCost(cISC4Occupant*, std::int64_t&) { return false; }                                  // 0x188
    virtual bool GetPowerPlantFundingPercentage(cISC4Occupant*, float&) { return false; }                                        // 0x190
    virtual void SetPowerPlantFundingPercentage(cISC4Occupant*, float) {}                                                        // 0x198
};

// SL::spPollutionSim (cSC4PollutionSimulator, recovered): garbage, recycling and incinerator figures.
class IQueryPollutionSim {
public:
    virtual ~IQueryPollutionSim() = default;
    virtual std::int64_t GarbageProducedPrevMonth() { return 0; }        // 0x118
    virtual std::int64_t GarbageRecycledPrevMonth() { return 0; }        // 0x130
    virtual std::int64_t GarbageLandfilledPrevMonth() { return 0; }      // 0x148
    virtual int RecyclingCenterCount() { return 0; }                     // 0x160
    virtual float GarbageScalingFactor() { return 0.0f; }                // 0x180
    virtual void RecyclingCenterMaxCapacity(cISC4Occupant*, float& out) { out = 0.0f; }      // 0x1b0
    virtual void RecyclingCenterCurrentCapacity(cISC4Occupant*, float& out) { out = 0.0f; }  // 0x1b8
    virtual bool CurrentOccupantEfficiency(cISC4Occupant*, float& out) { out = 0.0f; return false; }   // 0x1c8
    virtual void IncineratorUsedCapacity(cISC4Occupant*, std::uint32_t& out) { out = 0; }          // 0x1d0
    virtual void WasteToEnergyUsedCapacity(cISC4Occupant*, std::uint32_t& out) { out = 0; }        // 0x1d8
    virtual void IncineratorCurrentCapacity(cISC4Occupant*, std::uint32_t& out) { out = 0; }       // 0x1e0
};

// SL::spLandfillDeveloper (also SL::spCity slot 0x270).
class IQueryLandfillDeveloper {
public:
    virtual ~IQueryLandfillDeveloper() = default;
    virtual void GetLandfillUsage(std::uint32_t& usage, std::uint32_t& capacity) { usage = capacity = 0; }   // 0x50
    virtual std::int64_t GetCurrentBudget() { return 0; }                                                    // 0x40
};
class IQueryPlumbingSim {
public:
    virtual ~IQueryPlumbingSim() = default;
    virtual bool IsWatered(cISC4Occupant* occupant) = 0;   // vslot 0x48
    virtual int GetNumPipes() { return 0; }                // vslot 0x90
    virtual int GetNumDistressedPipes() { return 0; }      // vslot 0x98
    // The water building rows (cSC4PlumbingSimulator, recovered). Defaults answer "no data".
    // vslot 0xc0 GetWaterProducerInfo(occupant, current, maximum, efficiency, pumpWorking, used): a null out is skipped.
    virtual bool GetWaterProducerInfo(cISC4Occupant*, std::uint32_t* current, std::uint32_t* maximum, float* efficiency, bool* pumpWorking,
                                      std::uint32_t* used) { (void)current; (void)maximum; (void)efficiency; (void)pumpWorking; (void)used; return false; }
    virtual bool GetWaterProducerConditionPercent(cISC4Occupant*, float&) { return false; }       // vslot 0xc8
    virtual bool GetOccupantMonthlyUpkeepCost(cISC4Occupant*, std::int64_t&) { return false; }    // vslot 0xd0
};

// SL::spSimulator (the frame counter that gates the periodic dialog refresh) and SL::spResidentialSim.
class IQuerySimulator {
public:
    virtual ~IQuerySimulator() = default;
    virtual std::uint32_t FrameCount() = 0;                                     // 0x30 -> simulator vslot 0xd0
};
// What GetSchoolQueryData / GetHospitalQueryData (vslots 0xd0 / 0xd8) fill in for one school or hospital. The original record is a
// 0x50-byte tQueryData that starts with the building name; the rows only read these fields.
struct QueryEducationRecord {
    std::uint32_t count = 0;        // +0x38 students / patients / books borrowed
    float grade = 0.0f;             // +0x3c the meter value
    float staffFunding = 0.0f;      // +0x40 fraction
    std::int32_t staffCost = 0;     // +0x44 monthly cost at full funding
    float secondFunding = 0.0f;     // +0x48 buses (school) / ambulances (hospital)
    std::int32_t secondCost = 0;    // +0x4c
};
class IQueryResidentialSim {
public:
    virtual ~IQueryResidentialSim() = default;
    virtual void SetQueryCell(int cellX4, int cellZ4) = 0;                      // vslot 0x1d8
    virtual bool GetSchoolQueryData(cISC4Occupant*, QueryEducationRecord&) { return false; }     // vslot 0xd0
    virtual bool GetHospitalQueryData(cISC4Occupant*, QueryEducationRecord&) { return false; }   // vslot 0xd8
    // vslot 0xe0 EstimateCurrentOccupantCapacity: desks / beds / books in the collection / tickets in `first`, teachers / doctors in `second`.
    virtual void EstimateCurrentOccupantCapacity(cISC4Occupant*, std::uint32_t& first, std::uint32_t& second) { first = second = 0; }
    // vslot 0x98 SetOccupantFundingPercentages(occupant, staff, second, education): staff and bus/ambulance fractions.
    virtual void SetOccupantFundingPercentages(cISC4Occupant*, float, float, bool) {}
};

// SL::spFireProtectionSim (cSC4FireProtectionSimulator, recovered: FireProtectionSimulator.h). The row handlers only
// use these four station queries; the original addresses each through the simulator's own vslot.
class IQueryFireSim {
public:
    virtual ~IQueryFireSim() = default;
    virtual float StationEffectiveness(cISC4Occupant* station) = 0;                 // vslot 0x50 GetStationEfficiency
    // vslot 0x40: GetStationFunding(station, int* cost, float* fraction), the share returned through `fraction`.
    virtual bool StationFunding(cISC4Occupant* station, int* cost, float* fraction) = 0;
    virtual void SetStationFunding(cISC4Occupant* station, float fraction) = 0;     // vslot 0x48
    // vslot 0x38 of the QueryInterface(0xc9c00435) view (the dispatch interface): GetDispatchesAtStation.
    virtual bool DispatchInfo(cISC4Occupant* station, std::uint32_t* availability, std::uint32_t* baseCall,
                              std::uint32_t* count) = 0;
};

// SL::spPoliceSim (cSC4PoliceSimulator, recovered: PoliceSimulator.h).
class IQueryPoliceSim {
public:
    virtual ~IQueryPoliceSim() = default;
    virtual float StationEffectiveness(cISC4Occupant* station) = 0;                 // vslot 0xc8
    virtual int ArrestCount(cISC4Occupant* station) = 0;                            // vslot 0x158
    virtual int CrimeCount(cISC4Occupant* station) = 0;                             // vslot 0x160
    virtual bool StationFunding(cISC4Occupant* station, int* cost, float* fraction) = 0;   // vslot 0x38
    virtual void SetStationFunding(cISC4Occupant* station, float fraction) = 0;     // vslot 0x40
    virtual bool DispatchInfo(cISC4Occupant* station, std::uint32_t* availability, std::uint32_t* baseCall,
                              std::uint32_t* count) = 0;                            // QueryInterface(0xc9c00435) 0x38
    virtual float JailEfficiency() = 0;                                             // vslot 0x120 (no occupant)
    virtual int JailCapacity(cISC4Occupant* jail) = 0;                              // vslot 0x118
    virtual std::int64_t JailMaintenance(cISC4Occupant* jail) = 0;                  // vslot 0x128
};

// SL::spBudgetSim (cSC4BudgetSimulator, recovered: BudgetSimulator.h): the monthly cost of one budget value.
class IQueryBudgetSim {
public:
    virtual ~IQueryBudgetSim() = default;
    // vslot 0x198: (property holder, budget value id, out) -> out is a 0x18-byte record; its +0x10 qword is the cost.
    virtual bool OccupantValueCost(cISCPropertyHolder* holder, std::uint32_t value, std::int64_t& cost) = 0;
    // vslot 0x198 GetBudgetItemForPurpose(holder, purpose, item): the item's department (+0) and monthly cost (+0x10).
    struct Item { std::uint32_t department = 0; std::int64_t cost = 0; };
    virtual bool GetBudgetItemForPurpose(cISCPropertyHolder*, std::uint32_t purpose, Item& item) { (void)purpose; item = Item{}; return false; }
    // vslot 0xd8 GetDepartmentBudget(department) -> vslot 0x50: the department's funding fraction.
    virtual bool DepartmentFundingFraction(std::uint32_t department, float& fraction) { (void)department; fraction = 0.0f; return false; }
};

// cISC4RegionalCity as the neighbour-connection rows read it (RegionalCity.h: vslots 0x108 / 0x118).
class IQueryNeighborCity : public cIGZUnknown {
public:
    virtual void GetCityName(cIGZString& out) const = 0;    // vslot 0x108
    virtual void GetMayorName(cIGZString& out) const = 0;   // vslot 0x118
};

// SL::spNeighborsSim (cSC4NeighborsSimulator, recovered: NeighborsSimulator.h and
// SL::spTrafficSim (cSC4TrafficSimulator) for the congestion row.
class IQueryNeighborsSim {
public:
    virtual ~IQueryNeighborsSim() = default;
    virtual bool IsValidConnectionCell(int x, int z) = 0;   // static IsValidConnectionCell(x, z, nullptr)
    virtual bool FindConnection(std::uint32_t type, int x, int z) = 0;                 // vslot 0x58
    virtual IQueryNeighborCity* FindCityOnOtherSide(int x, int z) = 0;                 // vslot 0x60
    // vslot 0x78 FindDeals(dealType, city, list): the deals of a type with the city, in list order, as the deal rows read
    // them (deal vslot 0x98 CheckFlags(2) = active, 0x28 GetAmount, 0x58 GetCost).
    struct Deal { bool active = false; int amount = 0; std::int64_t cost = 0; };
    virtual void FindDeals(std::uint32_t dealType, IQueryNeighborCity* city, std::vector<Deal>& out) { (void)dealType; (void)city; out.clear(); }
};
class IQueryTrafficSim {
public:
    virtual ~IQueryTrafficSim() = default;
    // vslot 0x50 GetCongestionMap(), then the map's 0x38 cell getter (a byte).
    virtual std::uint8_t CongestionCell(int x, int z) = 0;
    // vslot 0x118 GetTransitSwitchQueryData(x, z, record): the station at a cell (cSC4TrafficSimulator::GetTransitSwitchQueryData).
    struct TransitData {
        std::int32_t served = 0, capacity = 0;   // +0, +4
        float percent = 0.0f;                    // +8 (not read by the rows)
        std::int32_t usage = 0, maintenance = 0; // +0xc, +0x10
    };
    virtual bool GetTransitSwitchQueryData(int x, int z, TransitData& out) { (void)x; (void)z; out = TransitData{}; return false; }
};

// SL::spCity slot 0x268 (the airport developer) and slot 0x260 (the seaport developer): the rows only ask a lot's usage and
// capacity (vslot 0x60) and its monthly maintenance cost (vslot 0x70).
class IQueryPortDeveloper {
public:
    virtual ~IQueryPortDeveloper() = default;
    virtual bool GetUsageAndCapacity(IQueryLot* lot, std::uint32_t& usage, std::uint32_t& capacity) = 0;   // vslot 0x60
    virtual std::int64_t GetMaintenanceCost(IQueryLot* lot) = 0;                                          // vslot 0x70
};

// SL::spBuildingDevelopmentSim 0x84 GetDeveloper(type): the developer's desirability terms (null curve = the term is off).
struct QueryDesirabilityTerms {
    std::int32_t baseValue = 0;                         // +0x90
    bool useIntrinsicLandValue = false;                 // +0x47
    const cSC4ResponseCurve* landValue = nullptr;       // +0x48
    const cSC4ResponseCurve* slope = nullptr;           // +0x4c
    const cSC4ResponseCurve* pollution[4] = {};         // +0x50 (air, water, garbage, radiation)
    const cSC4ResponseCurve* park = nullptr;            // +0x5c
    const cSC4ResponseCurve* residential[3] = {};       // +0x60 / +0x64 / +0x68 (R$ .. R$$$ proximity)
    const cSC4ResponseCurve* commercial[2] = {};        // +0x6c / +0x70 (Co$$, Co$$$ proximity)
    const cSC4ResponseCurve* school = nullptr;          // +0x74
    const cSC4ResponseCurve* hospital = nullptr;        // +0x78
    const cSC4ResponseCurve* crime = nullptr;           // +0x7c
    const cSC4ResponseCurve* tripLength = nullptr;      // +0x80
    const cSC4ResponseCurve* traffic = nullptr;         // +0x84
    const cSC4ResponseCurve* landmark = nullptr;        // +0x88
    const cSC4ResponseCurve* transient = nullptr;       // +0x8c
    std::uint32_t tractShift = 0;                       // the desirability map's (+0x130) 0x2c GetTractShift
};

// The debug query's read-outs (shift+control+alt with the debug flag on: DescribeCell / DescribeBuilding / DescribeDemand /
// DescribePopulation, i386 0x00210cc8 / 0x002119c0 / 0x00212134 / 0x002126ea). Each entry is one call of the original, named
// after the simulator and slot it makes; a host without a city answers zeros.
class IQueryDebugReadouts {
public:
    virtual ~IQueryDebugReadouts() = default;
    // SL::spLandValueSim 0x1c GetIntrinsicLandValueMap -> cell value, 0x18 GetLandValue, 0x14 GetLandValueType (1..3)
    virtual std::uint8_t IntrinsicLandValue(int x, int z) = 0;
    virtual std::uint8_t LandValue(int x, int z) = 0;
    virtual int LandValueType(int x, int z) = 0;
    virtual float Altitude(float x, float z) = 0;                       // SL::spTerrain 0x30 GetAltitude
    virtual bool CellPowered(int x, int z) = 0;                         // SL::spPowerSim 0x4c GetSupplyValue
    // SL::spPollutionSim 0x1c / 0x20 / 0x24 GetAir / Water / GarbageValue, 0x40 IsRadioactive
    virtual void PollutionValues(int x, int z, int& air, int& water, int& garbage, bool& radioactive) = 0;
    virtual std::uint8_t Flammability(int x, int z) = 0;                // SL::spFlammabilitySim 0x14 grid -> cell value
    virtual bool NetworkOccupantAt(int x, int z) = 0;                   // occupant manager 0x80 (type 0xc772bf98)
    virtual float NetworkCapacity(int networkType, int x, int z) = 0;   // SL::spTrafficSim 0x5c GetCapacity
    virtual std::uint16_t EdgeDensity(int x, int z, int travelType, bool reverse) = 0;   // 0x30 GetTrafficEdgeDensity (+0x20)
    virtual std::uint8_t TripLength(int x, int z) = 0;                  // 0x34 GetTripLengthMap -> cell value
    virtual float TripScale() = 0;                                      // 0x38 GetTripScale
    // the lot at the cell (lot manager 0x14): exists / has a travel designate (lot 0xec) / its max trip capacity per wealth
    // (traffic 0x50 GetMaxTripCapacity of the lot's property holder, 0..2); false without a lot.
    virtual bool LotAt(int x, int z, bool& hasTravelDesignate, std::uint32_t jobs[3]) = 0;
    virtual bool OccupantPowerConsumed(cISC4Occupant* occupant, std::uint32_t& out) = 0;                         // power 0x80
    virtual bool OccupantPowerProduced(cISC4Occupant* occupant, std::uint32_t& capacity, std::uint32_t& used) = 0;   // power 0x84
    virtual bool PollutionCurrentCapacity(std::uint32_t property, cISC4Occupant* occupant, std::uint32_t& out) = 0;   // 0xd4
    virtual bool RecyclingCurrentCapacity(cISC4Occupant* occupant, float& out) = 0;                                 // 0xdc
    virtual bool IsBuildingWatered(cISC4Occupant* occupant) = 0;           // SL::spPlumbingSim 0x24
    virtual std::uint32_t WaterProduction(cISC4Occupant* occupant) = 0;    // SL::spPlumbingSim 0x28
    // SL::spBuildingDevelopmentSim 0x84 GetDeveloper(type): its max capacity (0x40), capacity (0x38) and desirability (0x34)
    // maps at the cell; false when the type has no developer.
    virtual bool DeveloperCell(std::uint32_t type, int x, int z, std::uint16_t& maxCapacity, std::uint16_t& capacity,
                               std::int16_t& desirability) = 0;
    // the lot at the cell (lot manager 0x14): its occupancy by developer type (0xf8) and, per type, the available capacity
    // (0xd0) of the type's developer subtype (0x18); false without a lot.
    struct Occupancy { std::uint32_t type = 0; float share = 0.0f; std::uint16_t available = 0; };
    virtual bool LotOccupancy(int x, int z, std::vector<Occupancy>& out) = 0;

    // --- the detailed dump of the debug query (WriteDetailedDebugInfo i386 0x00212c2e, WriteDesirabilityEquation 0x0020b61e,
    // WriteBuildInfo 0x002107cc). i386 slots; a host without a city answers nothing.
    // SL::spSimulator 0x18 GetSimDate, then the date's 0xa4 DateString(out, 0) / 0x68 DayNumber.
    virtual void SimDateString(cRZString& out) { (void)out; }
    virtual std::uint32_t SimDayNumber() { return 0; }
    // SL::spLotManager 0x14 GetLot(x, z, false) and the lot's read-outs; false without a lot.
    struct LotDetail {
        std::int32_t x = 0, z = 0;                 // 0x54 GetLocation
        std::uint8_t sizeX = 0, sizeZ = 0;         // 0x58 GetSize
        std::int32_t rect[4] = {};                 // 0x38 GetBoundingRect (x0, z0, x1, z1)
        std::int32_t state = 0;                    // 0x84 GetState (0 created .. 6 destroyed)
        std::int32_t condition = 0;                // 0x8c GetCondition (0 new .. 6 scorched2)
        std::int32_t facing = 0;                   // 0x5c GetFacing
        bool hasConfiguration = false;             // 0x24 GetLotConfiguration
        cRZString configurationName;               //   its 0x10 GetName
        std::uint32_t configurationId = 0;         //   its 0xc GetID
        std::int32_t occupantWealth = 0;           // 0xa4 GetOccupantWealth
        std::int32_t vacateReason = 0;             // 0xb4 GetVacateReason
        float slope = 0.0f;                        // 0x48 GetSlope
        float jobs[4] = {};                        // 0x100 GetJobs (jobs[1..3] by wealth)
        std::uint32_t tripCapacity[3] = {};        // SL::spTrafficSim 0x50 GetMaxTripCapacity(lot 0xc AsPropertyHolder, 0..2)
        bool hasTravelDesignate = false;           // 0xec GetTravelDesignate
        std::int32_t designateX = 0, designateZ = 0;   //   its 0x54 GetLocation
    };
    virtual bool LotDetailAt(int x, int z, LotDetail& out) { (void)x; (void)z; (void)out; return false; }
    // SL::spOccupantManager 0x80 GetFirstOccupantByStandardCityCell(out, x, z, 0x096e763c), then QueryInterface(0x496e7636)
    // and the construction occupant's stage (+0x144). False when no construction-type occupant stands there.
    virtual bool ConstructionOccupantAt(int x, int z, bool& isConstructionOccupant, std::uint32_t& stage) {
        (void)x; (void)z; isConstructionOccupant = false; stage = 0; return false;
    }
    // SL::spOccupantManager 0xa0 GetOccupantsByStandardCityCells(list, min, max, type, max count), one reference each (the
    // original's 0xc0 ReleaseOccupantList releases them).
    virtual void OccupantsInCells(const int* min, const int* max, std::uint32_t type, std::uint32_t maxCount, std::vector<cISC4Occupant*>& out) {
        (void)min; (void)max; (void)type; (void)maxCount; out.clear();
    }
    virtual std::uint8_t TotalLandValueMapValue(int x, int z) { (void)x; (void)z; return 0; }   // SL::spLandValueSim 0x20 -> 0x1c
    virtual float SlopeMapValue(int x, int z) { (void)x; (void)z; return 0.0f; }                // SL::spLandValueSim 0x24 -> 0x1c
    virtual bool CellWatered(int x, int z) { (void)x; (void)z; return false; }                  // SL::spPlumbingSim 0x2c IsCellWatered
    // SL::spTrafficSim 0x30 GetTrafficEdgeDensity(x, z, travel type, reverse): the record's 16 counts and its total (+0x20).
    virtual void EdgeDensityRecord(int x, int z, int travelType, bool reverse, std::uint16_t counts[16], std::uint16_t& total) {
        (void)x; (void)z; (void)travelType; (void)reverse; for (int i = 0; i < 16; ++i) counts[i] = 0; total = 0;
    }
    using DesirabilityTerms = QueryDesirabilityTerms;
    virtual bool DeveloperDesirabilityTerms(std::uint32_t type, DesirabilityTerms& out) { (void)type; out = DesirabilityTerms{}; return false; }
    // the developer's population (+0x134), capacity (+0x138), maximum capacity (+0x13c) and desirability (+0x130) maps: 0x58
    // GetTractValue(tract x, tract z)
    virtual void DeveloperTractValues(std::uint32_t type, int tractX, int tractZ, std::int16_t& population, std::uint16_t& capacity,
                                      std::uint16_t& maxCapacity, std::int16_t& desirability) {
        (void)type; (void)tractX; (void)tractZ; population = 0; capacity = maxCapacity = 0; desirability = 0;
    }
    virtual std::uint8_t ResidentialProximityValue(int wealth, int x, int z) { (void)wealth; (void)x; (void)z; return 0; }   // SL::spResidentialSim 0x14
    virtual std::uint8_t CommercialProximityValue(std::uint32_t type, int x, int z) { (void)type; (void)x; (void)z; return 0; }   // SL::spCommercialSim 0x14
    virtual std::int16_t ParkEffectValue(int x, int z) { (void)x; (void)z; return 0; }        // SL::spAuraSim 0x38 GetParkMap
    virtual std::int16_t LandmarkEffectValue(int x, int z) { (void)x; (void)z; return 0; }    // SL::spAuraSim 0x3c GetLandmarkMap
    virtual int EmptyBuildingPoints(int x, int z) { (void)x; (void)z; return 0; }   // port (mod "realistic"): sc4/EmptyBuildings.h
    virtual std::uint8_t TransientEffectValue(int x, int z) { (void)x; (void)z; return 0; }   // SL::spAuraSim 0x34 GetTransientAuraGrid
    // the building development simulator's growth lock table (+0xd8 hash_map<GrowthProfile, day>, profile {developer, tract x,
    // tract z, stage}) and its lock duration in days (+0x104); 0 = not locked.
    virtual std::uint32_t GrowthLockDay(std::uint32_t type, int tractX, int tractZ, std::uint8_t stage) {
        (void)type; (void)tractX; (void)tractZ; (void)stage; return 0;
    }
    virtual std::uint32_t GrowthLockdownDays() { return 0; }
    // SL::spBuildingDevelopmentSim 0x8c GetTractDeveloper -> cSC4TractDeveloper::GetLastSuccessfulBuild / GetLastFailedBuild
    virtual const TractGrowthRecord* LastSuccessfulBuild(int x, int z, const std::list<std::uint32_t>& types) { (void)x; (void)z; (void)types; return nullptr; }
    virtual const TractGrowthAttemptRecord* LastFailedBuild(int x, int z, std::uint32_t type) { (void)x; (void)z; (void)type; return nullptr; }
    // SL::spBuildingDevelopmentSim 0x98 GetBuildingName(type) (false: none) / 0x9c GetBuildingProfile(type) -> capacity (+8)
    virtual bool BuildingName(std::uint32_t buildingType, cRZString& out) { (void)buildingType; (void)out; return false; }
    virtual std::uint16_t BuildingCapacity(std::uint32_t buildingType) { (void)buildingType; return 0; }
};

// Everything else: one adapter implements this for the game, a fake for the test.
// The route query's data (ShowAllRoutesThatIntersectCityRect / MakeRoutePath): the trip sources, the city geometry, the legend.
struct QueryRouteSource {
    const std::list<cSC4TripData>* trips = nullptr;   // cISC4TrafficSource vslot 0xc
    std::int32_t rect[4] = {};                       // vslot 0x14: the source's cell rectangle
};
struct QueryRouteOccupant {
    int kind = 0;                                    // 1 a building, 2 a network piece, 0 neither (vslot 0x1c 0x278128a0 / 0xc772bf98)
    std::int32_t rect[4] = {};                       // the building's lot rect, or the piece's cell
    bool bigBuilding = false;                        // building: occupant vslot 0x58(0x1003)
    bool subway = false;                             // network: IsOfType(7)
    std::uint32_t edges[13] = {};                    // network: vslot 0x98 GetEdgeTypesFlag per type it is of (0 otherwise)
    std::uint32_t types = 0;                         // network: bit n = IsOfType(n), n < 13
    const std::list<cSC4TripData>* trips = nullptr;  // building: its lot's trips (lot vslot 0x10 traffic source, vslot 0xc)
};
class IQueryRoutes {
public:
    virtual ~IQueryRoutes() = default;
    // lot manager vslot 0x3c (every lot, its traffic source) then neighbors simulator vslot 0x40 (every connection)
    virtual void Sources(std::vector<QueryRouteSource>& lots, std::vector<QueryRouteSource>& neighbors) = 0;
    virtual void CellCenter(int x, int z, float& worldX, float& worldZ) = 0;   // city vslot 0x184
    virtual float Altitude(float x, float z) = 0;                              // SafeGetAltitude (terrain, 0 outside)
    virtual float SeaLevel() = 0;                                              // terrain vslot 0x74
    virtual int Zoom() = 0;                                                    // SC4ViewUtilities::GetZoomAndRotation
    virtual bool ButtonToggled(cIGZWin* window, std::uint32_t id) = 0;         // nsGZWinUtils::GetButtonToggleState
    // traffic simulator vslot 0x74 GetFerryRouteBetweenTiles (borrowed, or null)
    virtual const std::vector<std::uint8_t>* FerryRoute(int x1, int z1, int x2, int z2) = 0;
    virtual bool Describe(cISC4Occupant* occupant, QueryRouteOccupant& out) = 0;
    // MakeRoutePath's lanes: traffic network map vslot 0x38 (the cell's tiles), the first piece that HasAnyNetworkFlag(networks)
    // (vslot 0x24), its path info (vslot 0xc4); null when the cell has none.
    virtual const cISC4PathInfo* CellLanes(int x, int z, std::uint32_t networks) = 0;
    // traffic simulator vslot 0x30 GetTrafficEdgeDensity(x, z, travel type, reverse): the record's density (+0x20).
    virtual std::uint16_t EdgeDensity(int x, int z, int travelType, bool reverse) { (void)x; (void)z; (void)travelType; (void)reverse; return 0; }
    // port (mod "realistic"): what kind of junction the road of a cell is; "" for none, and with the mod off
    virtual std::string JunctionKind(int x, int z) { (void)x; (void)z; return {}; }
    // port (mod "realistic"): how many workers of the home on the cell have no job; "" for no home, and with the mod off
    virtual std::string OutOfWork(int x, int z) { (void)x; (void)z; return {}; }
    virtual std::string Parking(int, int) { return {}; }
    virtual std::string Shoppers(int, int) { return {}; }   // port (mod "realistic"): of a home or a shop
};

class IQueryHost {
public:
    virtual ~IQueryHost() = default;
    virtual cIGZMessageServer2* MessageServer() = 0;          // SL::spMS2
    virtual IQueryView* QueryView() = 0;                      // SL::spView3D (same object as IViewInputHost::View3D)
    virtual IQueryRenderer* Renderer() = 0;                   // SL::spRenderer
    virtual IQueryCity* City() = 0;                           // SL::spCity
    virtual IQueryLotManager* LotManager() = 0;               // SL::spLotManager
    virtual IQueryPowerSim* PowerSim() = 0;                   // SL::spPowerSim
    virtual IQueryPlumbingSim* PlumbingSim() = 0;             // SL::spPlumbingSim
    virtual IQueryAuraSim* AuraSim() = 0;                     // SL::spAuraSim
    virtual IQuerySimulator* Simulator() = 0;                 // SL::spSimulator
    virtual IQueryResidentialSim* ResidentialSim() = 0;       // SL::spResidentialSim
    virtual IQueryFireSim* FireSim() = 0;                     // SL::spFireProtectionSim
    virtual IQueryPoliceSim* PoliceSim() = 0;                 // SL::spPoliceSim
    virtual IQueryBudgetSim* BudgetSim() = 0;                 // SL::spBudgetSim
    virtual IQueryNeighborsSim* NeighborsSim() = 0;           // SL::spNeighborsSim
    virtual IQueryTrafficSim* TrafficSim() = 0;               // SL::spTrafficSim
    // The per-cell maps the rating rows sample (each the simulator's map object, then its vslot 0x38 getter).
    virtual std::uint16_t PollutionMapValue(int map, int x, int z) { (void)map; (void)x; (void)z; return 0; }   // SL::spPollutionSim 0x28(map)
    virtual float SchoolGradeValue(int x, int z) { (void)x; (void)z; return 0.0f; }                            // SL::spResidentialSim 0x138
    virtual float HospitalGradeValue(int x, int z) { (void)x; (void)z; return 0.0f; }                          // 0x140
    virtual std::uint8_t CrimeValue(int x, int z) { (void)x; (void)z; return 0; }                              // SL::spCrimeSim 0x28
    virtual std::uint8_t TrafficValue(int x, int z) { (void)x; (void)z; return 0; }                            // SL::spTrafficSim 0x48
    virtual std::uint8_t TripLengthValue(int x, int z) { (void)x; (void)z; return 0; }                         // SL::spTrafficSim 0x68
    // FindBestDeveloper(lot) 0x1002cf948: the growth developer whose building type or cell suits the lot; null when none.
    virtual IQueryGrowthDeveloper* FindBestDeveloper(IQueryLot* lot) { (void)lot; return nullptr; }
    // SL::spBuildingDevelopmentSim vslot 0x138 GetBuildingProfile(type): the profile's wealth (+4).
    virtual std::uint32_t BuildingTypeWealth(std::uint32_t buildingType) { (void)buildingType; return 0; }
    // SL::spBuildingDevelopmentSim i386 0x9c GetBuildingProfile(type) -> purpose (+0), then 0x78 GetDeveloperType(purpose, wealth).
    virtual std::uint32_t DeveloperTypeOf(std::uint32_t buildingType, std::uint32_t wealth) { (void)buildingType; (void)wealth; return 0; }
    // cSLBuffer(key {0x856ddbac, 0x46a006b0, instance}, 1): a hover tip image (one reference), null when missing.
    virtual cIGZBuffer* LoadTipImage(std::uint32_t instance) { (void)instance; return nullptr; }
    // spCity vslot 0x11c (the MySim agent simulator) -> vslot 0x24: the MySim living in the building (not counted), null
    // when none.
    virtual cISC4MySim* MySimLivesHere(cISC4BuildingOccupant* building) { (void)building; return nullptr; }
    // SL::spSC4 vslot 0xf4 GetMySimDirectory.
    virtual bool MySimDirectory(cIGZString& out) { (void)out; return false; }
    virtual bool TerrainCellHasWater(int x, int z) { (void)x; (void)z; return false; }   // SL::spCity vslot 0x2a0 (terrain) -> vslot 0x110
    virtual std::uint32_t ZoneTypeAt(int x, int z) { (void)x; (void)z; return 0xff; }     // SL::spZoneManager vslot 0x60
    // SC4LoadExemplarString @ 0x100121132: the localized string the property names; false when it has none.
    virtual bool LoadExemplarString(cIGZString& out, cISCPropertyHolder* holder, std::uint32_t property) { (void)out; (void)holder; (void)property; return false; }
    virtual IQueryLandValueSim* LandValueSim() { return nullptr; }                // SL::spLandValueSim
    // SL::spRM vslot 0x18 GetResource(key, 0xa52160f5): the exemplar's property holder, null when the resource is missing.
    virtual cISCPropertyHolder* GetTuningProperties(const cGZPersistResourceKey& key) { (void)key; return nullptr; }
    virtual IQueryPollutionSim* PollutionSim() { return nullptr; }                // SL::spPollutionSim
    virtual IQueryLandfillDeveloper* LandfillDeveloper() { return nullptr; }       // SL::spLandfillDeveloper
    virtual IQueryPortDeveloper* AirportDeveloper() { return nullptr; }   // SL::spCity slot 0x268
    virtual IQueryPortDeveloper* SeaportDeveloper() { return nullptr; }   // SL::spCity slot 0x260
    // QueryInterface(0xa821ef94): the occupant as a network piece (one reference), or null when it is not one. The default
    // casts the interface the occupant answers; the game's network occupants do not implement IQueryNetworkOccupant, so the
    // game's host wraps them.
    virtual IQueryNetworkOccupant* NetworkOccupant(cISC4Occupant* occupant) {
        void* raw = nullptr;
        return occupant && occupant->QueryInterface(0xa821ef94, &raw) && raw ? static_cast<IQueryNetworkOccupant*>(raw) : nullptr;
    }
    // The query dialogs (DoQueryDialog / DoZoneBasedQueryDialog / DoNeighborConnectionQueryDialog):
    //   RZ::WM() vslot 0xa4 DoModalWin: runs the dialog until EndDialog; answers its result (0 = OK).
    virtual int RunModalDialog(cIGZWin* dialog) { (void)dialog; return -1; }
    //   RZ::WM() vslot 0x24 (0xf, window, result): ends the modal loop of `dialog` with `result`.
    virtual void EndModalDialog(cIGZWin* dialog, std::uint32_t result) { (void)dialog; (void)result; }
    //   SL::spWinLocationSaver vslot 0x24 (window, 1) before the modal loop / vslot 0x14 after it: place the dialog where
    //   it was last time (first time: centered) and remember where the user left it.
    virtual void RestoreDialogPlace(cIGZWin* dialog) { (void)dialog; }
    virtual void SaveDialogPlace(cIGZWin* dialog) { (void)dialog; }
    //   RZ::WM() vslot 0x5c DestroyWindow(dialog), then vslot 0x94 SetFocus(the 3D view).
    virtual void CloseDialog(cIGZWin* dialog) { (void)dialog; }
    virtual IQueryPathView* CreatePathView() = 0;             // new cSC4PathView + Init
    virtual IQueryRoutes* Routes() { return nullptr; }
    virtual cISC4WinCalloutBox* CreateCalloutBox() = 0;       // new cSC4WinCalloutBox (0x1003c5f5c)
    // SC4CreateWindowFromScript(instance, parent, id, iid, out) (@ 0x100039bf7)
    virtual cIGZWin* CreateWindowFromScript(std::uint32_t instance, cIGZWin* parent, std::uint32_t id) = 0;
    // new cSC4QueryDialogWinProc(this) + cIGZWinGen::SetWinProc (vslot 0x38) on the legend windows.
    // QueryInterface(0x5386d516) cIGZWinGen, then vslot 0x1c SetWinProc(proc) (the tool's cSC4LegendDialogWinProc).
    virtual void AttachLegendWinProc(cIGZWin* window, gz::cIGZWinProc* proc) = 0;
    virtual void DetachWinProc(cIGZWin* window) = 0;          // SetWinProc(nullptr)
    virtual bool IsKeyDown(std::uint32_t virtualKey) = 0;     // cIGZKeyboard vslot 0x18
    virtual bool IsDebugMode() = 0;                           // SL::spSC4 vslot 0xa8
    virtual IQueryDebugReadouts* DebugReadouts() { return nullptr; }
    virtual void FormatMoneyFloat(double value, cRZString& out) = 0;   // RZ::LM()->0x128()->0x98
    // SC4LoadString(group, instance, out) @ 0x100120e10; the tool's strings all live in group 0xea5524eb.
    virtual void LoadString(std::uint32_t group, std::uint32_t instance, cIGZString& out) = 0;
};
IQueryHost* QueryHost();
// i386 0x00206c70: one printf-style piece of the debug query's dump into the open Query.txt (nothing when no dump is open).
void QueryDebugOutput(const char* format, ...) __attribute__((format(printf, 1, 2)));
void SetQueryHost(IQueryHost* host);

// cSC4QueryDialogWinProc (i386 0x00218e3c..): the query dialogs' window proc. OK / Cancel (0x287259f6 with id 0 or 1) end
// the modal loop with that id; a funding slider (0x887113a4) re-captions its money text (id + 0x100) from the slider's
// amount parameter, calls the row callback the slider carries and refreshes the rows its id list names.
class cSC4QueryDialogWinProc final : public gz::cIGZWinProc {
public:
    explicit cSC4QueryDialogWinProc(cIGZWin* dialog);   // the original takes the dialog's cIGZWinGen (one reference)
    ~cSC4QueryDialogWinProc();
    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override;
    bool SetOccupant(cISC4Occupant* occupant);                                         // 0x002080ee
    void EndDialog(std::uint32_t result);                                              // 0x0020a56e
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
    bool DoWinMsg(cIGZWin* window, std::uint32_t type, std::uint64_t p1, std::uint64_t p2, std::uint64_t p3) override;   // 0x002182da

private:
    std::uint32_t refs_ = 0;
    cIGZWin* dialog_ = nullptr;          // +0x10
    cISC4Occupant* occupant_ = nullptr;  // +0x14
};

// cSC4QueryMessageFilter (i386 0x0020c3d8): put on every row of a query dialog; on a draw message (0x16) a performance
// meter (a bitmap carrying parameter 0xea563ab0) paints its bar (cSC4ViewInputControlQuery::DrawPerformanceMeter) and the
// paint is consumed.
class cSC4QueryMessageFilter final : public cIGZWinMessageFilter {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }    // the original's: static lifetime semantics
    std::uint32_t Release() override { return 0; }
    bool DoMessage(cIGZWin* window, cGZMessage& message) override;
};

class cSC4ViewInputControlQuery : public cSC4ViewInputControl, public cIGZMessageTarget2 {
public:
    enum EQueryType : std::int32_t { kQueryBuilding = 0, kQueryNetwork = 1 };

    // The extra data the neighbour-connection / airport / seaport / landfill rows need: the cell or connection, the
    // control-id offset added to the base id, and the connection type (cISC4NeighborsSimulator::ConnectionType).
    struct tCellInfo {
        std::int32_t x = 0;                // [0]
        std::int32_t z = 0;                // [1]
        std::int32_t idOffset = 0;         // [2]
        std::int32_t connectionType = 0;   // [3]
    };
    using tSetOrGetFn = bool (*)(cIGZWin*, std::uint32_t, bool, cISC4Occupant*);

    cSC4ViewInputControlQuery(EQueryType type, std::uint32_t tipPeriod);   // @ 0x1002c1ec2
    ~cSC4ViewInputControlQuery() override;                                 // @ 0x1002dc524

    // cIGZUnknown / cIGZMessageTarget2
    bool QueryInterface(std::uint32_t iid, void** out) override;   // @ 0x1002c2036
    std::uint32_t AddRef() override;                               // @ 0x1002c1fd6
    std::uint32_t Release() override;                              // @ 0x1002c1ff2
    bool DoMessage(cIGZMessage2* message) override;                // @ 0x1002c2a0e

    // non-virtual thunks into the message-target sub-object (0x1002c1fe4 / 0x1002c2012 / 0x1002c206a / 0x1002c5c8e)
    std::uint32_t AddRefFromMessageTarget();
    std::uint32_t ReleaseFromMessageTarget();
    bool QueryInterfaceFromMessageTarget(std::uint32_t iid, void** out);
    bool DoMessageFromMessageTarget(cIGZMessage2* message);

    bool Init() override;                                          // @ 0x1002c2078
    bool Shutdown() override;                                      // @ 0x1002c2642
    void Activate() override {}                                    // the original has no override
    bool ShouldStack() override;                                   // @ 0x1002d4ea8 (false)
    bool OnKeyDown(std::uint32_t key, std::uint32_t mods) override;   // @ 0x1002c5ca0 (false)
    bool OnMouseDownL(int x, int y, std::uint32_t mods) override;     // @ 0x1002d4342
    bool OnMouseUpL(int x, int y, std::uint32_t mods) override;       // @ 0x1002d4818
    bool OnMouseMove(int x, int y, std::uint32_t mods) override;      // @ 0x1002d4862
    bool OnMouseExit() override;                                      // @ 0x1002d4e2a

    // state machine
    void UpdatePaths();                                            // @ 0x1002c1dca
    void SetLegendMinimized(bool minimized);                       // @ 0x1002c1dfe
    void SetHighlightState(int state);                             // @ 0x1002c28f6
    void HideTip();
    void CreateCallout();   // Init's and Shutdown's part with the windows, the main thread's
    void EndTip();
    void DeleteCallout();
    void SetTip(const cIGZString* title, const cIGZString* text);  // @ 0x1002c5b68
    bool IsDebugQueryEnabled();                                    // @ 0x1002cf312
    void PlayOccupantQuerySound(cISC4Occupant* occupant);           // @ 0x1002cde0c

    // picking
    bool PickQueriableOccupant(int x, int y, cISC4Occupant** out, IOccupantFilter* filter);   // @ 0x1002cdd7e
    bool PickAutomaton(int x, int y, cIGZUnknown** out);                                      // @ 0x1002d45fc
    bool PickStoplightProp(int x, int y, cIGZUnknown** out);                                   // @ 0x1002d470a

    // Controls of the query dialogs. The original compiles all of these (and every row handler below) as functions
    // that take the dialog window explicitly — no query-tool `this` is passed (0x1002d5094 reads its first argument
    // as the window's vtable) — so they are static here too and can be used as cIGZWin::EnumChildFn handlers.
    static bool SetEditControlText(cIGZWin* win, std::uint32_t id, cIGZString& text);                  // @ 0x1002d4f40
    static bool GetEditControlText(cIGZWin* win, std::uint32_t id, cIGZString& text, std::uint32_t& length);  // @ 0x1002d4fb2
    static bool SetStaticControlText(cIGZWin* win, std::uint32_t id, const cIGZString& text);          // @ 0x1002d5094
    static bool SetStaticControlNumeric(cIGZWin* win, std::uint32_t id, std::uint32_t value);          // @ 0x1002d50dc
    static bool SetStaticControlNumericPercent(cIGZWin* win, std::uint32_t id, std::uint32_t value);   // @ 0x1002d5168
    static bool SetStaticControlSimoleons(cIGZWin* win, std::uint32_t id, std::int64_t value);         // @ 0x1002d51f4
    static bool SetStaticControlSimoleonsFloat(cIGZWin* win, std::uint32_t id, double value);          // @ 0x1002d527a
    static bool SetSliderControlValue(cIGZWin* win, std::uint32_t id, int minimum, int maximum, int value,
                                      std::int64_t money, cISC4Occupant* occupant, tSetOrGetFn callback,
                                      std::uint32_t* array, std::uint32_t arraySize);                  // @ 0x1002d54a0
    static bool GetSliderControlValue(cIGZWin* win, std::uint32_t id, int& value);                      // @ 0x1002d5758
    static bool SetPerformanceMeterValue(cIGZWin* win, std::uint32_t id, float value);                  // @ 0x1002d5926
    // i386 0x0020c23c: the meter image's lower half (the empty meter) tiled over the window, then its upper half (the full
    // meter) over the first `value` of the width. The original drew into the window's buffer; the port draws through the
    // window's paint frame (cGZWin::BeginPaintFrame).
    static void DrawPerformanceMeter(gz::cIGZWinBMP* meter, float value);

    // rows of the query dialogs (only the ones that work without an unrecovered neighbour are implemented)
    static bool SetOrGetControlValue(cIGZWin* win, std::uint32_t id, bool set, tCellInfo* info);   // @ 0x1002daf96
    // The control-id -> row handler table the EnumFunc* callbacks dispatch through (@ 0x100a92150, 0x7f entries:
    // index = (id & 0xfff) - 0x1000). Entries the original has but this port does not implement yet are null.
    static tSetOrGetFn const kRowFunctions[0x7f];
    static bool SetOrGetName(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d5a0a
    static bool SetOrGetWhyOccupantAbandoned(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d5bc0
    static bool SetOrGetOccupantIsPowered(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);      // @ 0x1002dacd2
    static bool SetOrGetOccupantIsWatered(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);      // @ 0x1002dadd6
    static bool SetOrGetOccupantIsHistorical(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002daed6
    static bool SetOrGetResidentialBuildingMayorApproval(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002da692

    // fire / police / jail / park rows
    static bool SetOrGetFireStationEffectiveness(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);      // @ 0x1002d5de4
    static bool SetOrGetFireStationLocalFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);      // @ 0x1002d5e1e
    static bool SetOrGetFireStationEngineCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);       // @ 0x1002d5f02
    static bool SetOrGetFireStationMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d5f82
    static bool SetOrGetPoliceStationEffectiveness(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d5fd8
    static bool SetOrGetPoliceStationArrestCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);     // @ 0x1002d6016
    static bool SetOrGetPoliceStationCrimeCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);      // @ 0x1002d6056
    static bool SetOrGetPoliceStationLocalFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);    // @ 0x1002d6096
    static bool SetOrGetPoliceStationPatrolCarCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);  // @ 0x1002d617a
    static bool SetOrGetPoliceStationMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant); // @ 0x1002d61fa
    static bool SetOrGetJailCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);                // @ 0x1002d6250
    static bool SetOrGetJailCellCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);                // @ 0x1002d631c
    static bool SetOrGetJailInmateCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);              // @ 0x1002d636a
    static bool SetOrGetJailMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);          // @ 0x1002d63e6
    static bool SetOrGetParkMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);          // @ 0x1002d6426
    static bool SetOrGetOccupantCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);                 // @ 0x1002d6434

    // neighbour-connection rows
    static IQueryNeighborCity* FindCityOnOtherSideOfConnection(int connectionType, int x, int z);   // @ 0x1002d906e
    // --- airport / seaport rows: the occupant form reads the occupant's first city cell and calls the cell form ---
    static bool SetOrGetAirportOccupantAirTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d655a
    static bool SetOrGetAirportAirTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d65ae
    static bool SetOrGetAirportOccupantMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6a9e
    static bool SetOrGetAirportMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d6af2
    static bool SetOrGetAirportOccupantUsage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6b6e
    static bool SetOrGetAirportUsage(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d6bc2
    static bool SetOrGetAirportOccupantCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6c4c
    static bool SetOrGetAirportCapacity(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d6ca0
    static bool SetOrGetSeaportOccupantUsage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6d2a
    static bool SetOrGetSeaportUsage(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d6d7e
    static bool SetOrGetSeaportOccupantCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6e08
    static bool SetOrGetSeaportCapacity(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d6e5c
    static bool SetOrGetSeaportOccupantSeaTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6ee6
    static bool SetOrGetSeaportSeaTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d6f3a
    static bool SetOrGetSeaportOccupantMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7016
    static bool SetOrGetSeaportMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d706a
    // --- school / hospital / library rows (the residential simulator's query data) ---
    static bool SetOrGetSchoolGrade(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7142
    static bool SetOrGetSchoolLocalStaffFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d71fc
    static bool SetOrGetSchoolLocalBusFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7346
    static bool SetOrGetSchoolTeacherCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d748c
    static bool SetOrGetSchoolDeskCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d74de
    static bool SetOrGetSchoolStudentCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7530
    static bool SetOrGetMuseumExhibitTicketsAvailable(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d75dc
    static bool SetOrGetLibraryBooksBorrowedCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d75ea
    static bool SetOrGetLibraryBooksInCollectionCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7696
    static bool SetOrGetHospitalGrade(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d76e8
    static bool SetOrGetHospitalLocalStaffFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d77a2
    static bool SetOrGetHospitalLocalAmbulanceFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d78e8
    static bool SetOrGetHospitalDoctorCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7a2c
    static bool SetOrGetHospitalBedCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7a7e
    static bool SetOrGetHospitalPatientCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7ad0
    // --- landfill / incinerator / recycling / power rows ---
    static bool SetOrGetLandfillUsage(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d7b7c
    static bool SetOrGetLandfillNetTrashThisMonth(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d7c22
    static bool SetOrGetIncineratorEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7c92
    static bool SetOrGetIncineratorPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7cfe
    static bool SetOrGetIncineratorTrashIncinerated(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7d84
    static bool SetOrGetRecyclingCenterEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7e5c
    static bool SetOrGetRecyclingCenterPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7ef6
    static bool SetOrGetRecyclingCenterTrashRecycled(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d7fc8
    static bool SetOrGetWasteToEnergyEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8064
    static bool SetOrGetPowerPlantEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d80a2
    static bool SetOrGetWasteToEnergyPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d80e0
    static bool SetOrGetPowerPlantPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d80ee
    static bool SetOrGetWasteToEnergyMaxPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8162
    static bool SetOrGetPowerPlantMaxPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d81ae
    static bool SetOrGetWasteToEnergyCurrentPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d81fa
    static bool SetOrGetPowerPlantCurrentPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8208
    static bool SetOrGetWasteToEnergyPowerUsed(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8264
    static bool SetOrGetPowerPlantPowerUsed(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8272
    static bool SetOrGetWasteToEnergyCostPerUnit(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d82ca
    static bool SetOrGetPowerPlantCostPerUnit(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d82d8
    static bool SetOrGetWasteToEnergyTrashIncinerated(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8378
    static bool SetOrGetWasteToEnergyPercentCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d83f4
    static bool SetOrGetPowerPlantPercentCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d843e
    static bool SetOrGetPowerPlantLocalFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8488
    // --- water building rows ---
    static bool SetOrGetWaterBuildingEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d859e
    static bool SetOrGetWaterTreatmentPlantEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002daf82
    static bool SetOrGetWaterBuildingUsagePercent(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d860e
    static bool SetOrGetWaterBuildingMaxCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d868e
    static bool SetOrGetWaterBuildingCurrentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d86f2
    static bool SetOrGetWaterBuildingWaterUsed(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d875a
    static bool SetOrGetWaterBuildingCostPerUnit(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d87c0
    static bool SetOrGetWaterBuildingPumpCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8860
    static bool SetOrGetWaterBuildingPercentCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d894c
    // --- landmark rows and the transit station's global funding ---
    static bool SetOrGetTransitStationGlobalFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8e3c
    static bool SetOrGetLandmarkFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);       // @ 0x1002d8e9e
    static bool SetOrGetLandmarkMaintenance(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8f14
    static bool SetOrGetLandmarkHomage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);        // @ 0x1002d8fc4
    // --- transit station rows (the traffic simulator's switch / station data under the occupant's cell) ---
    static bool SetOrGetTransitStationServiceQuality(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d89b0
    static bool SetOrGetTransitStationUsagePercent(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8aae
    static bool SetOrGetTransitStationMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8ba2
    static bool SetOrGetTransitStationActualUsage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8c80
    static bool SetOrGetTransitStationMaxCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d8d5e
    // --- RCI building rows (first batch: occupancy, customers, land value, the goofy stat) ---
    static std::uint32_t GetOccupantCapacity(cISC4Occupant* occupant);        // @ 0x1002d9baa
    static std::uint32_t GetCurrentOccupancyValue(cISC4Occupant* occupant);   // @ 0x1002d9a92
    static int GetLandValue(cISC4Occupant* occupant);                         // @ 0x1002da05e
    static bool SetOrGetGoofyStat(cIGZWin* win, std::uint32_t id, bool set, cISCPropertyHolder* holder, std::uint32_t propertyId);   // @ 0x1002d6944
    static bool SetOrGetOccupantGoofyStat(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002dac96
    static bool SetOrGetAirportLostLuggage(cIGZWin* win, std::uint32_t id, bool set, int x, int z);              // @ 0x1002d68bc
    static bool SetOrGetAirportOccupantLostLuggage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d6876
    static bool SetOrGetRCIBuildingCurrentOccupancy(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002d9ca8
    static bool SetOrGetRCIBuildingMaxOccupancy(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);       // @ 0x1002d9d5e
    static bool SetOrGetRCIBuildingLandValue(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);          // @ 0x1002da28c
    static bool SetOrGetCommercialServiceBuildingCustomers(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002dac26
    // --- RCI rating rows: GetSubjective* helpers (growth developer + per-cell map -> a rating index 0..2) ---
    using tSubjectiveFn = std::uint32_t (*)(IQueryGrowthDeveloper*, int, int, int&);
    static std::uint32_t GetSubjectivePollution(IQueryGrowthDeveloper* developer, int x, int z, int& value);      // @ 0x1002cf38e
    static std::uint32_t GetSubjectiveGarbage(IQueryGrowthDeveloper* developer, int x, int z, int& value);       // @ 0x1002cf488
    static std::uint32_t GetSubjectiveSchoolGrade(IQueryGrowthDeveloper* developer, int x, int z, int& value);   // @ 0x1002cf544
    static std::uint32_t GetSubjectiveHospitalGrade(IQueryGrowthDeveloper* developer, int x, int z, int& value); // @ 0x1002cf5fe
    static std::uint32_t GetSubjectiveCrimeLevel(IQueryGrowthDeveloper* developer, int x, int z, int& value);    // @ 0x1002cf6b8
    static std::uint32_t GetSubjectiveTrafficLevel(IQueryGrowthDeveloper* developer, int x, int z, int& value);  // @ 0x1002cf776
    static std::uint32_t GetSubjectiveTripLength(IQueryGrowthDeveloper* developer, int x, int z, int& value);    // @ 0x1002cf87c
    static void GetSubjectiveOccupantRatingString(cISC4Occupant* occupant, tSubjectiveFn rating, const std::uint32_t* strings, cRZString& out);   // @ 0x1002d99be
    static bool SetOrGetRCIBuildingPollution(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002da0e2
    static bool SetOrGetRCIBuildingGarbage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);     // @ 0x1002da170
    static bool SetOrGetRCIBuildingCrime(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);       // @ 0x1002da1fe
    static bool SetOrGetResidentialBuildingCommute(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // @ 0x1002da38a
    static bool SetOrGetRCIBuildingTraffic(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);     // @ 0x1002da462
    static bool SetOrGetResidentialBuildingEQ(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);  // @ 0x1002da724
    static bool SetOrGetResidentialBuildingHQ(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);  // @ 0x1002da7b2
    // Rows the GOG Windows row table fills and the Mac-named batches above lack (6o item 3).
    static bool SetOrGetAirportOccupantNoisePollution(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // Windows 0x004cc120
    static bool SetOrGetWaterPollutionVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // Windows 0x004c7910
    static bool SetOrGetAirPollutionVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);     // Windows 0x004c8420
    static bool SetOrGetRCIBuildingWealth(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);      // Windows 0x004d3500
    static bool SetOrGetResidentialBuildingMySim(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant);   // Windows 0x004cdcc0
    static bool SetOrGetNeighborConnectionNeighborCityName(cIGZWin* win, std::uint32_t id, bool set, int x, int z,
                                                           int connectionType);                     // @ 0x1002d90d6
    static bool SetOrGetNeighborConnectionNeighborCityMayorName(cIGZWin* win, std::uint32_t id, bool set, int x,
                                                                int z, int connectionType);              // @ 0x1002d9184
    static bool SetOrGetNeighborConnectionCongestion(cIGZWin* win, std::uint32_t id, bool set, int x, int z);   // @ 0x1002d922e
    // The deal rows (i386 0x0020d890..0x0020de6e) and the airport noise row (i386 0x0020d6b0).
    static bool SetOrGetAirportNoisePollution(cIGZWin* win, std::uint32_t id, bool set, int x, int z);
    static bool SetOrGetNeighborConnectionDealExists(cIGZWin* win, std::uint32_t id, bool set, int x, int z, int connectionType);
    static bool SetOrGetNeighborConnectionDealCommodityAmount(cIGZWin* win, std::uint32_t id, bool set, int x, int z,
                                                              int connectionType, float scale);
    static bool SetOrGetNeighborConnectionDealValue(cIGZWin* win, std::uint32_t id, bool set, int x, int z, int connectionType);
    static bool SetOrGetNeighborConnectionDealDirection(cIGZWin* win, std::uint32_t id, bool set, int x, int z, int connectionType);
    static bool SetOrGetNeighborConnectionDealGarbageAmount(cIGZWin* win, std::uint32_t id, bool set, int x, int z,
                                                            int connectionType);

    static void GetOccupantName(cISC4Occupant* occupant, cRZString& out);                  // @ 0x1002d2616
    static float GetMayorRatingPercent(cISC4Occupant* occupant);                           // @ 0x1002da4f0
    static void GetRatingIn3DegreesFromPercent(cRZString& out, float percent);             // @ 0x1002da640

    // static enum callbacks used by the dialog windows
    static bool EnumFuncSetFilter(cIGZWin* win, std::uint32_t id, void* child, void* context);       // @ 0x1002db37e
    static bool EnumFuncClearFilter(cIGZWin* win, std::uint32_t id, void* child, void* context);     // @ 0x1002db3bc
    static bool EnumFuncSetValue(cIGZWin* win, std::uint32_t id, void* child, void* context);        // @ 0x1002db566
    static bool EnumFuncUpdateValue(cIGZWin* win, std::uint32_t id, void* child, void* context);     // @ 0x1002db5d8
    static bool EnumFuncGetValue(cIGZWin* win, std::uint32_t id, void* child, void* context);        // @ 0x1002db69e
    static bool EnumFuncNeighborDialogSetValue(cIGZWin* win, std::uint32_t id, void* child, void* cellInfo);   // @ 0x1002db70e
    static bool EnumFuncNeighborDialogGetValue(cIGZWin* win, std::uint32_t id, void* child, void* cellInfo);   // @ 0x1002db748

    // --- the tip builders (the first three are empty stubs, PARTIAL: see the header comment and the ledger) ---
    void GetBuildingOccupantTrafficInfo(cRZString& title, cRZString& text, std::uint32_t& icon);   // i386 0x00215b18
    void GetNetworkOccupantTrafficInfo(cRZString& title, cRZString& text);                         // i386 0x0021625c
    // i386 0x0021d276 (PC 0x004D5E30): the building's name, the icon and meter of its occupant group, then its lot's headlines
    void GetBuildingOccupantTipInfo(cRZString& title, cRZString& text, std::uint32_t& icon, std::uint32_t& meter,
                                    float& meterValue);
    // SC4QueryUIHooks.dll's custom building tool tip (its hook of the call at Windows 004d7464): a subscriber may replace the
    // tool tip; SC4SIM.dll's Advanced Water Management gives water buildings their efficiency meter. False: the game's own.
    bool CustomBuildingToolTip(cRZString& title, cRZString& text, std::uint32_t& icon, std::uint32_t& meter, float& meterValue);
    // i386 0x0021d186 / 0x0021d140: the three most important headlines of the occupant's lot, appended line by line
    void GetBuildingOccupantHeadlines(cISC4Occupant* occupant, cRZString& text);
    // PC 0x004C3B10 (inlined on the Mac): a meter for `used` of `capacity`: full up to 80 %, then falling to empty at 100 %
    static float Ratio(std::uint32_t used, std::uint32_t capacity);
    void GetNetworkOccupantSummaryInfo(cRZString& title, cRZString& text);
    void GetPropOccupantSummaryInfo(cRZString& title);
    void GetFloraOccupantSummaryInfo(cRZString& title);
    void GetTerrainSummaryInfo(cRZString& title, cRZString& text);
    // @ 0x1002cfb90 a lot's headline sentences keyed by importance
    static void GetLotHeadlines(IQueryLot* lot, std::multimap<int, cRZString>& headlines);
    static std::uint32_t GetBuildingWealth(IQueryLot* lot);   // @ 0x1002cfae0
    // the debug read-outs the debug tip shows (i386 0x002119c0 / 0x00210cc8 / 0x00212134 / 0x002126ea)
    void DescribeBuilding(cISC4Occupant* occupant, cRZString& text);
    void DescribeCell(std::uint32_t zoneType, const float* position, cRZString& text);
    void DescribeDemand(int x, int z, cRZString& text);
    static void DescribePopulation(int x, int z, cRZString& text);
    void DescribePick(int x, int y, cRZString& line1, cRZString& line2, cRZString& line3, bool detailed);   // @ 0x1002ccd38
    static bool DoQueryDialog(cISC4Occupant* occupant);                                       // i386 0x00218ed0 (static: the advisors open it too)
    bool DoZoneBasedQueryDialog(std::uint32_t zoneType, std::uint32_t cellX, std::uint32_t cellZ);   // i386 0x00219306
    bool DoNeighborConnectionQueryDialog(cISC4Occupant* occupant);                            // i386 0x00219668
    void GetOccupantPaths();
    void ShowAllRoutesThatIntersectCityRect(const SC4CellRect& rect);
    bool GetBuildingOccupantPaths();                                   // i386 0x0020e9a4
    bool GetNetworkOccupantPaths();                                    // i386 0x0020f3e6
    bool DoesRouteCrossCell(const cSC4TripData& trip, const SC4CellRect& rect, bool reverse);   // i386 0x0020c982
    std::uint32_t GetRouteTravelTypes(const cSC4TripData& trip, bool reverse);                 // i386 0x0020cac2
    // The trip volume per travel type as "type: count" lines (i386 0x00215438 a lot's own trips by their stored types;
    // 0x0021560e every trip that starts in or crosses the rect, by its route's types).
    void CalculateTripVolumeFromTrafficPaths(const std::list<cSC4TripData>* trips, cRZString& text);
    void CalculateTripVolumeFromTrafficPaths(const SC4CellRect& rect, cRZString& text, bool reverse);
    void MakeRoutePath(const cSC4TripData& trip, const float* position, bool reverse, std::uint32_t mask);   // i386 0x0020cb24
    // i386 0x00212c2e: the debug query's dump of a cell into Query.txt (the working folder, rewritten each time): the lot, its
    // building and occupancy, zone, altitude, land value, slope, power and water, the networks and their neighbor connections,
    // the traffic, the edge densities, then per zone kind the desirability equations and the last builds.
    static void WriteDetailedDebugInfo(int cellX, int cellZ);
    // i386 0x0020b61e: one developer type's desirability terms at the cell, the tract's last-cycle values
    static void WriteDesirabilityEquation(int cellX, int cellZ, std::uint32_t developerType);
    static void WriteBuildInfo(const TractGrowthAttemptRecord* record);       // i386 0x002107cc
    static void WriteOutcomeStats(const TractGrowthAttemptRecord* record);    // i386 0x002106ac

    // The static state the original keeps at file scope.
    static cIGZWin* QueryDialogWindow();
    static void SetQueryDialogWindow(cIGZWin* window);
    static cIGZWin::EnumChildFn EnumSetFunction();
    static void SetEnumSetFunction(cIGZWin::EnumChildFn fn, void* context1, void* context2);

    // inspection for tests
    EQueryType QueryType() const { return queryType_; }
    bool TipEnabled() const { return tipEnabled_; }
    friend struct QueryToolTestAccess;
    bool HoverValid() const { return hoverValid_; }
    bool MouseDown() const { return mouseDown_; }
    cISC4Occupant* HoveredOccupant() const { return occupant_; }
    std::uint32_t TipPeriod() const { return tipPeriod_; }
    cRZCallbackTimer& TipTimer() { return tipTimer_; }
    cISC4WinCalloutBox* CalloutBox() const { return callout_; }
    void SetCityCellRect(const SC4CellRect& rect) { cityCellRect_ = rect; }
    void SetHoveredOccupantForTest(cISC4Occupant* occupant) { occupant_ = occupant; }   // no reference is taken
    void SetPickPositionForTest(float x, float y, float z) { pickX_ = x; pickY_ = y; pickZ_ = z; }
    void SetTipStateForTest(bool enabled, cISC4WinCalloutBox* callout) { tipEnabled_ = enabled; callout_ = callout; }   // no reference

protected:
    // The two windows of the network-mode legend come from this script instance (original: resource group 0x96a006b0,
    // instance 0xabb0120f, created with window id 0x6bb92bcb).
    static constexpr std::uint32_t kLegendInstance = 0xabb0120f;
    static constexpr std::uint32_t kLegendWindowId = 0x6bb92bcb;

    void CreateLegendWindows();
    void DeleteLegendWindows();
    void ShowTip(const cRZString& title, const cRZString& text, std::uint32_t icon, std::uint32_t meter, float meterValue);   // port: the tip tick's end, its windows
    // Port: the legend's toggles as the main thread last saw them (a bit for each of the .cpp's kLegendToggles), for the simulation thread.
    void NoteLegend();
    bool LegendToggled(std::size_t at, std::uint32_t noted);
    std::atomic<std::uint32_t> legendOn_{0};
    // Port: which use of the tool (Init to Shutdown) a legend or a tip is asked for: one of an earlier use is not shown.
    const std::shared_ptr<std::atomic<std::uint32_t>> legendUse_ = std::make_shared<std::atomic<std::uint32_t>>(0);
    cIGZWin* ViewWindow();

public:
    // the child ids of the legend script window (public so the adapter / test can build it)
    static constexpr std::uint32_t kLegendMinimizedChild = 0x0bb0f5e7;
    static constexpr std::uint32_t kLegendExpandedChild = 0x6bb92bca;

protected:

    cISC4Occupant* occupant_ = nullptr;       // +0x48 hovered occupant (referenced)
    SC4CellRect cityCellRect_{};              // +0x50
    std::uint32_t occupantHighlight_ = 0;     // +0x60
    cISC4WinCalloutBox* callout_ = nullptr;   // +0x68
    cIGZWin* legendMinimized_ = nullptr;      // +0x70
    cIGZWin* legendExpanded_ = nullptr;       // +0x78
    // the legend windows' cSC4LegendDialogWinProc (the original's Init makes one for both), and the view of the tool it drives
    struct LegendView final : ILegendView {
        cSC4ViewInputControlQuery* tool = nullptr;
        std::uint32_t use = 0;                       // port: the legend's legendUse_
        cIGZWin* LegendPanel() override;             // +0x48 (our legendMinimized_: the panel with the route toggles)
        cIGZWin* LegendMinimizedPanel() override;    // +0x4c (our legendExpanded_)
        void UpdatePaths() override;
        void SetLegendMinimized(bool minimized) override;
        void SetButtonToggleState(cIGZWin* dialog, std::uint32_t buttonId, bool on) override;
    } legendView_;
    cRZCallbackTimer tipTimer_;               // +0x80
    bool tipEnabled_ = true;                  // +0xb8
    float pickX_ = 0.0f;                      // +0xbc
    float pickY_ = 0.0f;                      // +0xc0
    float pickZ_ = 0.0f;                      // +0xc4
    bool hoverValid_ = false;                 // +0xc8
    bool mouseDown_ = false;                  // +0xc9
    EQueryType queryType_ = kQueryBuilding;   // +0xcc
    std::uint32_t tipPeriod_ = 3;             // +0xd0
    bool showCoordinates_ = false;            // +0xd4
    std::uint32_t routeMode_ = 3;             // +0xd8 (i386 +0x94): the route query's mode (1 building, 2 subway piece, 3 big building)
    IQueryPathView* pathView_ = nullptr;      // +0xe0

private:
    static void MouseTipCallback(void* self);      // @ 0x1002c2596
    static void CoverageRingCallback(void* self);  // @ 0x1002d4eb0
    static cIGZWin* sQueryDialog_;
    static cIGZWin::EnumChildFn sEnumSetFunction_;
    static void* sEnumContext1_;
    static void* sEnumContext2_;
};

}  // namespace sc4
