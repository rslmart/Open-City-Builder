// cSC4TrafficSimulator — the data-driven core of the traffic simulator (class id 0x6990c1aa, simulator type
// 0x88027f0d). The original is a 15,000-line class (path finder, trip assignment, ferries, subnetwork flood
// fill); this file recovers the parts that do not depend on those: tunables, network-info grid, travel-time and
// capacity queries, funding -> road/rail damage, mass-transit strikes and budget feeds, the neighbour-connection
// tables (border slots, pools, map exits, the capacity handout and the roll-over) and the trip-pipeline setup.
// Still unrecovered: the path finder calls (FindPath / ApplyTraffic / GetCompressedRoute), the subnetwork flood
// fill (FloodSubnetwork / UpdateSubnetworkInfo), the DoDailySimulation stage machine and the streams.
// Everything that talks to the city (messages, departments, demand grids, ordinances, lots, neighbour
// connections) goes through ITrafficHost.
//
// Original layout (offsets in the 0x1000-byte object): +0x40/+0x44 city size in cells, +0xd8 network-info grid
// (x -> z -> chain of NetworkInfo by network type), +0x2c0 edge-density map, +0x350 traffic stats,
// +0x8a0 transit-switch map, +0x880 random, +0x8d0/+0x8d8 road / mass-transit budget departments,
// +0x908..0x938 budget counters, +0x96c strike state, +0x974.. road damage, +0x9d0.. rail damage,
// +0xbd0..0xf70 tunables (read from exemplar {0x6534284a, 0xe7e2c2db, 0xc9133286}).
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "gz/cIGZIStream.h"
#include "sc4/CellKey.h"
#include "gz/cIGZOStream.h"
#include "gz/cIGZMessage2.h"
#include "gz/cIGZSerializable.h"
#include "rz/cRZRandom.h"
#include "rz/cRZTimer.h"
#include "sc4/CommonIIDs.h"
#include "sc4/CommuteNote.h"
#include "sc4/DestinationMap.h"
#include "sc4/LimitTimer.h"
#include "sc4/MiscTypes.h"
#include "sc4/Parking.h"
#include "sc4/RetainedReference.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/SimStreamOps.h"
#include "sc4/cSC4ResponseCurve.h"

namespace sc4 {

class cISC4PathFinder;
class IWaterPathFinderHost;
class cSC4WaterPathFinder;
class cSC4PathFinder;
class cSC4NetworkOccupant;
struct cSC4TripData;
template <class T> class cSC4SimGrid;

constexpr std::uint32_t kGZCLSID_cSC4TrafficSimulator = 0x6990c1aa;
constexpr std::uint32_t kGZIID_cISC4TrafficSimulator = 0x68027f37;
constexpr std::uint32_t kBudgetPurposeTransitStation = 0xca550301;   // GetTransitSwitchQueryData's budget item
constexpr std::uint32_t kBudgetPurposeTransitOther = 0x0c3bf549;     // the item a station lot carries instead (Windows 0x00724094)
constexpr std::uint32_t kTrafficSimulatorType = 0x88027f0d;

// messages posted to the city
constexpr std::uint32_t kTrafficMessageStrikeAverted = 0x69247dc3, kTrafficMessageStrikeBegan = 0x69247dc4,
                        kTrafficMessageStrikeEnded = 0x69247dc5, kTrafficMessageStrikeThreatened = 0x69247dc6,
                        kTrafficMessagePotholeChanged = 0x69247dc8;
// exemplar property holding the 12 trip-capacity counters of a lot (16-bit array, widened on overflow)
constexpr std::uint32_t kTripCapacityProperty = 0x8a0b4100;

// Port (mod "realistic"): what a highway cell is, by its piece's lanes (SetHighwayCell). Two ramps: one lane each, no side shared.
enum class HighwayCell : std::uint8_t { None, Ramp, TwoRamps, Merge, Exit, Bridge };
// One level of a bridge cell: the cars on it, and capacity and road type of its own piece of road.
struct BridgeLevel {
    float volume = 0.0f, inverseCapacity = 0.0f;
    std::uint8_t pieceType = 0;
};

// Per-cell, per-network-type traffic data (the original chains these per cell).
// `networkType` is the record's key: the transit network n (0 pedestrian, 1 car, 2 train, 3 subway, 4 el-train, 5 monorail);
// `pieceType` is the network type 0..12 of the piece that carries it (traffic-network.md §2.2).
struct NetworkInfo {
    float inverseCapacity = 0.0f;   // +0: capacity = 1 / this
    std::uint8_t connectionCount = 0;  // +4
    std::uint8_t networkType = 0;   // +6
    std::uint8_t flag7 = 0;         // +7: bit 0 = a piece here has network flag 0x40000 (the bridge statistics row)
    float potholePenalty = 0.0f;    // +8: the extra step cost, set while the cell has a pothole
    std::uint8_t pieceType = 0;
    HighwayCell highway = HighwayCell::None;   // port (mod "realistic"), on road records
    bool circle = false;                       // port (mod "realistic"): the cell's one road piece is a traffic circle, but for a ring
    bool turningLane = false;                  // port (mod "roadstyles"): it has a turning lane
    std::array<std::uint16_t, 4> subnetwork{};   // +0xc: flood-fill subnetwork id per lane group (0 = unassigned)
};

// Lot property listing the subnetwork ids the lot touches (32-bit array).
constexpr std::uint32_t kLotSubnetworksProperty = 0x2a4f9c74;

// One connected piece of road network: occupants reachable on it by occupant type, and the four destination
// counters (0x28 bytes in the original: a std::map plus four counters at +0x18).
struct SubnetworkInfo {
    std::map<std::uint32_t, std::uint32_t> occupantsByType;
    std::array<std::uint32_t, 4> destinations{};
};

struct TrafficCellRect { int x0 = 0, z0 = 0, x1 = 0, z1 = 0; };   // inclusive cells (SC4Rect<int>)
// SC4CellRegion<int>: bounds plus a bit mask indexed [x - x0][z - z0].
struct TrafficCellRegion {
    TrafficCellRect bounds;
    std::vector<std::vector<bool>> mask;
    bool Contains(int x, int z) const {
        unsigned dx = unsigned(x - bounds.x0), dz = unsigned(z - bounds.z0);
        return dx < mask.size() && dz < mask[dx].size() && mask[dx][dz];
    }
};

// Value part of an edge-density map entry (33 u16, traffic-simulator.md §4.8): last[4 * entry + exit], the usage (`density`, the
// sum of last at the dump) and current[16], which the routes add to.
struct TrafficEdgeDensity {
    std::array<std::uint16_t, 16> last{};
    std::uint16_t density = 0;
    std::array<std::uint16_t, 16> current{};
};

// A set of cells (CellKey; the original packs (x << 8) | z in 16 bits) with O(1) insert, erase and uniform random pick. The
// original uses an unordered_set and walks to a random position; the distribution is the same.
class CellSet {
public:
    bool Insert(std::uint32_t cell);
    bool Erase(std::uint32_t cell);
    bool Contains(std::uint32_t cell) const { return index_.count(cell) != 0; }
    std::size_t Size() const { return items_.size(); }
    std::uint32_t At(std::size_t i) const { return items_[i]; }
    void Clear() { items_.clear(); index_.clear(); }
private:
    std::vector<std::uint32_t> items_;
    std::unordered_map<std::uint32_t, std::size_t, CellKeyHash> index_;
};

// One border-connection slot (8 bytes): the connection types that touch that border cell, the neighbour pool that
// holds the trip capacities of the city on the other side, and the travel cost of the connection. The four tables
// are vectors at +0xf0 west[z], +0x108 north[x], +0x120 east[z] and +0x138 south[x].
struct TrafficNeighborConnection {
    std::uint16_t types = 0;   // +0: bit per cISC4NeighborConnection type (kValidNeighborConnectionTypes...)
    std::uint16_t pool = 0;    // +2: key of the pool map (+0x150); 0 = the default pool (+0x168)
    float cost = 0.0f;         // +4: trip scale or the far side's property 0xca947077
};

// Per-cell record of the 0x2e-byte connection table at +0x98, one record per packed cell ((x << 8) | z) of the
// fixed 0x10000-cell table. Only the nine masks are read by the recovered code; the rest of the record is unused.
struct TrafficCellConnections {
    // conn[t]: bit (exit + 4 * entry) set = a type-t traveller that entered from side `entry` may leave through `exit`
    // (sides 0 west, 1 north, 2 east, 3 south). traffic-network.md §2.1.
    std::array<std::uint16_t, 9> masks{};
    // switch[t]: nibble `exit` = the travel type a type-t traveller becomes when it leaves through that side (0xf = none).
    std::array<std::uint16_t, 9> switches{0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    // priorCar[entry]: bit (prev + 4 * exit) = a car that entered from `entry` may leave through `exit` when it entered the
    // previous cell from `prev`.
    std::array<std::uint16_t, 4> priorCar{0xffff, 0xffff, 0xffff, 0xffff};
    std::uint8_t wormhole = 0;   // bit 1 subway station (never set), 2 tunnel portal, 4 ferry terminal
};

// One trip search in progress (the original's cSC4TrafficSimulator::StandardTripParams at +0xa70).
struct StandardTripParams {
    int sourceX = 0, sourceZ = 0;            // +0/+4: the source cell
    cISC4PathFinder* primary = nullptr;      // +8
    cISC4PathFinder* secondary = nullptr;    // +0x10
    void* source = nullptr;                  // +0x18: cISC4TrafficSource
    std::uint8_t flag51 = 0;                 // +0x51: set when an earlier trip of this source was split
    std::uint32_t started = 0;               // +0x54
    std::uint8_t findersReset = 0;           // +0x58
    std::uint8_t secondPhase = 0;            // +0x59
    std::uint32_t workTime = 0;              // +0x5c: milliseconds handed to both path finders
    std::uint32_t useSecondary = 0;          // +0x60
};

// The cISC4Lot view the traffic simulator uses: its property holder (vslot 0x18), occupied rectangle (vslot
// 0x70) and traffic source (vslot 0x20; its vslot 0x18 is the lot's trip list, its vslot 0x20 refreshes that
// list when it is empty, and its vslot 0x28 is the start rectangle). Cached trip capacities live on the holder.
class ITrafficLot {
public:
    virtual ~ITrafficLot() = default;
    virtual cISCPropertyHolder* Properties() = 0;
    virtual void OccupiedRect(SC4RectInt32& rect) = 0;
    virtual void* TrafficSource() = 0;                              // lot vslot 0x20
    virtual std::list<cSC4TripData>* TripList(void* source) = 0;    // source vslot 0x18
    virtual void RefreshTrafficSource(void* source) = 0;            // source vslot 0x20 (UpdateTrafficVolume)
    // ---- what the work cycle reads (lot slots 21, 2, 28, 59, 12/13) ----
    virtual void Location(int& x, int& z) { SC4RectInt32 r; OccupiedRect(r); x = r.x0; z = r.z0; }
    virtual int ZoneType() { return 0; }
    virtual bool HasRoadAccess() { return false; }
    virtual ITrafficLot* LinkedLot() { return nullptr; }            // lot vslot 0xec, the travel designate (none for a connection)
    virtual int Facing() { return 2; }                              // slot 23: 0..3 (2 leaves a transit switch's rule sides as stored)
    virtual void* Building() { return nullptr; }                    // the lot's building occupant, as an identity only
    virtual void ClearTripFlag() {}                                 // flag 0x80 (FinishTripMap)
    virtual bool IsSameLot(ITrafficLot* other) { return other == this; }
    virtual bool Livable() { return true; }                         // port: built and neither abandoned nor torn down
    // port (mod "realistic"): the source's note of its commuters, if it keeps one, and the wealths (bits 0..2) of those it has now
    virtual CommuteNote* Commute(unsigned& wealths) { wealths = 0; return nullptr; }
    // lot slot 54 GetPopulations: occupant counts by developer type, one map per occupant group (none: empty)
    virtual void Populations(std::vector<std::map<std::uint32_t, std::uint16_t>>& out) { out.clear(); }
};

// One budget department (road or mass transit) line items by index.
class ITrafficHost {
public:
    virtual ~ITrafficHost() = default;
    virtual void PostMessage(std::uint32_t message) = 0;
    virtual void PostPotholeMessage(int x, int z, bool potholed) = 0;      // kTrafficMessagePotholeChanged
    virtual void SetRoadBudgetExpense(int line, int amount) = 0;           // road department line item
    // Init (spec traffic-simulator.md 9.1 TG7): the roads (0xc921ceea) and mass transit (0xc921ceeb) departments, made when the city
    // has none (group 0xaa369059, named, capped at the tuned maximum funding, lines 1..3), then the later lines added when missing.
    virtual void EnsureDepartments(float roadsMaxFunding, float massTransitMaxFunding) { (void)roadsMaxFunding; (void)massTransitMaxFunding; }
    // Mass transit department; line 3 is created on first use (ids 0x6a3ff01c / 0x6a8b0cfb) when missing.
    virtual void SetMassTransitBudgetExpense(int line, int amount) = 0;
    virtual float MassTransitFundingFraction() = 0;                        // department +0x50
    virtual float CityCellSize() = 0;                                      // metres per cell
    virtual bool IsRightHandTraffic() = 0;                                 // the language driving side == 1, true when absent
    virtual short DemandGridValue(std::uint32_t gridId, int x, int z) = 0; // building-development grids
    // property value (SC4Percentage as 0..1 per entry) of every active ordinance's travel-strategy adjustments
    virtual void ActiveOrdinanceStrategyAdjustments(std::vector<std::vector<std::int32_t>>& out) = 0;

    // ---- the lot manager and cISC4Lot (lot manager vslot 0x28, lot vslots 0x18 / 0x70) ----
    // `filter` is the second argument the original passes: 1 in the commute-map and trip-destination sweeps,
    // 0 in the single-cell lookups.
    virtual ITrafficLot* LotAt(int x, int z, int filter) = 0;
    virtual bool CellHasLot(int x, int z) { return LotAt(x, z, 0) != nullptr; }   // port: the app answers without making a view
    // port (route batches): whether homes are searched in batches, asked when the city opens; then LotAt's lot (filter 0) by its
    // rectangle and property holder, in a call that changes nothing, after PrepareLotLookup and while the city stands still
    virtual bool RouteBatches() { return false; }
    virtual bool CountLowerJobs() { return false; }   // port: the setting realistic.countlower, asked when a city is opened
    virtual bool SecondSearch() { return false; }     // port: realistic.secondsearch, likewise
    virtual float TruckWeight() { return 1.0f; }   // port: realistic.truckweight, asked when a city is opened
    virtual float ParkingMinutes() { return 0.0f; }    // port: realistic.parking=MINUTES, likewise; 0: parking takes no time
    virtual float Shoppers() { return 0.0f; }          // port: realistic.shoppers, shopping trips for ten drivers, likewise; 0: none
    virtual int ShopGroups() { return 0; }             // port: realistic.shopgroups, the homes' groups; 0: by the city's size
    virtual void PrepareLotLookup() {}
    virtual bool LotRectAt(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) {
        ITrafficLot* lot = LotAt(x, z, 0);
        if (!lot) return false;
        lot->OccupiedRect(rect);
        holder = lot->Properties();
        return true;
    }

    // ---- neighbour connections: cSC4NeighborsSimulator / cISC4NeighborConnection / cISC4RegionalCity ----
    virtual void* NeighborFindConnection(int connectionType, int x, int z) = 0;       // simulator vslot 0x58
    virtual void* NeighborFindConnectionOnOtherSide(void* connection) = 0;           // simulator vslot 0x70
    virtual void NeighborGetAllConnections(std::vector<void*>& out) = 0;             // simulator vslot 0x80
    virtual void NeighborGetConnectedCities(std::vector<void*>& out) = 0;            // simulator vslot 0xa8 (no filter)
    virtual cISCPropertyHolder* NeighborConnectionProperties(void* connection) = 0;  // connection vslot 0x18
    virtual void NeighborConnectionCell(void* connection, int& x, int& z) = 0;       // connection vslot 0x30
    virtual int NeighborConnectionType(void* connection) { (void)connection; return -1; }   // connection vslot 0x18
    virtual void* NeighborConnectionCity(void* connection) = 0;                      // connection vslot 0x48
    virtual bool NeighborCityEstablished(void* city) = 0;                            // city vslot 0x158
    virtual void NeighborCityRegionCell(void* city, int& x, int& z) = 0;             // city vslot 0x28
    // city vslot 0x88 (0x2010 / 0x2020 / 0x2030 are the population purposes the original asks for)
    virtual int NeighborCityExtrapolatedPopulation(void* city, std::uint32_t purpose) = 0;
    // demand simulator vslot 0x30 grid lookup for that id, then the grid's total (vslot 0x48)
    virtual int RegionDemandTotal(std::uint32_t gridId) = 0;
    // cISC4TrafficSource vslot 0x28: the rectangle the source's trips start from
    virtual SC4RectInt32 TrafficSourceStartRect(void* source) = 0;

    // ---- GetTransitSwitchQueryData (the query tool's transit station rows); defaults answer "nothing" ----
    // vslot 0x30 of the object a switch entry keeps at +0: its property holder (the budget item is looked up on it).
    virtual cISCPropertyHolder* TransitSwitchProperties(void* occupant) { (void)occupant; return nullptr; }
    // The lot's building (lot vslot 0x180 -> 0x18 -> 0x30): its property holder; null when the lot has none.
    virtual cISCPropertyHolder* LotBuildingProperties(ITrafficLot* lot) { (void)lot; return nullptr; }
    // The occupant manager's occupants of `type` over the cells of `rect`: the first one's cell (a subway entrance, 0x8a13918a).
    virtual bool FirstOccupantCellOfType(const SC4RectInt32& rect, std::uint32_t type, int& x, int& z) {
        (void)rect; (void)type; x = z = 0; return false;
    }
    // Budget simulator vslot 0x198 GetBudgetItemForPurpose (department id and monthly cost) and 0xd8 -> 0x50 (funding fraction).
    virtual bool BudgetItemForPurpose(cISCPropertyHolder* holder, std::uint32_t purpose, std::uint32_t& department, std::int64_t& cost) {
        (void)holder; (void)purpose; department = 0; cost = 0; return false;
    }
    virtual bool DepartmentFundingFraction(std::uint32_t department, float& fraction) { (void)department; fraction = 0.0f; return false; }
    // DoLotActivated (Windows 0x00723fe6): the budget item of `purpose` on the lot's building (budget slot 51). When the
    // building has it, the item's properties are copied to the lot (slot 58) and the lot's item joins the budget
    // (slot 55): `added`, and `cost` is its monthly cost. Returns whether the building has the item.
    virtual bool AddLotBudgetItem(ITrafficLot* lot, std::uint32_t purpose, bool& added, std::int64_t& cost) {
        (void)lot; (void)purpose; added = false; cost = 0; return false;
    }
    // DoLotDeactivated (Windows 0x0071e4ac): the lot's own item of `purpose` leaves the budget (slot 56); its cost.
    virtual bool RemoveLotBudgetItem(ITrafficLot* lot, std::uint32_t purpose, std::int64_t& cost) {
        (void)lot; (void)purpose; cost = 0; return false;
    }

    // ---- the live simulator: agents, the city, the lots and the network pieces (defaults answer "nothing") ----
    virtual void CityCellCount(int& x, int& z) { x = z = 0; }                                     // city slots 93 / 94
    virtual void AddAgent(cIGZMessageTarget2* target, int level, const char* name, std::uint32_t flags) { (void)target; (void)level; (void)name; (void)flags; }
    virtual void RemoveAgent(cIGZMessageTarget2* target) { (void)target; }
    virtual void AddNotification(cIGZMessageTarget2* target, std::uint32_t message) { (void)target; (void)message; }
    virtual void RemoveNotification(cIGZMessageTarget2* target, std::uint32_t message) { (void)target; (void)message; }
    virtual const cISCPropertyHolder* SimulatorExemplar() { return nullptr; }                    // {0x6534284a, 0xe7e2c2db, 0xc9133286}
    // A transit switch's building (the identity ITrafficLot::Building gave) as the city record references it (a cISC4Occupant COM
    // object); null = the host does not hand it out, and the switch is left out of the record.
    virtual cIGZUnknown* BuildingObject(void* building) { (void)building; return nullptr; }
    virtual int DayOfMonth() { return 0; }                                                         // simulator GetSimDate
    // native: the "Huge Cities Run at Large-City Pace" mod's scale k (the building development simulator's, latched when the
    // city opened); 1 = the original
    virtual std::uint32_t GrowthScale() { return 1; }
    virtual std::uint32_t SimDateNumber() { return 0; }
    // Every lot in the lot manager's list order (slot 15), as views the simulator owns.
    virtual void AllLots(std::vector<std::unique_ptr<ITrafficLot>>& out) { (void)out; }
    // The work cycle's sources: the lots, then the neighbor connections as traffic sources (TrafficSourceIterator).
    virtual void AllTrafficSources(std::vector<std::unique_ptr<ITrafficLot>>& out) { AllLots(out); }
    // A source off the map finished its trips: the connection at that cell keeps their average cost (property 0xca947077).
    virtual void SetOffMapSourceCost(int x, int z, float cost) { (void)x; (void)z; (void)cost; }
    // The real lot behind a lot-state message's object (a copy of the lot): the lot at its corner, or null.
    // The lot of a lot state message: the city's lot at its corner, or the copy the message carries (a lot that is gone
    // from the city by the time the posted message arrives has only the copy).
    virtual ITrafficLot* LotFromMessage(cIGZUnknown* object, bool copy) { (void)object; (void)copy; return nullptr; }
    // The network pieces (occupant type 0xc772bf98) over an inclusive cell rect, one reference each.
    virtual void NetworkOccupantsInRect(int x0, int z0, int x1, int z1, std::vector<cSC4NetworkOccupant*>& out) {
        (void)x0; (void)z0; (void)x1; (void)z1; (void)out;
    }
    virtual void PositionToCell(float x, float z, int& cellX, int& cellZ) { cellX = int(x / 16.0f); cellZ = int(z / 16.0f); }   // city slot 95
    virtual float RoadFundingFraction() { return 1.0f; }                                           // roads department +0x50
    virtual void SetBudgetIncome(bool massTransit, int line, std::int64_t amount) { (void)massTransit; (void)line; (void)amount; }
    virtual void RecordHistory(std::uint32_t id, std::uint32_t value) { (void)id; (void)value; }   // history warehouse slot 12
    virtual bool OrdinanceOn(std::uint32_t id) { (void)id; return false; }                         // carpool 0xa2bf1ddc
    virtual bool RealisticJunctions() { return false; }   // port: the mod "realistic" (highways too), asked when a city is opened
    virtual void PostTrafficMapChanged() {}                                                         // 0x69247dc7
    // CheckForAccident: the view utilities' visible terrain rectangle (i386 +0x3ec..+0x3f8: min x, min z, max x, max z; false
    // without a view); an accident on the network piece at a cell (SL::spCity vslot 0xac's CreateAccident(the traffic map tile's
    // occupant, type, milliseconds); false when the cell has no piece); then message 0x0c05e4c3 (data 1 / 2 = the cell) posted.
    virtual bool VisibleTerrainRect(float out[4]) { (void)out; return false; }
    virtual bool CreateAccidentAtCell(int x, int z, int type, std::uint32_t milliseconds) { (void)x; (void)z; (void)type; (void)milliseconds; return false; }
    virtual void PostAccidentMessage(int x, int z) { (void)x; (void)z; }
    virtual void PostPotholeMessage3(int x, int z, std::uint32_t data3) { (void)x; (void)z; (void)data3; }   // 0x69247dc8 with data3
    // ---- ferries (traffic-network.md §4.9); defaults answer "nothing" ----
    struct PropCell { std::uint32_t type = 0; int x = 0, z = 0; };
    // The prop occupants (type 0xa823821e, QI 0xe9793a65) over an inclusive cell rect: prop type (slot 7) and cell (PositionToCell).
    virtual void PropsInRect(const SC4RectInt32& rect, std::vector<PropCell>& out) { (void)rect; out.clear(); }
    virtual bool CellHasWater(int x, int z) { (void)x; (void)z; return false; }   // SL::spTerrain i386 +0x88
    // The cells of the neighbour connections of a type (neighbours simulator slot 17 GetConnectionsOfType, connection slot 6).
    virtual void NeighborConnectionCellsOfType(int type, std::vector<std::pair<int, int>>& out) { (void)type; out.clear(); }
    // What the water path finder reads (made in Init when the host gives one).
    virtual IWaterPathFinderHost* WaterPathFinderHost() { return nullptr; }
    virtual void PostFerryRoutesDone() {}                                   // 0x2c06ba82: the ferry pass of state 19 finished
    // The end of a day's work: adapters the host handed out (LotAt) may be dropped now.
    virtual void EndOfWork() {}
};

// cISC4TrafficSimulator::TransitSwitchQueryData (0x14 bytes): what the query tool shows for a transit station.
struct TransitSwitchQueryData {
    std::int32_t served = 0;        // +0
    std::int32_t capacity = 0;      // +4
    float percent = 0.0f;           // +8 (an SC4Percentage)
    std::int32_t usage = 0;         // +0xc
    std::int32_t maintenance = 0;   // +0x10
};

// The part of the 0x1e8 list's records this port reads: the original record continues with the trip lists (Write/Read
// 0x10008e... walk them); only the station capacity (+0x40) and cell (+0x44 / +0x45) are modelled here.
struct TransitStationRecord {
    std::uint16_t capacity = 0;   // +0x40
    std::uint16_t x = 0, z = 0;   // +0x44, +0x45 (bytes in the original; port: 16 bits for 512-cell cities)
};

struct TrafficTunables {
    float value_bcc = 0.0f;                            // 0x491332e6
    float value_bd0 = 0.03125f;                        // 0x29136789
    float value_bd4 = 0.0f;                            // 0x29136788
    std::array<std::array<float, 13>, 9> cellsPerMinute{};        // +0xbd8: speed per class, per travel type
    std::array<std::array<float, 13>, 9> inverseMaximumSpeed{};   // mfInverseMaximumSpeed
    std::array<float, 13> budgetScale{};               // +0xdac, 0x6a84493e
    float value_de0 = 1.2f, value_de4 = 1.2f;          // 0xa92356ae / af (percentages)
    float potholePenalty = 32.0f;                      // +0xde8, 0xa92356b0
    float strikeEndFunding = 1.0f;                     // +0xdec: a strike lasts while funding stays below this
    float strikeThreatFunding = 0.7f;                  // +0xdf0: below this a strike may be threatened
    std::uint32_t strikeMaxDays = 24;                  // +0xdf4
    float strikeChanceScale = 1.0f;                    // +0xdf8
    std::array<float, 9> values_dfc{};                 // 0xa92356b1
    std::uint8_t value_e20 = 0x3c;
    std::array<float, 13> values_e24{}, inverse_e58{}; // 0xa92356b3 and reciprocals
    std::array<bool, 9> travelTypeEnabled{};           // +0xe8c, 0xa92356b4 (true beyond the property)
    std::array<bool, 9> travelTypeFlag_e95{};          // 0xa92356b5
    std::uint32_t value_ea0 = 365, value_ea4 = 128, value_ea8 = 1;
    float tripScale = 90.0f;                           // +0xeac, 0xa92356ba
    float longTrip = 90.0f;                            // port: kLongTrip, else tripScale
    float value_eb0 = 64.0f;                           // 255 / (last congestion value - 1)
    std::uint8_t count_ec0 = 0;
    std::vector<float> inverse_ec8;                    // 0xa92356bb reciprocals
    std::array<float, 9> values_ee0{}, values_f04{}, values_f28{};
    float value_f4c = 1.0f;
    std::array<float, 3> backgroundTrafficWeights{1.0f, 1.0f, 1.0f};  // +0xf50, 0xa92356be
    float freightScalingFactor = 0.0f;                 // +0xf5c
    float value_f60 = 0.75f, value_f64 = 0.5f, value_f68 = 4.0f;
    float railAccidentChance = 1.0f;                   // +0xf6c, 0x0bd86fd5
    float value_f70 = 0.001f;                          // 0x8c3caef5
    // the commercial work traffic map's scale (cell traffic x scale, capped at 255); Windows 0x00716ae0 reads it from
    // 0x0caaaeb8 into +0xd0c, the constructor 0x0071f830 sets 0.128; Mac only: a fixed 0.128 (a PC addition)
    float commercialTrafficScale = 0.128f;             // 0x0caaaeb8
    float accidentDurationSeconds = 10.0f;               // 0x4be09ecb: how long a car accident lasts
    float accidentIntervalSeconds = 60.0f;               // 0x4be09ecc: the least real time between two accident checks
    float tripScaleForDisplay = 0.0f;                  // +0xf64 (also tunable 0xca76013b)
};

// port (mod "realistic"): the game's congestion curve where the mod gives 0xa92356b9 to the roads (app/BuiltinModList.cpp); in no game file
constexpr std::uint32_t kKeptCongestionCurve = 0x4f43b9b9;
// port (likewise): the trip, in minutes, that counts as the longest where trips are judged: by homes and shops, the map, freight. In the game that
// is the longest one allowed
constexpr std::uint32_t kLongTrip = 0x4f43b9ba;
// The freight trips' mean as the city keeps it, 255 for the longest. Freight has no limit, and without a long trip of its own the figure
// runs over as the game's does.
inline std::uint8_t FreightByte(float minutes, const TrafficTunables& t) {
    const auto figure = std::int64_t(minutes / t.longTrip * 255.0f);
    return std::uint8_t(t.longTrip == t.tripScale ? figure : std::min(figure, std::int64_t{255}));
}

// The traffic simulator's own interface (class id 0x6990c1aa, iid 0x68027f37). The recovered port calls
// the concrete methods directly, so the interface carries only the COM identity.
class cISC4TrafficSimulator : public cIGZUnknown {
public:
    virtual ~cISC4TrafficSimulator() = default;
};

class cSC4TrafficSimulator : public cISC4TrafficSimulator, public cIGZMessageTarget2, public cIGZSerializable {
public:
    cSC4TrafficSimulator(ITrafficHost* host, cRZRandom* random);
    ~cSC4TrafficSimulator() override;

    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override { return ++refCount_; }
    std::uint32_t Release() override;
    bool DoMessage(cIGZMessage2* message) override;   // unrecovered
    bool Write(cIGZOStream& stream) const override;   // i386 0x00061498 (Windows 0x00712400), version 41, from the live state
    bool Read(cIGZIStream& stream) override;          // Windows 0x00721990, versions 19-41
    std::uint32_t GetGZCLSID() const override { return kGZCLSID_cSC4TrafficSimulator; }

    // ---- tunables (0x100078e16, 0x10008242c, 0x100082660 is not recovered) ----
    // Returns false when the simulator exemplar is missing (nothing changes).
    bool ReadSimulatorTunableValues(const cISCPropertyHolder* exemplar);
    void UpdateTravelStrategies(const cISCPropertyHolder* exemplar);
    const TrafficTunables& Tunables() const { return tunables_; }
    TrafficTunables& MutableTunables() { return tunables_; }
    cSC4ResponseCurve& CongestionToInverseSpeedCurve() { return congestionToInverseSpeed_; }
    // port (mod "realistic"): the steeper curve is the roads' alone; stations, rail lines and the congestion map keep the game's
    const cSC4ResponseCurve& CongestionCurve(bool road) const { return !road && keptCongestion_.PointCount() ? keptCongestion_ : congestionToInverseSpeed_; }
    cSC4ResponseCurve& FundingCurve() { return fundingCurve_; }
    cSC4ResponseCurve& AccidentByCongestionCurve() { return accidentByCongestion_; }
    cSC4ResponseCurve& AccidentByCapacityCurve() { return accidentByCapacity_; }

    // ---- network info grid ----
    void InitGrid(int cellsX, int cellsZ);                       // sets +0x40/+0x44 and clears the grid
    NetworkInfo* AddNetworkInfo(int networkType, int x, int z);  // valid until the next Add on that cell
    NetworkInfo* GetNetworkInfo(int networkType, int x, int z);
    const NetworkInfo* GetNetworkInfo(int networkType, int x, int z) const;
    void RemoveNetworkInfo(int networkType, int x, int z);
    float GetCapacity(int networkType, int x, int z) const;
    // i386 0x00052662: a new path finder over this simulator's network, initialised; the caller owns its one reference.
    // Null before Init built the network graph.
    cISC4PathFinder* CreatePathFinder();
    std::uint8_t GetConnectionCount(int networkType, int x, int z) const;
    float GetTravelTimeRatio(int x, int z, int travelType) const;
    float GetBackgroundTraffic(int x, int z) const;

    // ---- edge densities ----
    // A city up to 256 cells: the original's 32-bit (x << 8) | z | (type << 16) | (second << 24), value for value. A larger
    // city: (second << 40) | (travel type << 32) | CellKey, in the same order.
    static std::uint64_t EdgeDensityKey(int x, int z, int travelType, bool secondDirection);
    TrafficEdgeDensity& EdgeDensityEntry(int x, int z, int travelType, bool secondDirection);
    const TrafficEdgeDensity& GetTrafficEdgeDensity(int x, int z, int travelType, bool secondDirection) const;

    // ---- transit switches ----
    // The map value (the original's operator[] result): +0 the switch's object, +8 traffic, +0xc cost, +0x10 capacity, +0x18 usage,
    // +0x1c percent. +0x14 is not read.
    // One rule of a switch (traffic-network.md §2.4): on the city sides `side`, a type-`from` traveller becomes type `to`; kind 0
    // on the way INTO the switch's lot from the neighbour cell, kind 1 on the way OUT of it.
    struct TransitSwitchRule { std::uint8_t kind = 0; bool side[4] = {false, false, false, false}; std::uint8_t from = 0, to = 0;
        bool operator==(const TransitSwitchRule&) const = default; };
    struct TransitSwitch {
        void* occupant = nullptr; float traffic = 0, cost = 0, capacity = 1; float field14 = 0, usage = 0, percent = 0;
        std::vector<TransitSwitchRule> rules;
        std::uint8_t flags = 0;                 // from the rules' "to" types: bus 1, train 2, subway 4, el train 8, monorail 0x10; 0x40 subway <-> el
        std::uint16_t toMask = 0;               // 1 << to over the kind-0 rules
        float toll = 0;                         // building property 0x0bfc0a4c: the fee per unit of traffic through it
        bool countsAsIntersection = false;      // building property 0x4bfc47b0
        bool hasAccessPoint = false;            // a subway switch's access cell
        std::uint16_t accessX = 0, accessZ = 0;   // bytes in the original (port: 16 bits for 512-cell cities)
    };
    // The switch id grid and the mode mask grid (1 << from over the kind-0 rules), written over a switch's lot.
    std::uint32_t SwitchIdAt(int x, int z) const;
    std::uint8_t SwitchModeMaskAt(int x, int z) const;
    const std::unordered_map<std::uint32_t, TransitSwitch>& TransitSwitches() const { return transitSwitches_; }
    // traffic-network.md §4.7.2: the rules of a property's raw bytes (4 per rule) for a lot facing, with the flags and the "to" mask.
    // They replace the switch's rules, or with `append` follow the ones a saved switch already has.
    static void ReadTransitSwitchRules(TransitSwitch& out, const std::vector<std::uint8_t>& bytes, int facing, bool append = false);
    bool ActivateTransitSwitch(ITrafficLot* lot);                  // §4.7.1 steps 1-5; true when a switch was made
    bool DeactivateTransitSwitch(const SC4RectInt32& rect);        // §4.7.5 step 1 without the rebuild
    void ApplyTransitSwitches(const SC4RectInt32& r1);             // §4.7.4, the switch phase of DoConnectionsChanged
    void FerryConnectionsChanged(const SC4RectInt32& r1);          // §4.9.2, the ferry phase of DoConnectionsChanged
    // An id over one cell of the switch grid (what a loaded record's grid gives).
    void SetSwitchIdAt(int x, int z, std::uint32_t id);
    std::size_t LoadedSwitchCount() const { return loaded_.switches.size(); }                                       // tests
    cIGZUnknown* LoadedSwitchBuilding(std::size_t i) const { return loaded_.switches[i].building.get(); }
    std::list<TransitStationRecord>& TransitStations() { return transitStations_; }   // +0x1e8
    // 0x10008d8bc: the switch under the cell, or the station whose lot covers it; false when there is neither.
    bool GetTransitSwitchQueryData(int x, int z, TransitSwitchQueryData& out);
    TransitSwitch& TransitSwitchEntry(std::uint32_t id) { return transitSwitches_[id]; }
    float TransitSwitchEntryCost(std::uint32_t id);   // FLT_MAX-like 1.7014117e38 when saturated
    float SwitchCostAt(const TransitSwitch& entry, float traffic) const;   // the same with a load of the caller's
    float transitSwitchCostScale = 1.0f;               // +0x8c8 (Windows +0x720)
    // Windows 0x00720873 (DoPostCityInit) and 0x0072420e (DoMessage 0x08dac3e7 for department 0xc921ceeb): the scale is curve
    // 0xca5f7821 at the Mass Transit department's funding fraction x 100.
    void UpdateTransitSwitchCostScale();

    // ---- roads / rail damage and funding ----
    CellSet& HealthyRoadCells() { return healthyRoads_; }        // +0x980
    CellSet& DamagedRoadCells() { return damagedRoads_; }        // +0x9a8
    CellSet& HealthyRailCells() { return healthyRail_; }         // +0x9e0
    CellSet& DamagedRailCells() { return damagedRail_; }         // +0xa08
    void SetRoadPotholeCapacity(std::uint32_t total) { roadPotholeTotal_ = total; }
    void SetRailPotholeCapacity(std::uint32_t total) { railPotholeTotal_ = total; }
    void ApplyRoadFunding(const SC4Percentage& funding);
    void ApplyMassTransitFunding(const SC4Percentage& funding);
    void ApplyPotholeChanges(CellSet& healthy, CellSet& damaged, int delta, int networkType);
    bool IsRoadDamaged(int x, int z) const { return damagedRoads_.Contains(OriginalCellKey(x, z)); }
    bool CheckRailAccident(int x, int z) const;
    int RoadPotholeCount() const { return roadPotholeCount_; }
    int RailPotholeCount() const { return railPotholeCount_; }
    short StatRoadPotholes() const { return statRoadPotholes_; }

    // ---- strikes and budgets ----
    enum StrikeState { kStrikeThreatened = 0, kStrikeOn = 1, kStrikeNone = 2 };
    void UpdateStrikes();
    struct PotentialAccident { std::int32_t x = 0, z = 0; float chance = 0.0f; };   // i386 tPotentialAccident
    void AddIntersectionToAccidentProneList(int x, int z, float chance);   // i386 0x00055468
    void FinishedAccidentProneList();                                      // i386 0x0005549a
    void CheckForAccident();                                               // i386 0x00059a46
    const std::vector<PotentialAccident>& AccidentProneIntersections() const { return accidentProneFinished_; }
    // Kit command `accidentcheck` and the tests: the next check runs whatever the real-time spacing says.
    void ClearAccidentClock() { nextAccidentCheck_ = 0; forceAccidentCheck_ = true; }
    StrikeState GetStrikeState() const { return strikeState_; }
    int StrikeDays() const { return strikeDays_; }
    void SetStrikeEligible(std::int64_t count) { strikeEligible_ = count; }
    std::int64_t StrikeEligible() const { return strikeEligible_; }   // the station budget items' total cost (+0x778)
    bool StrikeActiveFlag() const { return strikeActive_; }
    // The statistics block's monthly funding copies (i386 stats +0x228 / +0x22c, DoMonthlySimulation) and the average freight
    // trip length byte (+0x238, WorkOnFinalCalculations), as the traffic advisor reads them.
    float StatsRoadFunding() const { return statsRoadFunding_; }
    float StatsMassTransitFunding() const { return statsMassTransitFunding_; }
    std::uint8_t StatsFreightTripLength() const { return freightByte_; }
    float StrikeChance() const { return strikeChance_; }
    struct BudgetCounters { std::uint32_t c908 = 0, c90c = 0, c910 = 0, c914 = 0, c920 = 0, c924 = 0, c928 = 0, c92c = 0, c930 = 0, c938 = 0; };
    BudgetCounters& Counters() { return counters_; }
    void UpdateRoadsBudget();
    void UpdateMassTransitBudget();

    // ---- trip capacity (lot property 0x8a0b4100: 12 counters, max at [0..], used at [+4], arrived at [+8]) ----
    static std::uint32_t GetTripCapacity(const cISCPropertyHolder* holder, std::uint32_t index);
    static void SetTripCapacity(cISCPropertyHolder* holder, std::uint32_t index, std::uint32_t value);
    static std::uint32_t GetMaxTripCapacity(const cISCPropertyHolder* h, std::uint32_t i) { return GetTripCapacity(h, i); }
    static void SetMaxTripCapacity(cISCPropertyHolder* h, std::uint32_t i, std::uint32_t v) { SetTripCapacity(h, i, v); }
    static std::uint32_t GetUsedTripCapacity(const cISCPropertyHolder* h, std::uint32_t i) { return GetTripCapacity(h, i + 4); }
    static std::uint32_t GetTrafficArrived(const cISCPropertyHolder* h, std::uint32_t i) { return GetTripCapacity(h, i + 8); }

    // ---- neighbour connection geometry (city border cells are outside [0, size]) ----
    // Returns the border side (0 west, 1 north, 2 east, 3 south) and the nearest inner cell, or -1 when (x, z)
    // is not a border neighbour cell.
    int GetNeighborConnectionInnerCell(int x, int z, int& innerX, int& innerZ) const;
    void FindHighwayReturnTile(int& x, int& z, bool flag) const;
    void FindHighwayReturnTile(int& x, int& z, bool flag, bool rightHandTraffic) const;
    int LastCellX() const { return lastX_; }    // +0x40, highest valid x index
    int LastCellZ() const { return lastZ_; }    // +0x44

    // ---- neighbour connection tables (0x1000820ac, 0x100082358, 0x1000828a2, 0x100082ae2, 0x1000884e8,
    //      0x100089830, 0x10008a090) ----
    // Side of the map a border cell belongs to (0 west, 1 north, 2 east, 3 south; false when not a border cell).
    static bool NeighborSide(int x, int z, int lastX, int lastZ, int& side, int& index);
    // The slot GetTrafficNeighborConnection returns; null when (x, z) is not a border cell.
    TrafficNeighborConnection* GetTrafficNeighborConnection(int x, int z);
    std::array<std::vector<TrafficNeighborConnection>, 4>& NeighborConnections() { return neighborConnections_; }
    // +0x150: the original stores refcounted cSCPropertyHolder*; the port's map owns the holders so that a
    // simulator destroyed without RemoveUnusedPools does not leak them.
    std::map<std::uint16_t, cSCPropertyHolder>& NeighborPools() { return neighborPools_; }
    cISCPropertyHolder* DefaultNeighborPool() { return defaultNeighborPoolValid_ ? &defaultNeighborPool_ : nullptr; }  // +0x168
    void AddNeighborConnection(int type, int x, int z);      // records the type, the pool and the cost
    void RemoveNeighborConnection(int type, int x, int z);
    void RemoveUnusedPools();
    void* GetNeighborConnection(int travelMode, int x, int z);        // the engine's cISC4NeighborConnection
    cISCPropertyHolder* GetNeighborPoolPropertyHolder(int travelMode, int x, int z);
    bool HasMapExit(int x, int z);
    // +0x98: per-cell connection masks (fixed 0x10000-cell table). Only HasMapExit reads them back so far.
    // The original's tables are fixed at 0x10000 cells, (x << 8) | z; the port's hold CellTableSide() squared, x * side + z (the
    // same index for a city up to 256 cells, x-major either way).
    int CellTableSide() const { return CellTableSideFor(cellsX_ > cellsZ_ ? cellsX_ : cellsZ_); }
    std::size_t CellIndex(int x, int z) const { return std::size_t(x) * std::size_t(CellTableSide()) + (std::size_t(z) & std::size_t(CellTableSide() - 1)); }
    TrafficCellConnections& CellConnections(int x, int z) { return cellConnections_[CellIndex(x, z)]; }
    const TrafficCellConnections& CellConnections(int x, int z) const { return cellConnections_[CellIndex(x, z)]; }
    // +0x80: trip-capacity flag byte per cell (bit per lane group), rows x + 1, columns z + 1
    DestinationMap& CellTripFlags() { return cellTripFlags_; }
    std::array<int, 4>& ConnectionCounts() { return connectionCounts_; }          // +0x31c
    std::array<int, 4>& TripCapacityTotals() { return tripCapacityTotals_; }      // +0x32c
    void RecalculateNeighborConnectionCapacities();                              // 0x100087336

    // ---- trip pipeline ----
    // 0x1000885b8 / the original's vslot 0xa0: the lot's trip capacity still available for lane group `kind`.
    std::uint32_t GetMaxTripCapacitySlot(const cISCPropertyHolder* holder, std::uint32_t kind) const {
        return GetTripCapacity(holder, kind);
    }
    bool CapacityStillAvailable(const cSC4TripData& trip);                       // 0x100087c06
    void ApplyTrafficToDestination(std::uint32_t count, int x, int z, std::uint8_t networkType,
                                   std::uint8_t tripType);                       // 0x1000895c6
    // States 5 and 10 of the work cycle, in slices of the daily step's time (false: the time ran out, the next call goes
    // on from the scanning iterator's cell), and each run whole from the first cell.
    bool WorkOnClearTripDestinations(const cSC4LimitTimer& timer);               // 0x0070E4F0
    bool WorkOnRefreshCommuteMap(const cSC4LimitTimer& timer);                   // 0x0070F6E0
    void WorkOnClearTripDestinations();
    void WorkOnRefreshCommuteMap();
    void WorkOnUpdateNeighborConnections();                                      // 0x100086086
    // 0x100087cc4: hand one trip to the two path finders (the source rect comes from the host seam).
    void SetupTrip(StandardTripParams& params, cSC4TripData& trip);
    // 0x10008bf74: configure a path finder for a lot's dominant trip type; false when the lot has no trips.
    bool SetupPathFinderForLot(cISC4PathFinder* pathFinder, ITrafficLot* lot);
    StandardTripParams& TripParams() { return tripParams_; }                     // +0xa70

    // ---- the live simulator (traffic-simulator.md §1, §3, §4; traffic-network.md §1, §4.2) ----
    bool Init();                                                   // 0x0071E7E0
    bool Shutdown();                                               // 0x00719290
    bool IsInitialized() const { return initialized_; }
    void DoPostCityInit();                                         // 0x00720430
    bool DoDailySimulation();                                      // 0x007215C0 (false: not done for today)
    void DoMonthlySimulation();                                    // 0x00718AC0
    // 0x00720F00: one call of the current state with the daily step's limit timer; true when the state finished. The
    // trip states (16 - 19) count work units per call, the others stop when the timer runs out.
    bool WorkOnSimCycle(const cSC4LimitTimer& timer);
    void DoConnectionsChanged(int x1, int z1, int x2, int z2);     // 0x0071A860
    void SetTrafficCircle(int x, int z, bool circle);   // port: a click made or ended one; the capacities follow at the next traffic step
    void DoNetworkOccupantChanged(cSC4NetworkOccupant* occupant, bool inserted);   // DoMessage 0x99ef1142 / 0x99ef1143
    // 0x007140E0 (i386 0x0005dcd6): a tunnel portal's record, keyed by its cell: the other portal's cell, the travel types it
    // carries and the cost of the passage per travel type (inserted), or the record goes (removed).
    void DoTunnelChanged(cSC4NetworkOccupant* portal, bool inserted);
    struct TunnelInfo {                      // traffic-network.md §2.5 (0x2c bytes)
        std::uint16_t otherX = 0, otherZ = 0; // +0 / +1 the other portal's cell (bytes in the original)
        std::uint16_t travelTypes = 0;        // +2 the travel-type mask (always 0x1fe)
        std::array<float, 9> cost{};          // +4 the passage cost per travel type
        std::uint16_t networkType = 0;        // +0x28
    };
    // The tunnel record of a portal cell (CellKey), or null.
    const TunnelInfo* TunnelAt(int x, int z) const {
        auto it = tunnels_.find(OriginalCellKey(x, z));
        return it == tunnels_.end() ? nullptr : &it->second;
    }
    std::size_t TunnelCount() const { return tunnels_.size(); }
    // Row 17 of the record: the count, then per portal its cell key, the other portal's cell, the travel-type mask, the network
    // type and `costs` passage costs (the record's travel-type count).
    void WriteTunnelTable(cIGZOStream& stream, int costs) const;
    // ---- ferries (traffic-network.md §2.6, §4.9; i386 decompile scratch/s85/ghidra/ts.c) ----
    struct FerryTerminalLink {               // a route to another terminal of the same type
        std::uint32_t key = 0;               // +0 the other terminal's departure cell (CellKey; (x << 8) | z in 16 bits in the original)
        std::int16_t arrivalX = 0, arrivalZ = 0;   // +2 / +4 its arrival cell
        float cost = 0.0f;                   // +8 cells x 0.01
        std::vector<std::uint8_t> route;     // +0xc this terminal -> the other (compressed water route)
        std::uint16_t lastA = 0, currentA = 0, lastB = 0, currentB = 0;   // +0x18: outbound and return crossings
    };
    struct FerryNeighborLink {               // a route to a neighbour city's water connection
        std::int16_t x = 0, z = 0;           // +0 the off-map cell
        std::int16_t innerX = 0, innerZ = 0; // +4 the in-city edge cell
        float cost = 0.0f;                   // +8
        std::vector<std::uint8_t> toEdge, fromEdge;   // +0xc / +0x18
        std::uint16_t lastA = 0, currentA = 0, lastB = 0, currentB = 0;   // +0x24
    };
    struct FerryTerminal {
        // cells: bytes in the original, 16 bits in the port (512-cell cities)
        std::uint16_t departureX = 0, departureZ = 0;  // +0 the 0x2c520000 marker's cell (wormhole bit 4)
        std::uint16_t arrivalX = 0, arrivalZ = 0;      // +2 the 0x2c530000 marker's cell
        std::uint16_t waterX = 0, waterZ = 0;          // +4 the water cell beside the 0x2c540000 marker, outside the lot
        std::uint8_t type = 0;                         // +8 building property 0x0bd86fd3: 0 passenger, 1 car ferry
        std::uint16_t travelTypes = 0;                 // +0xc
        std::list<FerryTerminalLink> links;            // +0x10
        std::list<FerryNeighborLink> neighborLinks;    // +0x18
        std::uint16_t ridersLast = 0, ridersCurrent = 0;   // +0x20 / +0x22
        std::uint16_t lotX = 0, lotZ = 0;              // +0x24 the lot's cell
        bool reroute = false;                          // +0x26
        std::uint32_t DepartureKey() const { return CellKey(departureX, departureZ); }
        std::uint32_t ArrivalKey() const { return CellKey(arrivalX, arrivalZ); }
    };
    // cISC4TrafficSimulator::FerryRouteInfo (0x34 bytes): one ferry line in use, for the watercraft manager and the query tool. The
    // lots are given as their cells (the host resolves them); a neighbour line has no lot B.
    struct FerryRouteInfo {
        int lotAX = 0, lotAZ = 0, lotBX = -1, lotBZ = -1;
        std::uint32_t type = 0;
        std::uint16_t abLastA = 0, abLastB = 0, baLastA = 0, baLastB = 0;
        bool neighbor = false;
        int neighborX = -2, neighborZ = -2;
        std::vector<std::uint8_t> routeAB, routeBA;
    };
    void DoFerryTerminalActivated(ITrafficLot* lot);                 // 0x00723620
    void RouteAndLinkTerminals(FerryTerminal& a, FerryTerminal& b);  // 0x0071BE50
    void RouteTerminalToNeighbor(FerryTerminal& terminal, int x, int z);   // 0x0071C0C0
    bool GetWaterRoute(int x0, int z0, int x1, int z1, std::vector<std::uint8_t>& route);   // i386 0x0005281c
    const std::vector<std::uint8_t>* GetFerryRouteBetweenTiles(int x1, int z1, int x2, int z2) const;   // slot 29
    void GetAllFerryRoutes(std::list<std::vector<std::uint8_t>>& out) const;                            // slot 30
    void GetFerryRoutesInUse(std::list<FerryRouteInfo>& out) const;                                     // slot 31
    const std::list<FerryTerminal>& FerryTerminals() const { return ferryTerminals_; }
    const FerryTerminal* FerryTerminalByDeparture(int x, int z) const;
    const FerryTerminal* FerryTerminalByArrival(int x, int z) const;
    std::uint32_t FerryRiderTotal() const { return ferryRiderTotal_; }
    void SetFerryRiderTotal(std::uint32_t riders) { ferryRiderTotal_ = riders; }   // inspection for the tests
    cSC4WaterPathFinder* WaterPathFinder() const { return waterPathFinder_; }
    void DoLotActivated(ITrafficLot* lot);                         // 0x00723AF0
    void DoLotDeactivated(ITrafficLot* lot);                       // 0x0071E2F0
    void UpdateIntersectionData();                                 // 0x0071B9A0
    bool RealisticJunctions() const { return realisticJunctions_; }
    bool Roundabout(int x, int z) const;                           // port (mod "realistic"); false with the mod off
    void InsideRingChanged(int x0, int z0, int x1, int z1);        // port (mod "realistic"): a lot came or went on these cells
    // port (mod "realistic"): the levels of a bridge cell, west-east and north-south; null on every other cell
    const std::array<BridgeLevel, 2>* BridgeLevels(int x, int z) const;
    std::string HighwayKind(int x, int z) const;                   // "Highway ramp, 1 lane, 1,200" and the like; else ""
    bool ConfirmRoute(const std::vector<std::uint8_t>& route) const;   // 0x0070E320
    class HomeGraph;
    // 0x00719910: mode 0 outbound, 1 return leg, 2 both directions. With `own` (a home in a batch) the cars and the jobs go into that
    // home's note and nothing else changes.
    void ApplyRoute(const std::vector<std::uint8_t>& route, std::uint32_t count, const SC4RectInt32& sourceRect, int destX, int destZ,
                    int mode, std::uint8_t type, HomeGraph* own = nullptr);
    std::uint32_t CycleState() const { return cycleState_; }
    std::uint32_t Processed() const { return processed_; }   // the current search or confirm phase's count (tests)
    std::uint64_t SearchNodes() const;                        // the path finders' expanded nodes, summed (SearchPhase's work)
    // port (pace): a search slice ends once its work is spent (the original has no search count, so no floor)
    static bool SearchSliceSpent(std::int64_t work) { return work <= 0; }
    void SetBatchHomesForTest(std::size_t homes) { batchHomes_ = homes; }
    void SetUnitsPerSlice(int units) { unitsPerSlice_ = units < 1 ? 1 : units; }

    cSC4SimGrid<std::uint8_t>* GetCongestionMap() const { return congestionMap_; }          // slot 10
    cSC4SimGrid<std::uint8_t>* GetAirPollutingTrafficMap() const { return airMap_; }        // slot 8
    cSC4SimGrid<std::uint8_t>* GetCommercialTrafficMap() const { return commercialMap_; }   // slot 9
    cSC4SimGrid<std::uint8_t>* GetTripLengthMap() const { return tripLengthMap_; }          // slot 13
    cSC4SimGrid<float>* GetVolumeMap(int network) const { return unsigned(network) < 6 ? volume_[network] : nullptr; }
    // One statistics row (§4.9): average volume/capacity, congested cells, the busiest cell and its ratio, records counted.
    struct TrafficStatsRow { float average = 0; std::uint32_t congested = 0; int maxX = 0, maxZ = 0; float max = 0; std::uint16_t records = 0; };
    const std::array<TrafficStatsRow, 14>& PublishedStats() const { return statsPublished_; }
    // port: the road cells of the last whole pass since the city was opened, and those above 1, 1.5, 2 and 3 times capacity (not saved; zeros without the mod "realistic")
    const std::array<std::uint32_t, 5>& RoadLoads() const { return roadLoads_; }
    // port (mod "realistic", the passing cars): a cell's load as the walk last wrote it, this round's or the last one's cell by cell (its
    // peak of volume / capacity over what is on the cell, in the save); a road rebuilt on the cell keeps the old figure until the walk
    // reaches it. 0 off the map and on a highway bridge, where the one figure stands for both levels
    float PeakLoad(int x, int z) const;
    // and the share of full speed the trip search's road curve gives at a load, not below `floor`, not above 1
    float RoadSpeedShare(float load, float floor) const {
        return std::clamp(1.0f / CongestionCurve(true).GetOutputValue(load), std::min(floor, 1.0f), 1.0f);
    }
    // The statistics of the transit switches by kind (bit k of the switch's flags: 0 bus, 1 train, 2 subway, 3 elevated,
    // 4 monorail, ...): the switch cells counted, their average share of capacity in use and the cell using the least.
    struct TransitSwitchStatsRow { std::uint16_t count = 0; float average = 0; int x = 0, z = 0; float lowest = 1.01f; };
    const std::array<TransitSwitchStatsRow, 12>& PublishedSwitchStats() const { return switchStatsPublished_; }
    float AverageCarCommute() const { return avgCarCommute_; }
    std::uint32_t PassTotal() const { return passTotal_; }
    void SetPassTotal(std::uint32_t trips) { passTotal_ = trips; }   // inspection for the tests (the last cycle's trip count)
    std::uint32_t Days() const { return days_; }                      // the search phase's day count (tests)
    std::uint32_t DayIndex() const { return dayIndex_; }              // the days of the phase that are over (tests)
    std::uint32_t Total() const { return total_; }                    // the phase's searches in all (tests)
    void PhaseCell(int& x, int& z) const;                             // the source at work in states 15 - 18, as the record holds it
    // tests: a loaded record holding this cycle position, as Read would keep it for DoPostCityInit
    std::size_t LoadedDensityCapacityForTest() const { return loaded_.edgeDensities.capacity(); }
    void SetLoadedCycleForTest(std::uint32_t state, std::uint32_t days, std::uint32_t total, std::uint32_t dayIndex, std::uint32_t processed,
                               std::uint32_t split = 0) {
        loaded_.passCounters[9] = split;
        loaded_.valid = true; loaded_.state = state; loaded_.days = days; loaded_.total = total; loaded_.dayIndex = dayIndex; loaded_.processed = processed;
    }
    const std::array<std::uint32_t, 3>& CommutersAttempted() const { return attempted_; }
    const std::array<std::uint32_t, 3>& CommutersRouted() const { return routed_; }
    const std::array<std::uint32_t, 9>& TravelTypeCounts() const { return typeCountsPublished_; }
    std::uint32_t CellCount(int type) const { return unsigned(type) < 13 ? cellCounts_[type] : 0; }
    std::uint8_t DestinationByte(int x, int z) const;
    std::uint32_t FreeDestinations(int k) const { return unsigned(k) < 4 ? std::uint32_t(connectionCounts_[k]) : 0; }

    // ---- subnetworks (lots hold property 0x2a4f9c74 with the ids of the subnetworks they touch) ----
    void ClearSubnetworks();                                        // 0x100082bf4: next id back to 1, every cell id to 0
    // traffic-network.md §4.11 (UpdateSubnetworks 0x007183B0, work state 12): label the car network's (cell, entry side) states by
    // flood fill from the seeds; §4.12 (UpdateSubnetworkInfo 0x00716180, state 13): each lot's subnetworks (property 0x2a4f9c74),
    // their populations and trip capacities, plus the neighbour connections, published at the end. UpdateSubnetworks runs
    // whole; UpdateSubnetworkInfo walks the cells in slices of the daily step's time (false: not finished), or whole.
    void UpdateSubnetworks();
    void FloodSubnetwork(int x, int z, int entry);
    bool UpdateSubnetworkInfo(const cSC4LimitTimer& timer);
    void UpdateSubnetworkInfo();
    // Output order is first-found; the original's hash-set order is unspecified.
    void GetSubnetworksForLot(const cISCPropertyHolder* lot, std::vector<std::uint32_t>& out) const;
    // port (mod "realistic"): no number yet for a lot beside a numbered road, as one built since the last UpdateSubnetworkInfo
    bool AwaitsNumber(const cISCPropertyHolder* lot, const TrafficCellRect& rect) const;
    void GetSubnetworksInRectangle(const TrafficCellRect& rect, std::vector<std::uint32_t>& out) const;
    void GetSubnetworksInRegion(const TrafficCellRegion& region, std::vector<std::uint32_t>& out) const;
    bool AreLotsConnected(const cISCPropertyHolder* a, const cISCPropertyHolder* b) const;
    std::uint32_t GetConnectedOccupantCount(const cISCPropertyHolder* lot, std::uint32_t occupantType) const;
    std::uint32_t GetConnectedDestinationCount(const cISCPropertyHolder* lot, int destinationType) const;
    void GetOccupantCountForAllSubnetworks(std::uint32_t occupantType, std::vector<std::uint32_t>& out) const;
    std::vector<SubnetworkInfo>& WorkingSubnetworks() { return workingSubnetworks_; }       // +0xa8
    // WorkOnUpdateSubnetworkInfo's tail: the finished working vector replaces the published one.
    void PublishSubnetworks() { subnetworks_ = workingSubnetworks_; }
    std::vector<SubnetworkInfo>& Subnetworks() { return subnetworks_; }                      // +0xc0
    std::uint16_t NextSubnetworkId() const { return nextSubnetworkId_; }

    // ---- travel strategy percentages (4 wealth classes x 3 strategies, percent bytes) ----
    void GetTravelStrategyPercentages(unsigned wealth, std::vector<SC4Percentage>& out) const;
    const std::array<std::uint8_t, 12>& TravelStrategyBytes() const { return travelStrategies_; }

    // ---- accessors ----
    static constexpr std::uint32_t GetSimulatorType() { return kTrafficSimulatorType; }
    float GetTripScale() const { return tunables_.tripScale; }
    float GetLongTrip() const { return tunables_.longTrip; }   // port: what the trip length map counts as 255
    // SetupTrip's starting costs of a travel strategy (0, 1, else)
    float* StrategyStartingCosts(int strategy) {
        return strategy == 0 ? tunables_.values_f04.data() : strategy == 1 ? tunables_.values_f28.data() : tunables_.values_ee0.data();
    }
    float GetTripScaleForDisplay() const { return tunables_.tripScaleForDisplay; }
    float GetFreightScalingFactor() const { return tunables_.freightScalingFactor; }
    // §4.9.5: types 0 and 1 have counts; the original reads unrelated members for higher types, the port answers 0
    int GetFerryTerminalCount(unsigned ferryType) const { return ferryType < 2 ? ferryTerminalCount_[ferryType] : 0; }
    void SetFerryTerminalCount(unsigned ferryType, int n) { ferryTerminalCount_[ferryType] = n; }
    int GetLastMonthlyIncome() const { return lastMonthlyIncome_; }
    void SetLastMonthlyIncome(int v) { lastMonthlyIncome_ = v; }
    // x/z packed into one value when the lot-insertion mode is 1, else 0
    std::uint64_t GetDesiredLotInsertionPoint() const { return insertionMode_ == 1 ? insertionPoint_ : 0; }
    void SetDesiredLotInsertion(int mode, std::uint64_t point) { insertionMode_ = mode; insertionPoint_ = point; }
    void InvalidateIntersectionData(int x0, int z0, int x1, int z1);
    bool IntersectionDirty() const { return intersectionDirty_; }
    void GetIntersectionDirtyRect(int& x0, int& z0, int& x1, int& z1) const { x0 = dirtyX0_; z0 = dirtyZ0_; x1 = dirtyX1_; z1 = dirtyZ1_; }

    static const std::array<std::uint8_t, 9> kTravelModeToTransitNetwork;

private:
    NetworkInfo* FindNetworkInfo(int networkType, int x, int z) const;
    bool OneWayRing(int x0, int z0, int span) const;               // port: the edge of a square is a one-way ring of local road
    std::vector<NetworkInfo>* Cell(int x, int z) const;

    ITrafficHost* host_;
    cRZRandom* random_;
    std::uint32_t refCount_ = 0;                        // COM refcount (shared by the three sub-objects)
    TrafficTunables tunables_;
    cSC4ResponseCurve congestionToInverseSpeed_, keptCongestion_;   // the second is empty without the mod "realistic"
    cSC4ResponseCurve curveF78_, fundingCurve_, accidentByCongestion_, accidentByCapacity_;
    std::array<bool, 9> travelTypeAffectedByTraffic_{};
    int lastX_ = -1, lastZ_ = -1;
    mutable std::vector<std::vector<std::vector<NetworkInfo>>> grid_;
    struct EdgeDensityKeyHash { std::size_t operator()(std::uint64_t key) const; };   // the original's key within 256 x 256
    std::unordered_map<std::uint64_t, TrafficEdgeDensity, EdgeDensityKeyHash> edgeDensities_;
    std::unordered_map<std::uint32_t, TransitSwitch> transitSwitches_;
    std::unordered_map<std::uint32_t, TunnelInfo, CellKeyHash> tunnels_;   // +0xd4 hash_map<u16 portal cell, TunnelInfo> (traffic-network.md §2.5); CellKey
    std::vector<std::uint32_t> switchIds_;      // empty, or one per cell, x * CellTableSide() + z (the original: 0x10000, (x << 8) | z); 0 = no switch
    std::vector<std::uint8_t> switchModes_;
    std::uint32_t nextSwitchId_ = 1;

    std::list<TransitStationRecord> transitStations_;   // +0x1e8
    TrafficEdgeDensity emptyEdgeDensity_{};
    std::uint16_t nextSubnetworkId_ = 1;                 // +0xa4
    std::vector<SubnetworkInfo> workingSubnetworks_, subnetworks_;   // +0xa8, +0xc0

    CellSet healthyRoads_, damagedRoads_, healthyRail_, damagedRail_;
    std::uint32_t roadPotholeTotal_ = 0, railPotholeTotal_ = 0;
    int roadPotholeCount_ = 0, railPotholeCount_ = 0;
    float roadFundingAccum_ = 0, railFundingAccum_ = 0;
    short statRoadPotholes_ = 0;

    StrikeState strikeState_ = kStrikeNone;
    int strikeDays_ = 0;
    std::int64_t strikeEligible_ = 0;
    bool strikeActive_ = false;
    float statsRoadFunding_ = 0.0f, statsMassTransitFunding_ = 0.0f;
    float strikeChance_ = 0;
    BudgetCounters counters_;

    std::array<std::uint8_t, 12> travelStrategies_{};
    std::array<int, 3> ferryTerminalCount_{};
    std::list<FerryTerminal> ferryTerminals_;                                   // +0x110
    std::unordered_map<std::uint32_t, std::list<FerryTerminal>::iterator, CellKeyHash> ferryDepartures_, ferryArrivals_;   // +0xe8 / +0xfc (CellKey)
    cSC4WaterPathFinder* waterPathFinder_ = nullptr;                            // +0x118
    std::list<FerryTerminal>::iterator ferryPass_, ferryPassOther_;             // +0x11c / +0x120 (WorkOnFerryRoutes)
    std::vector<std::pair<int, int>> ferryNeighborCells_;                       // +0x124 the type-9 connection cells of this pass
    std::size_t ferryNeighborNext_ = 0;                                         // +0x130
    int ferryPassStep_ = 0;                                                     // +0x134: 0 next terminal, 1 terminals, 2 neighbours
    std::uint32_t ferryRiderTotal_ = 0;                                         // +0x454
    bool ferryPassValid_ = false;                                               // the pass iterators point into the list
    FerryTerminal* FerryByDeparture(int x, int z);
    FerryTerminal* FerryByArrival(int x, int z);
    void RemoveFerryTerminal(const SC4RectInt32& lotRect);                      // §4.9.4 (in DoLotDeactivated)
    void EnterFerryState();                                                     // §4.9.3 / §4.12.2: entering cycle state 19
    void RestartFerryPass();                                                    // DoPostCityInit in a saved state 19
    bool WorkOnFerryRoutes(int& units);                                         // 0x0071DC90 (true: the pass finished)
    void WriteFerryTerminals(cIGZOStream& stream, std::uint32_t version) const;   // the record's version decides the fields
    void InitWaterPathFinder();
    void ShutdownWaterPathFinder();
    int lastMonthlyIncome_ = 0;
    int insertionMode_ = 0;
    std::uint64_t insertionPoint_ = 0;
    bool intersectionDirty_ = false;
    bool realisticJunctions_ = false;   // port: ITrafficHost::RealisticJunctions, not saved
    // port (mod "realistic"): highway ramps and bridges. The levels' cars are not saved: SumBridge finds them again.
    bool highwayRules_ = false;
    std::unordered_map<std::uint32_t, std::array<BridgeLevel, 2>> bridges_;   // by CellKey
    float RoadInverseCapacity(const NetworkInfo& info) const;
    void SetHighwayCell(cSC4NetworkOccupant& piece, int x, int z, NetworkInfo& info);
    void SumBridge(int x, int z, std::array<BridgeLevel, 2>& levels) const;
    int dirtyX0_ = 0, dirtyZ0_ = 0, dirtyX1_ = 0, dirtyZ1_ = 0;

    // neighbour connections: the four border tables, the pool map and its default pool
    std::array<std::vector<TrafficNeighborConnection>, 4> neighborConnections_;   // +0xf0, +0x108, +0x120, +0x138
    std::map<std::uint16_t, cSCPropertyHolder> neighborPools_;                    // +0x150
    cSCPropertyHolder defaultNeighborPool_;                                       // +0x168
    bool defaultNeighborPoolValid_ = false;
    std::array<int, 4> connectionCounts_{};                                       // +0x31c: cells per lane group
    std::array<int, 4> tripCapacityTotals_{};                                     // +0x32c: destination capacity per group
    std::vector<TrafficCellConnections> cellConnections_;                         // +0x98, fixed 0x10000 cells (port: CellTableSide() squared)
    DestinationMap cellTripFlags_;                                                // +0x80, [x + 1][z + 1]
    StandardTripParams tripParams_;                                               // +0xa70

    // ---- the live simulator ----
    class PathGraph;
    class LowerGraph;   // port: realistic.countlower
public:
    struct OutOfWork { std::array<std::uint64_t, 3> searched{}, failed{}; };   // port: the city's own homes, by wealth
private:
    friend class PathGraph;
    PathGraph* graph_ = nullptr;   // owned (TrafficCycle.cpp)
    cSC4PathFinder* pf_ = nullptr;      // outbound
    cSC4PathFinder* pf2_ = nullptr;     // return leg
    // port (route batches): homes searched against a city that stands still, then entered one after another (TrafficCycle.cpp)
    static constexpr std::size_t kBatchHomes = 256;
    std::size_t batchHomes_ = kBatchHomes;
    // the longest rest a load leaves standing, in days: what a batch of kBatchHomes homes is worth with 12 trips each (4 types x
    // 3 strategies, before any split) at 18 searches a day, the slowest pace
    static constexpr std::uint64_t kLongestRest = kBatchHomes * 12 / 18;   // 170
    static constexpr int kBatchRounds = 4;
    // times the searches a day of a city without batches: up to 512 cells wide 2 (a round takes half as many days), above it 1
    int BatchPace() const { return cellsX_ > 512 ? 1 : 2; }
    struct HomeSearch;
    struct Finders { PathGraph& graph; cSC4PathFinder& out; cSC4PathFinder& back; HomeGraph* own = nullptr; };
    HomeGraph* homeGraph_ = nullptr;   // owned; there is one while the mod is on
    std::vector<HomeGraph*> moreGraphs_;   // owned; for the other cores, made when a batch first needs them
    // each graph keeps the size its largest search needed until the city closes (about 1.6 MB at 1024 before it grows)
    bool batchRightHand_ = true, batchCarpool_ = false;   // what the searches of a batch would ask live objects for
    std::uint64_t batchNodes_ = 0;
    // the log of searches one after another (SC4_TRAFFICDEBUG), as the batch line has it: since the last line
    struct OneByOne { std::size_t homes = 0, searches = 0; std::int64_t work = 0; std::chrono::steady_clock::duration all{}, search{}, applied{}; };
    OneByOne oneByOne_;
    bool homeSearched_ = false;   // for its count of homes: the source at work had a search
    bool DayQuotaMet() const;                                         // §3.3: today's share of the phase is done
    // a round's days, from what it began with, and how many of them the searches done are worth
    std::uint64_t BatchRound() const { return std::max<std::uint32_t>(1, (total_ - passCounters_[9]) / (18 * BatchPace())); }
    std::uint64_t BatchShare() const { return total_ == 0 ? 0 : processed_ * BatchRound() / total_; }
    bool SearchBatches(std::int64_t& work);                           // state 18 with the mod; false: not finished today
    std::int64_t SearchBatch();                                       // the next batch, whole; its work as without batches
    void SearchHome(HomeGraph& graph, HomeSearch& home);              // one home, into its note only
    bool StillFits(const HomeSearch& home) const;                     // its jobs have not been taken since
    void EnterHome(HomeSearch& home);                                 // the note into the city
    static std::uint32_t BatchOrder(int x, int z);                    // the homes' order in a round
    bool initialized_ = false;
    std::uint32_t cycleState_ = 0;
    int unitsPerSlice_ = 64;
    // port (pace, SearchPhase): a search slice's work, in expanded path-finder nodes, per unit of the slice (64 units: 36,480,
    // the original's 4 ms at ~110 ns a node), and what one search costs besides its nodes (~6 us)
    static constexpr std::int64_t kSearchWorkPerUnit = 570;
    static constexpr std::int64_t kSearchOverhead = 55;
    // port (pace, ConfirmTripsPhase): the confirm slice's work per unit of the slice (64 units: 36,480), and what it is spent on: per
    // source (its traffic refresh), per trip, and per two route bytes each route walk (ConfirmRoute, ApplyRoute) reads. At 190 a slice did
    // 570-830 routed trips in OCB-D1 (the original: up to 1,670 in one call) and a fresh city's pass (~3,560 sources) took 2-3 slices, not 1
    static constexpr std::int64_t kConfirmWorkPerUnit = 570;
    static constexpr std::int64_t kConfirmSourceWork = 4;
    static constexpr std::int64_t kConfirmTripWork = 2;
    std::int64_t sliceWorkLeft_ = 0;   // port: the search work left of a slice a timer stopped (SearchPhase)
    int cellsX_ = 0, cellsZ_ = 0;
    cSC4SimGrid<std::uint8_t>* airMap_ = nullptr;           // 0x89d5c3a2
    cSC4SimGrid<float>* peakVolume_ = nullptr;              // 0x69d5c3ac
    cSC4SimGrid<std::uint8_t>* commercialMap_ = nullptr;    // 0xcabd2925 (tract 4)
    cSC4SimGrid<std::uint8_t>* commercialWork_ = nullptr;   // 0xcabd2926
    // port: CreateMaps' table of the densities, one entry per cell: morning and evening road sum, then the same of the larger
    // of travel types 7 and 8. Empty outside a pass.
    std::vector<std::array<std::uint16_t, 4>> mapDensities_;
    std::size_t mapBucket_ = 0, mapBuckets_ = 0;   // how far edgeDensities_ is read into it, of how many buckets
    void DropMapDensities() { decltype(mapDensities_)().swap(mapDensities_); }   // the memory too, not only the entries
    cSC4SimGrid<std::uint8_t>* tripLengthMap_ = nullptr;    // 0x69d5c3bf
    std::array<cSC4SimGrid<float>*, 6> volume_{};           // 0x69d5c3e0 + n
    cSC4SimGrid<std::uint8_t>* congestionMap_ = nullptr;    // 0x69d5c402
    cSC4SimGrid<float>* peakRatio_ = nullptr;               // 0x69d5c40e
    std::array<std::uint32_t, 13> cellCounts_{};            // per network type (§3.6)
    double incomeAcc_ = 0, feeAcc_ = 0;
    std::uint32_t cycleStartDate_ = 0;                      // StartRecalc's sim date (saved; 0 until the first cycle starts)
    float transitIncome_ = 0, tollIncome_ = 0;
    std::array<std::uint32_t, 3> attempted_{}, routed_{};
    float carLenSum_ = 0, freightLenSum_ = 0;
    std::uint32_t carLenCount_ = 0, freightCount_ = 0;
    float avgCarCommute_ = 0;
    std::uint8_t freightByte_ = 0;
    std::array<std::uint32_t, 9> typeCountsBuilding_{}, typeCountsPublished_{};
    std::uint32_t passTotal_ = 0, processed_ = 0, dayIndex_ = 0, total_ = 0, days_ = 0, toReRoute_ = 0, toSearch_ = 0;
    std::array<std::uint32_t, 10> passCounters_{};
    std::uint8_t rerouteBucket_ = 0;
    int lastDayOfMonth_ = -1;
    std::uint32_t strategyBucketCounter_ = 0, strategyBucket_ = 0;
    std::multimap<std::uint32_t, std::pair<int, int>> strategyBuckets_;
    std::vector<std::unique_ptr<ITrafficLot>> sources_;     // the traffic-source snapshot (lots; neighbour connections: none yet)
    std::size_t sourceIndex_ = 0;
    bool continueSearch_ = false;   // known limit: not saved, so after a load between a split's halves the rest is searched anew
    std::array<TrafficStatsRow, 14> statsWork_{}, statsPublished_{};
    std::array<std::uint32_t, 5> roadLoadsWork_{}, roadLoads_{};
    std::uint32_t roadCapacityWork_ = 0, roadCapacity_ = 0;   // port: the road cells that have a capacity, counted with them
    // port (mod "realistic"), none of it saved
    CommuteNote TallyCommuters(const std::list<cSC4TripData>& trips) const;
    CommuteNote LastCommute(ITrafficLot& lot, unsigned& wealths) const;   // the note; without one, the groups as they are
    void NoteCommute(ITrafficLot& source, const std::list<cSC4TripData>& trips);
    void CountLower(ITrafficLot& source, const std::list<cSC4TripData>& trips, CommuteNote& note);
    bool countLower_ = false;
    bool secondSearch_ = false;   // port: ITrafficHost::SecondSearch, not saved
    float truckWeight_ = 1.0f;   // road load per truck, derived from the mod setting
    float parkingMinutes_ = 0.0f;   // port: ITrafficHost::ParkingMinutes, not saved
    ParkingTable parking_;          // made from the lots while parking takes time (FillParkingTable)
    void FillParkingTable(ParkingTable& table) const;
    LowerGraph* lowerGraph_ = nullptr;   // owned
    struct ShopMap;     // port: the city as a search for a shop sees it (TrafficCycle.cpp)
    struct Shopping;    // port (mod "realistic", realistic.shoppers): the shoppers' ways and cars, none of it saved
    Shopping* shopping_ = nullptr;   // owned; there is one while shoppers are on
    std::uint32_t round_ = 1;            // rounds begun since the city was opened, and one
    std::uint32_t shareMonth_ = ~0u;     // the month (of 30 days) outOfWork_ was summed in
    OutOfWork outOfWork_;
    std::array<float, 14> statsCompare_{};
    std::array<std::uint32_t, 14> statsCount_{};            // the records behind each working row's sum (+0x6b4, +0x6e8)
    std::array<TransitSwitchStatsRow, 12> switchStatsWork_{}, switchStatsPublished_{};   // +0x578 / +0x31c
    // The cell walk the sliced states share (+0x818): entering states 2, 4, 5, 6, 10 and 13 puts it back at cell (0, 0).
    ScanningIterator scan_;
    void ResetScan();                                // 0x0060C860 (0, 0)
    bool NextScanCell(int& x, int& z);               // the next cell, row by row; false at the end
    // Car accidents (i386 +0x140 / +0x14c / +0x158 / +0x16c): the intersections CreateMaps finds accident-prone this cycle, the
    // list the last finished cycle published, and the real-time clock (seconds) that spaces the monthly checks.
    std::vector<PotentialAccident> accidentProne_, accidentProneFinished_;
    cRZTimer accidentTimer_{cRZTimer::kSeconds};
    std::uint32_t nextAccidentCheck_ = 0;
    bool forceAccidentCheck_ = false;
    bool networkChanged_ = false, subnetworksStale_ = false;

    void EnterState(std::uint32_t state);
    void ResetSources();
    bool ConfirmTripsPhase(std::int64_t work);       // state 16
    // states 17 / 18; port (phase 14): `timer` also ends a slice in a city larger than 256 cells (see the definition)
    bool SearchPhase(bool reRoute, std::int64_t& work, const cSC4LimitTimer* timer = nullptr);
    bool SplitSearchSlices() const;
    std::int64_t ConfirmSourceTrips(ITrafficLot& source);   // 0x0071D920 (port: returns the work spent, ConfirmTripsPhase)
    // One trip's search and its result in the list; a part without room becomes the list's next trip (`goOn`: it is searched from here).
    bool SearchTrip(const Finders& f, const SC4RectInt32& home, std::list<cSC4TripData>& trips, std::list<cSC4TripData>::iterator it, bool& goOn);
    int PerformPathSearch(const Finders& f, const SC4RectInt32& home, cSC4TripData& trip);   // 0x0071C6C0: 1 found, 0 not found
    void SetupTripFor(const Finders& f, const SC4RectInt32& home, cSC4TripData& trip, bool goOn);   // 0x0070EC40
    void ApplyTrip(const cSC4TripData& trip, std::uint32_t count, const SC4RectInt32& home, HomeGraph* own);   // a found trip's routes
    void CompleteTripSourceCalculations(ITrafficLot& source);         // 0x0070F0A0
    bool FinishTripMap(const cSC4LimitTimer& timer);   // state 15 (0x0070FEF0)
    bool CreateMaps(const cSC4LimitTimer& timer);      // state 2 (0x0071A0C0)
    bool CreateFinalMap(const cSC4LimitTimer& timer);  // state 4 (0x0070F460)
    void StartRecalc();                              // state 0
    void FinalCalculations();                        // state 8
    void DumpEdgeDensities();                        // state 7
    bool ReduceEdgeDensities(const cSC4LimitTimer& timer);   // state 6 (0x007110B0)
    void ReduceTransitSwitches();                    // state 3
    void BumpCellCount(int type, bool inserted);
    void NetworkBookkeeping(cSC4NetworkOccupant* occupant, bool inserted);   // §3.6
    void SyncBudgetCounters();
    void RestoreTransitSwitches(std::vector<std::unique_ptr<ITrafficLot>>& lots);   // the saved table and grids become live
    template <class T> cSC4SimGrid<T>* MakeGrid(std::uint32_t id, int tract);
    template <class T> void AdoptSavedGrid(cSC4SimGrid<T>*& member, std::uint32_t id);   // Init keeps what Read loaded
    // §3.5: the record's cycle position and accumulators, kept by Read (which runs before Init) for DoPostCityInit to resume from
    struct LoadedCycle {
        bool valid = false;
        std::uint32_t state = 0;
        std::int16_t phaseX = 0, phaseZ = 0;
        std::int8_t scanState = 0;                   // the scanning iterator of the sliced states
        std::int32_t scanX = 0, scanZ = 0;
        std::uint32_t strategyBucketCounter = 0, strategyBucket = 0;
        std::uint32_t processed = 0, dayIndex = 0, total = 0, days = 0, passTotal = 0, toReRoute = 0, toSearch = 0;
        std::array<std::uint32_t, 10> passCounters{};
        std::array<std::uint32_t, 3> jobCapacity{}, attempted{}, routed{};
        float carLenSum = 0, freightLenSum = 0;
        std::uint32_t carLenCount = 0, freightCount = 0;
        std::array<std::uint32_t, 9> typeCountsPublished{}, typeCountsBuilding{};
        std::vector<std::pair<std::uint64_t, TrafficEdgeDensity>> edgeDensities;   // EdgeDensityKey: 41 bits in a city wider than 256 cells
        std::vector<std::pair<std::uint16_t, cSCPropertyHolder>> pools;   // capacities and arrivals per neighbouring city
        std::vector<std::vector<std::uint8_t>> destinations;                // the destination map, [x + 1][z + 1]
        std::array<std::uint32_t, 4> freeDestinations{};
        // The transit switch table with each switch's building, and the two grids over the switches' cells; DoPostCityInit
        // makes them live (RestoreTransitSwitches).
        struct SavedSwitch { std::uint32_t id = 0; cRetainedReference building; TransitSwitch entry; };
        std::vector<SavedSwitch> switches;
        cRetainedReference switchModeGrid, switchIdGrid;
        std::uint32_t nextSwitchId = 1;
        std::uint8_t continueSearch = 0;             // +0x880: only read and written, never used (the live flag is +0x881)
        // Every grid the record referenced (Init adopts the ones the port models, by instance id).
        std::vector<cRetainedReference> grids;
        // Fields the port does not model, written back as the file had them (traffic-simulator.md §6.1: "an internal
        // counter that FreeCity4 writes back unchanged"). A city that never came from a file writes what Init makes.
        cRetainedReference unusedGrid, roadsDepartment, transitDepartment;   // 0x69d5c3fa; the two budget departments
        std::uint32_t scanStep = 1;
        std::array<std::int32_t, 4> scanRect{};
        std::array<std::int8_t, 2> lotIteratorStates{};
        std::array<std::int32_t, 7> lotIterator{};
        std::uint8_t searchFlag = 0;                 // the bool after continueSearch
        float searchValue = 0;
        std::uint32_t searchWord = 0;
        std::array<std::uint32_t, 4> searchWords{};
        std::uint8_t searchByte = 0;
        std::uint32_t searchWord2 = 0;
        std::array<std::int32_t, 4> searchInts{};
        std::array<std::uint32_t, 27> searchTable{};   // 3 x 9, rows zero-filled to 9
        std::array<std::uint8_t, 2> searchFlags{};
        std::array<std::uint32_t, 3> unusedWords{};
        struct StatsTail { float a = 0, b = 0; std::uint8_t flag = 0; float c = 0; };
        std::array<StatsTail, 2> statsTails{};       // published set, working set
        std::uint16_t workingPotholes = 0;
        std::uint8_t workingTail = 0;
    } loaded_;
    void ResumeLoadedCycle();                        // §3.5 steps 11-13
    std::vector<std::uint8_t> savedCongestion_, savedTripLength_;   // the file's maps as loaded (SC4_TRAFFICDEBUG scoring)
    void ScoreAgainstSaved();
    void DumpTrips(const char* path);                // SC4_TRAFFICDUMP: every lot's trips, one line each
public:
    // Kit verb `triprect`: the trips of every lot touching the rectangle, with the lot's zone, road access, whether it is a
    // traffic source of the running cycle and the trip-length map at its first cell. Read-only.
    void ReportTripsInRect(std::FILE* out, int x0, int z0, int x1, int z1);
    // The commute mode split of the trips the lots hold now: commuter trips (type 0-2) holding a route (status 0, 1 or 3: the
    // route of their last search), weighted by their counts, per travel type the route used out and back (bit t of the trip's
    // used-types word); also the walk-only and mass-transit totals, and freight. Read-only.
    struct ModeSplit {
        std::uint64_t commuters = 0, routed = 0, walkOnly = 0, transit = 0, freight = 0, unrouted = 0;
        double minutes = 0;   // of all routed commuters' trips to work, in the commute limit's unit
        std::array<std::uint64_t, 9> byType{};
        std::array<std::array<std::uint64_t, 3>, 3> byStrategy{};   // [strategy][0 routed, 1 any transit, 2 car]
    };
    ModeSplit CommuteModeSplit() const;
    // Kit verb parkcount: group the same routed commuters by destination job density and outbound arrival mode. Read-only.
    void ReportParkCount(std::FILE* out, const char* label) const;
    // Kit verb parkprobe: the commuters' jobs searched again without parking and with it (see the definition). The city stays.
    void ReportParkProbe(std::FILE* out, const char* label, bool walkCar, bool exact);
    void ReportTruckLoad(std::FILE* out, const char* label) const;
    // Kit verb shopprobe: shopping trips searched and summed, nothing put on the roads (see the definition). The city stays.
    void ReportShopProbe(std::FILE* out, const char* label, bool check, int centrePercent, bool kept = false);
    // port (mod "realistic"): the shoppers' line of a home or a shop on the cell; "" without one, and with shoppers off
    std::string ShopperLine(int x, int z);
    // tests: a way with `trips` shoppers goes into the table as a search would put it there
    void SetShopWayForTest(const SC4RectInt32& home, const SC4RectInt32& shop, int shopX, int shopZ, const std::vector<std::uint8_t>& there,
                           const std::vector<std::uint8_t>& back, std::uint32_t trips);
    // a car route against the search's turn rule
    bool TurnsAgainstRule(const std::vector<std::uint8_t>& route, int& x, int& z, bool* unchecked = nullptr) const;
    // port (mod "realistic"): who has no job, from each home's last finished search (sc4/CommuteNote.h); nothing with the mod off.
    // The share's sums are made anew once a month, after a round's searches, or with `renew`.
    const OutOfWork& OutOfWorkShare(bool renew = false);
    bool OutOfWorkCounts(int x, int z, std::uint32_t& searched, std::uint32_t& failed);
    std::string OutOfWorkLine(int x, int z);   // the query's line for the home on the cell; "" for anything else
    std::string ParkingLine(int x, int z);     // likewise for a place of work: how hard parking is there; "" where it takes no time
    // Kit verb `outofwork`: the counts, or with `homes` the line of every home whose lot touches the rectangle. Changes nothing.
    void ReportOutOfWork(std::FILE* out, int year, const SC4RectInt32* homes);
    // The first LIMIT routed commuter trips the lots hold, each searched again with SetupTrip's commuter settings toward its own
    // destination by a separate path finder: how many come out with the same travel types and the same route. Changes nothing.
    struct RouteParityResult {
        std::uint32_t compared = 0, notFound = 0, sameTypes = 0, sameRoute = 0, savedWalkOnly = 0, oursWalkOnly = 0;
        double lengthDiff = 0, signedDiffSame = 0;   // summed |ours - stored|, and ours - stored over the same-type trips
        std::vector<std::string> mismatches;   // the first travel-type mismatches, one line each
    };
    RouteParityResult RouteParity(std::uint32_t limit);
};

}  // namespace sc4
