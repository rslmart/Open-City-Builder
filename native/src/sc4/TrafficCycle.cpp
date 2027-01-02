// cSC4TrafficSimulator, the live half: Init / Shutdown, the network model rebuild over the city's network pieces, the daily work
// cycle (trips -> path searches -> routes -> maps), the monthly pass and the lot activation bookkeeping. Written to the OpenSC4
// behaviour specs traffic-simulator.md, traffic-network.md and pathfinder.md (Windows 1.1.641 addresses in the comments).
//
// Not modelled yet (PARTIAL): ferries and water routes (cycle state 19). The save record of a city file is replayed as it was read
// (TrafficSimulator.cpp), a new city writes the original's fresh record.
#include "sc4/NamSettings.h"
#include "platform/DetTrace.h"
#include "platform/SimClock.h"
#include "platform/SimProfile.h"
#include "sc4/TrafficSimulator.h"
#include "sc4/RandomIterator.h"
#include "platform/Unwired.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>

#include "jobs/ParallelFor.h"
#include "sc4/Lot.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/NetworkTunnelOccupant.h"
#include "sc4/PathFinder.h"
#include "sc4/ParkCount.h"
#include "sc4/PathInfo.h"
#include "sc4/SCProperty.h"
#include "sc4/cSC4SimGrid.h"

namespace sc4 {

namespace {

constexpr int kNetworkOfType[9] = {0, 1, 1, 2, 1, 2, 3, 4, 5};      // net(t)
constexpr int kTruckTravelType = 4;
constexpr std::uint32_t kPathTypeOfNetwork[6] = {2, 1, 3, 4, 6, 7};  // pt(n)
// SetConnection 0x0070EAB0 marks the next cell's prior-car word for the car network's travel types; NAM.dll (hook 0070eae7)
// for every multi-level travel type: car, bus, passenger train, truck, freight train, elevated train, monorail.
bool PriorMarks(int t) {
    if (const native::NamSettings* nam = native::NamOn(); nam && nam->verticalPathSeparation) return t != 0 && t != 6;   // not walking, not the subway
    return kNetworkOfType[t] == 1;
}
// Network types that take part in traffic (all but pipes and power lines) and the transit networks each carries.
constexpr bool kTakesPart[13] = {true, true, true, true, false, false, true, true, true, true, true, true, true};
constexpr std::uint8_t kTransitMask[13] = {3, 4, 2, 3, 0, 0, 3, 8, 0x10, 0x20, 3, 3, 2};
// NAM.dll's dual network transit (default off; Windows table 00ab3174): roads, streets and avenues also carry light rail, rail
// also carries monorail.
std::uint8_t TransitMaskOf(int k) {
    if (const native::NamSettings* nam = native::NamOn(); nam && nam->dualNetworkTransit) {
        if (k == 0 || k == 3 || k == 6) return std::uint8_t(kTransitMask[k] | 0x10);
        if (k == 1) return std::uint8_t(kTransitMask[k] | 0x20);
    }
    return kTransitMask[k];
}
constexpr std::uint32_t kNext[20] = {16, 14, 4, 7, 5, 11, 10, 6, 0, 0, 12, 3, 13, 19, 15, 2, 17, 18, 15, 8};
constexpr int kSideX[4] = {-1, 0, 1, 0}, kSideZ[4] = {0, -1, 0, 1};
constexpr std::uint32_t kNetworkFlagNoTraffic = 0x200000, kNetworkFlagBridge = 0x40000;
constexpr std::uint32_t kLotStrategyBucket = 0x691c863c, kLotStrategyDraw = 0x4a611773;
constexpr std::uint32_t kOrdinanceCarpool = 0xa2bf1ddc;
bool HasCommuteRoute(const cSC4TripData& trip);

bool Debug() {
    static const bool on = std::getenv("SC4_TRAFFICDEBUG") != nullptr;
    return on;
}

// The time for the log only: not the clock a fixed-step run counts, and not read at all without the log.
std::chrono::steady_clock::time_point LogClock() { return Debug() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}; }

// The road type of a piece on transit network n (traffic-network.md §4.4), -1 for none; with `sides`, of its roads at one of those sides.
int RoadTypeOf(const cSC4NetworkOccupant& piece, int n, std::uint32_t sides = 0) {
    int type = -1;
    for (int k = 0; k < 13; ++k) {
        if (!((TransitMaskOf(k) >> n) & 1) || !piece.IsOfType(std::uint32_t(k))) continue;
        if (sides && !(piece.GetActiveEdgesForTypeNoGroup(std::uint8_t(k)) & sides)) continue;
        if (k == 3 && type != -1) continue;
        if (k == 0 && type == 2) continue;
        type = k;
    }
    return type;
}

// round(v): the 1.5 * 2^23 idiom, round half to even
inline std::uint32_t RoundHalfEven(float v) { return std::uint32_t(std::lrintf(v)); }

// One visited cell of a compressed route as the route reader (0x006D64B0 / 0x006D6510) yields it (traffic-simulator.md §4.3).
struct RouteRecord {
    int x = 0, z = 0;
    int type = 0, nextType = 0;
    int entry = -1, exit = -1;   // -1 = none
    bool jumped = false;         // reached by a jump whose token had bit 7 (a ferry or off-map crossing)
};

bool ReadRoute(const std::vector<std::uint8_t>& route, std::vector<RouteRecord>& out) {
    out.clear();
    if (route.size() < 1 + 2 * (WideCells() ? 2u : 1u)) return false;
    struct Step { int x, z, type; bool unit; int dir; bool flag; };
    std::vector<Step> steps;
    std::size_t i = 1;
    int x = GetRouteCellValue(route, i), z = GetRouteCellValue(route, i);   // bytes in the original (CellKey.h)
    steps.push_back({x, z, route[0] & 0x3f, false, -1, false});
    while (i < route.size()) {
        const std::uint8_t token = route[i];
        if (token & 0x40) {
            if (i + 1 >= route.size()) break;
            const int type = token & 0x3f, count = route[i + 1];
            const std::size_t bytes = std::size_t((count + 3) / 4);
            if (i + 2 + bytes > route.size()) break;
            for (int k = 0; k < count; ++k) {
                const int code = (route[i + 2 + std::size_t(k / 4)] >> (2 * (k % 4))) & 3;
                x += kSideX[code];
                z += kSideZ[code];
                steps.push_back({x, z, type, true, code, false});
            }
            i += 2 + bytes;
        } else {
            if (i + 2 * (WideCells() ? 2 : 1) >= route.size()) break;
            std::size_t at = i + 1;
            x = GetRouteCellValue(route, at);
            z = GetRouteCellValue(route, at);
            steps.push_back({x, z, token & 0x3f, false, -1, (token & 0x80) != 0});
            i = at;
        }
    }
    out.resize(steps.size());
    int carriedEntry = -1;
    for (std::size_t k = 0; k < steps.size(); ++k) {
        RouteRecord& r = out[k];
        r.x = steps[k].x;
        r.z = steps[k].z;
        r.type = steps[k].type;
        r.jumped = steps[k].flag;
        r.entry = k == 0 ? -1 : carriedEntry;
        if (k + 1 == steps.size()) {
            r.nextType = r.type;
            r.exit = -1;
            break;
        }
        const Step& next = steps[k + 1];
        r.nextType = next.type;
        if (next.unit) {
            r.exit = next.dir;
            carriedEntry = (r.exit + 2) & 3;
        } else {
            int dx = std::int16_t(next.x - r.x), dz = std::int16_t(next.z - r.z);
            if (dx != 0 && dz != 0) {
                if (std::abs(dx) <= std::abs(dz)) dx = 0;
                else dz = 0;
            }
            if (std::abs(dx) >= 2) r.exit = dx > 0 ? 2 : 0;
            else if (dx != 0) {
                // dx = +-1: no exit, and this cell's entry is blanked; the entry it arrived with carries over the jump
                r.exit = -1;
                carriedEntry = r.entry;
                r.entry = -1;
                continue;
            } else r.exit = dz <= -2 ? 1 : 3;
            carriedEntry = (r.exit + 2) & 3;
        }
    }
    return true;
}

// The side a route's first cell is entered through, which a compressed route does not say: from the lot the leg starts at.
int FirstEntry(const RouteRecord& first, const SC4RectInt32& origin) {
    return first.x < origin.x0 ? 2 : first.x > origin.x1 ? 0 : first.z < origin.z0 ? 3 : 1;
}

}  // namespace

// ---- the path finder's view of the network model ------------------------------------------------------------------------------

class cSC4TrafficSimulator::PathGraph : public IPathFinderHost {
public:
    explicit PathGraph(cSC4TrafficSimulator& sim) : s_(sim) {}
    int CityWidthInCells() override { return s_.cellsX_; }
    int CityDepthInCells() override { return s_.cellsZ_; }
    float TripScaleForDisplay() override { return s_.tunables_.tripScaleForDisplay; }
    std::uint32_t TripCapacityLimit() override { return 0; }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder* holder, std::uint32_t kind) override {
        return holder ? GetTripCapacity(holder, kind + 4) : 0;
    }
    bool NeighborConnectionCost(int x, int z, float& cost) override {
        const TrafficNeighborConnection* record = s_.GetTrafficNeighborConnection(x, z);
        cost = record ? record->cost : 0.0f;
        return true;
    }
    bool InCity(int x, int z) const { return unsigned(x) < unsigned(s_.cellsX_) && unsigned(z) < unsigned(s_.cellsZ_); }
    std::uint16_t Connections(int t, int x, int z) override { return InCity(x, z) && t < 9 ? s_.CellConnections(x, z).masks[t] : 0; }
    std::uint16_t Switches(int t, int x, int z) override { return InCity(x, z) && t < 9 ? s_.CellConnections(x, z).switches[t] : 0xffff; }
    std::uint16_t PriorCar(int side, int x, int z) override { return InCity(x, z) ? s_.CellConnections(x, z).priorCar[side & 3] : 0xffff; }
    std::uint8_t Wormhole(int x, int z) override { return InCity(x, z) ? s_.CellConnections(x, z).wormhole : 0; }
    bool Tunnel(int x, int z, int t, int& otherX, int& otherZ, float& cost) override {
        const TunnelInfo* tunnel = s_.TunnelAt(x, z);
        if (!tunnel || unsigned(t) >= 9 || !(tunnel->travelTypes & (1u << t))) return false;
        otherX = tunnel->otherX;
        otherZ = tunnel->otherZ;
        cost = tunnel->cost[std::size_t(t)];
        return true;
    }
    void FerryHops(int x, int z, int t, std::vector<FerryHop>& out) override {
        out.clear();
        const FerryTerminal* terminal = s_.FerryTerminalByDeparture(x, z);
        if (!terminal || unsigned(t) >= 9 || !((terminal->travelTypes >> t) & 1)) return;
        for (const FerryTerminalLink& link : terminal->links) out.push_back({link.arrivalX, link.arrivalZ, 0, 0, link.cost, false});
        for (const FerryNeighborLink& link : terminal->neighborLinks) out.push_back({link.innerX, link.innerZ, link.x, link.z, link.cost, true});
    }
    void FerryArrivals(int offX, int offZ, std::vector<FerryArrival>& out) override {
        out.clear();
        for (const FerryTerminal& terminal : s_.FerryTerminals())
            for (const FerryNeighborLink& link : terminal.neighborLinks)
                if (link.x == offX && link.z == offZ) out.push_back({terminal.arrivalX, terminal.arrivalZ, terminal.travelTypes, link.cost});
    }
    bool CellNetwork(int n, int x, int z, float& inverse, std::uint8_t& type, float& extra) override {
        const NetworkInfo* info = s_.GetNetworkInfo(n, x, z);
        if (!info) return false;
        inverse = info->inverseCapacity;
        type = info->highway == HighwayCell::Bridge ? std::uint8_t(info->pieceType | kTwoLevels) : info->pieceType;
        extra = info->potholePenalty;
        return true;
    }
    static constexpr int kLevelSums = 6;   // after the six networks: the volume of a bridge cell's level 0, then 1
    float Volume(int n, int x, int z) override {
        if (cSC4SimGrid<float>* grid = s_.GetVolumeMap(n); grid && InCity(x, z)) return grid->GetCellValue(x, z);
        const auto* levels = n >= kLevelSums ? s_.BridgeLevels(x, z) : nullptr;
        return levels ? (*levels)[std::size_t(n - kLevelSums)].volume : 0.0f;
    }
    float LevelVolume(int x, int z, int side, float& inverse, std::uint8_t& type) override {
        const BridgeLevel& level = (*s_.BridgeLevels(x, z))[std::size_t(side & 1)];
        inverse = level.inverseCapacity;
        type = level.pieceType;
        return Volume(kLevelSums + (side & 1), x, z);
    }
    std::uint32_t TransitSwitchId(int x, int z) override { return s_.SwitchIdAt(x, z); }
    float TransitSwitchCost(std::uint32_t id) override { return s_.TransitSwitchEntryCost(id); }
    std::uint8_t DestinationByte(int x, int z) override { return s_.DestinationByte(x, z); }
    void SetDestinationByte(int x, int z, std::uint8_t value) override {
        const std::size_t row = std::size_t(x + 1), column = std::size_t(z + 1);
        if (s_.cellTripFlags_.Contains(row, column)) s_.cellTripFlags_.Set(row, column, value);
    }
    const DestinationMap* Destinations() override { return &s_.cellTripFlags_; }
    std::uint32_t FreeDestinations(int k) override { return s_.FreeDestinations(k); }
    void DecrementFreeDestinations(int k) override { if (unsigned(k) < 4) --s_.connectionCounts_[std::size_t(k)]; }
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        holder = nullptr;
        ITrafficLot* lot = InCity(x, z) ? s_.host_->LotAt(x, z, 0) : nullptr;
        if (!lot) return false;
        lot->OccupiedRect(rect);
        holder = lot->Properties();
        return true;
    }
    cISCPropertyHolder* NeighborPool(int t, int x, int z) override { return s_.GetNeighborPoolPropertyHolder(t, x, z); }
    std::uint32_t MaxTripCapacity(cISCPropertyHolder* holder, std::uint32_t k) override { return holder ? GetTripCapacity(holder, k) : 0; }
    float InverseMaxSpeed(int t, int type) override {
        return unsigned(t) < 9 && unsigned(type) < 13 ? s_.tunables_.inverseMaximumSpeed[std::size_t(t)][std::size_t(type)] : FLT_MAX;
    }
    bool AffectedByTraffic(int t) override { return unsigned(t) < 9 && s_.travelTypeAffectedByTraffic_[std::size_t(t)]; }
    bool CanReachDestination(int t) override { return unsigned(t) < 9 && s_.tunables_.travelTypeFlag_e95[std::size_t(t)]; }
    const float* DefaultStartingCosts() override { return s_.tunables_.values_ee0.data(); }
    std::uint32_t MaxDistanceOriginToNetwork() override { return s_.tunables_.value_ea8; }
    float NearestDestinationAttractiveness() override { return s_.tunables_.value_f60; }
    float CongestionSpeedFactor(int network, float ratio) override { return s_.CongestionCurve(network == 1).GetOutputValue(ratio); }
    bool StrikeOn() override { return s_.strikeState_ == kStrikeOn; }
    virtual bool RightHandTraffic() { return s_.host_->IsRightHandTraffic(); }
    virtual bool TakesTrips() { return true; }   // port: false while trips are only tried (parkprobe)
protected:
    cSC4TrafficSimulator& s_;
};

// port (mod "realistic", realistic.countlower): the city as a second search for a lower-paid job sees it. The search changes nothing:
// no job or cell of the job map is taken, nothing is counted in the city, and it ends in no neighbour city.
class cSC4TrafficSimulator::LowerGraph final : public PathGraph {
public:
    explicit LowerGraph(cSC4TrafficSimulator& sim) : PathGraph(sim), finder(this) {
        finder.Init();
        finder.SetBatch(true);   // no clock read, no trace note
    }
    cSC4PathFinder finder;   // its own: its nodes are not the day's work
    std::uint8_t DestinationByte(int x, int z) override { return InCity(x, z) ? PathGraph::DestinationByte(x, z) : 0; }
    void SetDestinationByte(int, int, std::uint8_t) override {}
    void DecrementFreeDestinations(int) override {}
};

// ---- port: homes searched in batches (the routebatches mod) ---------------------------------------------------------------------
//
// The original searches one home after another, each on the roads and jobs the one before it left. A batch searches its homes against a
// city that stands still: a home's search reads the city, writes into its own note and changes nothing else, so it does not matter
// when, in what order or on which core it runs. The notes are then entered one after another in the homes' fixed order; the homes whose
// jobs were taken by one entered before them are searched again together, against the city as it is by then.

// One home's search: the note.
struct cSC4TrafficSimulator::HomeSearch {
    ITrafficLot* source = nullptr;
    std::list<cSC4TripData>* live = nullptr;   // the home's own list
    SC4RectInt32 rect{};
    std::list<cSC4TripData> trips{};           // the list as it is after the search
    std::vector<cSC4TripData*> found{};        // the trips in it that got a route, in the order found
    struct Jobs { cISCPropertyHolder* holder; std::uint32_t kind, count; };
    std::vector<Jobs> jobs{};                  // taken, by place of work (a neighbour city's pool too)
    // bits of the job map found out of date (a full place still marked free): a cell's bits, or 0 = one free place of kind x fewer
    struct Full { int x, z; std::uint8_t bits; };
    std::vector<Full> full{};
    std::uint32_t searches = 0, split = 0;
    std::int64_t work = 0;                     // before its first search: how many trips wait for one
};

// The city as one home sees it during its search: as it stood when the batch began, with the home's own cars and jobs. It has its own
// path finders; each core needs one of these.
class cSC4TrafficSimulator::HomeGraph final : public PathGraph {
public:
    explicit HomeGraph(cSC4TrafficSimulator& sim) : PathGraph(sim), own_(std::size_t(sim.cellsX_) * std::size_t(sim.cellsZ_)) {
        for (cSC4PathFinder* finder : {&out, &back}) {
            finder->Init();
            finder->SetBatch(true);
        }
    }
    cSC4PathFinder out{this}, back{this};
    std::uint64_t Nodes() const { return out.NodesExpandedTotal() + back.NodesExpandedTotal(); }

    void Start(HomeSearch& home) {
        for (const auto& [key, cars] : cars_) own_[key / 8] = 0;
        cars_.clear();
        loads_.clear();
        gone_.clear();
        home_ = &home;
        home.trips = *home.live;
        home.found.clear();
        home.jobs.clear();
        home.full.clear();
        home.searches = home.split = 0;
    }
    // The home's cars on a cell and its load on a transit switch, from the city's: running sums, so that they round as the city's do.
    float& Cars(int n, int x, int z) {
        const std::uint32_t cell = std::uint32_t(x) * std::uint32_t(s_.cellsZ_) + std::uint32_t(z);
        const auto [it, first] = cars_.try_emplace(cell * 8 + std::uint32_t(n), 0.0f);
        if (first) {
            it->second = PathGraph::Volume(n, x, z);
            own_[cell] = std::uint8_t(own_[cell] | 1u << n);
        }
        return it->second;
    }
    float& Load(std::uint32_t id) {
        const auto [it, first] = loads_.try_emplace(id, 0.0f);
        if (first) it->second = Switch(id).traffic;
        return it->second;
    }
    void TakeJobs(std::uint32_t count, int x, int z, int travelType, std::uint8_t kind) {   // as ApplyTrafficToDestination
        SC4RectInt32 cells{x, z, x, z};
        cISCPropertyHolder* holder = nullptr;
        if (!InCity(x, z)) holder = NeighborPool(travelType, x, z);
        else LotAtCell(x, z, cells, holder);
        if (!holder) return;
        auto it = std::find_if(home_->jobs.begin(), home_->jobs.end(), [&](const HomeSearch::Jobs& j) { return j.holder == holder && j.kind == kind; });
        if (it == home_->jobs.end()) it = home_->jobs.insert(it, {holder, kind, 0});
        it->count += count;
        if (UsedTripCapacity(holder, kind) < MaxTripCapacity(holder, kind)) return;
        for (int cx = cells.x0; cx <= cells.x1; ++cx)
            for (int cz = cells.z0; cz <= cells.z1; ++cz) gone_[Cell(cx, cz)] |= std::uint8_t(1u << kind);
    }

    float Volume(int n, int x, int z) override {
        if (!InCity(x, z)) return 0.0f;
        const std::uint32_t cell = std::uint32_t(x) * std::uint32_t(s_.cellsZ_) + std::uint32_t(z);
        return (own_[cell] >> n) & 1 ? cars_.find(cell * 8 + std::uint32_t(n))->second : PathGraph::Volume(n, x, z);
    }
    float TransitSwitchCost(std::uint32_t id) override {
        const TransitSwitch& entry = Switch(id);
        const auto own = loads_.find(id);
        return s_.SwitchCostAt(entry, own == loads_.end() ? entry.traffic : own->second);
    }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder* holder, std::uint32_t kind) override {
        std::uint32_t used = PathGraph::UsedTripCapacity(holder, kind);
        for (const HomeSearch::Jobs& j : home_->jobs)
            if (j.holder == holder && j.kind == kind) used += j.count;
        return used;
    }
    std::uint8_t DestinationByte(int x, int z) override {
        const std::uint8_t bits = PathGraph::DestinationByte(x, z);
        if (gone_.empty()) return bits;
        const auto it = gone_.find(Cell(x, z));
        return it == gone_.end() ? bits : std::uint8_t(bits & ~it->second);
    }
    void SetDestinationByte(int x, int z, std::uint8_t value) override {
        const std::uint8_t bits = std::uint8_t(DestinationByte(x, z) & ~value);
        if (bits == 0) return;
        gone_[Cell(x, z)] |= bits;
        home_->full.push_back({x, z, bits});
    }
    void DecrementFreeDestinations(int k) override { home_->full.push_back({k, 0, 0}); }
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        holder = nullptr;
        return InCity(x, z) && s_.host_->LotRectAt(x, z, rect, holder);
    }
    bool RightHandTraffic() override { return s_.batchRightHand_; }

private:
    static std::uint32_t Cell(int x, int z) { return (std::uint32_t(x + 1) << 16) | std::uint32_t(z + 1); }   // the off-map ring too
    const TransitSwitch& Switch(std::uint32_t id) const {
        static const TransitSwitch none;
        const auto it = s_.transitSwitches_.find(id);
        return it == s_.transitSwitches_.end() ? none : it->second;
    }
    HomeSearch* home_ = nullptr;
    std::vector<std::uint8_t> own_;                        // per cell, bit n: cars_ has the cell for network n (6, 7: a bridge's levels)
    std::unordered_map<std::uint32_t, float> cars_, loads_;   // by cell * 8 + n; by switch
    std::unordered_map<std::uint32_t, std::uint8_t> gone_;    // bits of the job map this home no longer sees
};

// ---- port: shoppers (mod "realistic", realistic.shoppers; kit verb shopprobe) ------------------------------------------------

// The city as a search for a shop sees it. Shops are the lots with commercial service workers (CS$ 0x3110, CS$$ 0x3120, CS$$$ 0x3130;
// offices are 0x3320 and 0x3330); a centre is a shop in the `centrePercent` of the 8x8 blocks with the most shop workers. A search
// changes nothing of the city: no job or fee is taken, no car is placed, and it ends in no neighbour city.
struct cSC4TrafficSimulator::ShopMap final : PathGraph {
    static constexpr int kCentrePercent = 10;
    struct Shop { SC4RectInt32 rect; std::uint32_t jobs; };
    DestinationMap map;   // bit 0: a shop, bit 1: a shop of a centre
    cSC4PathFinder there{this}, back{this};   // their own: their nodes are not the day's work
    std::vector<Shop> shops;
    std::uint64_t shopJobs = 0, centreJobs = 0, blocks = 0, centres = 0;

    explicit ShopMap(cSC4TrafficSimulator& sim) : PathGraph(sim) {
        for (cSC4PathFinder* finder : {&there, &back}) {
            finder->Init();
            finder->SetBatch(true);   // no clock read, no trace note
        }
    }
    bool TakesTrips() override { return false; }
    std::uint8_t DestinationByte(int x, int z) override { return InCity(x, z) ? map[std::size_t(x + 1)][std::size_t(z + 1)] : 0; }
    const DestinationMap* Destinations() override { return &map; }
    void SetDestinationByte(int, int, std::uint8_t) override {}
    std::uint32_t FreeDestinations(int) override { return 1; }
    void DecrementFreeDestinations(int) override {}
    std::uint32_t MaxTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 1u << 30; }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 0; }
    cISCPropertyHolder* NeighborPool(int, int, int) override { return nullptr; }   // shops in the city only
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        holder = nullptr;
        return InCity(x, z) && s_.host_->LotRectAt(x, z, rect, holder);
    }
    SC4RectInt32 LotRect(int x, int z) {   // the lot on a cell, else the cell; after PrepareLotLookup
        SC4RectInt32 rect{x, z, x, z};
        cISCPropertyHolder* holder = nullptr;
        LotAtCell(x, z, rect, holder);
        return rect;
    }
    static std::pair<int, int> Block(const SC4RectInt32& r, int size) { return {(r.z0 + r.z1) / 2 / size, (r.x0 + r.x1) / 2 / size}; }

    void List(const std::vector<std::unique_ptr<ITrafficLot>>& lots, int centrePercent) {
        map.Assign(std::size_t(s_.cellsX_) + 2, std::size_t(s_.cellsZ_) + 2);
        shops.clear();
        shopJobs = centreJobs = 0;
        std::map<std::pair<int, int>, std::uint32_t> workers;   // shop workers by 8x8 block (z, x)
        std::vector<std::map<std::uint32_t, std::uint16_t>> people;
        for (const auto& lot : lots) {
            std::uint32_t jobs = 0;
            lot->Populations(people);
            for (const auto& group : people)
                for (const auto& [type, count] : group)
                    if (type == 0x3110 || type == 0x3120 || type == 0x3130) jobs += count;
            if (!jobs) continue;
            SC4RectInt32 rect;
            lot->OccupiedRect(rect);
            shops.push_back({rect, jobs});
            workers[Block(rect, 8)] += jobs;
            shopJobs += jobs;
        }
        std::vector<std::pair<std::uint32_t, std::pair<int, int>>> busiest;
        for (const auto& [block, jobs] : workers) busiest.push_back({jobs, block});
        std::stable_sort(busiest.begin(), busiest.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        busiest.resize((busiest.size() * std::size_t(std::clamp(centrePercent, 1, 100)) + 99) / 100);
        std::set<std::pair<int, int>> central;
        for (const auto& [jobs, block] : busiest) central.insert(block), centreJobs += jobs;
        blocks = workers.size();
        centres = central.size();
        for (const Shop& shop : shops) {
            const std::uint8_t bits = central.count(Block(shop.rect, 8)) ? 3 : 1;
            for (int x = shop.rect.x0; x <= shop.rect.x1; ++x)
                for (int z = shop.rect.z0; z <= shop.rect.z1; ++z)
                    if (InCity(x, z)) map.Set(std::size_t(x + 1), std::size_t(z + 1), bits);
        }
    }
    // By car, as a commuter of the home would search (the commute limit and parking in force); goal 0: the nearest shop, 1: the
    // nearest centre.
    bool Search(const SC4RectInt32& home, int goal, cSC4TripData& trip) {
        trip.count = 1;
        const Finders finders{*this, there, back};
        s_.SetupTripFor(finders, home, trip, false);
        there.ClearAllDestinationFlags();
        there.SetDestinationFlag(std::uint8_t(1u << goal));
        there.SetTravelTypeMasks(0x2, 0x2);
        there.SetStartingCostArray(nullptr);
        return s_.PerformPathSearch(finders, home, trip) != 0;
    }
};

// Every home keeps a way by car to the nearest shop and one to the nearest centre (T1_SHOP3_PLAN.md). The table holds the shoppers
// of all homes' ways on every road cell; step 0 puts it on the roads, and in step 18 one group of homes a round searches anew.
struct cSC4TrafficSimulator::Shopping {
    struct Way {
        bool found = false, oneRoad = false;   // oneRoad: the same route both ways
        int x = 0, z = 0;                      // the shop's cell
        std::uint32_t trips = 0;               // what the table holds of this way
        SC4RectInt32 shop{};                   // the lot on that cell at the search: where the way back starts
        std::vector<std::uint8_t> there, back;
    };
    struct Home {
        SC4RectInt32 rect{};
        std::array<Way, 2> ways{};             // to the nearest shop and the nearest centre
        std::uint32_t trips = 0, round = 0;    // the number it was last set to; the round of its search
        bool oneWay = false;                   // the nearest shop is in a centre: the first way serves both goals
        bool again = false, stands = false;    // a way was dropped; step 0 found the lot, livable
    };
    struct Cell {   // the shoppers on one road cell
        std::array<std::array<std::uint32_t, 16>, 2> sides{};   // morning and evening, 4 * side in + side out
        std::array<std::uint32_t, 3> unknown{};                 // a side not known: bridge level 0, level 1, both
        bool operator==(const Cell&) const = default;
    };
    struct Table {
        std::vector<std::uint32_t> at;   // by x * depth + z: 1 + the place in cells; 0: none
        std::vector<Cell> cells;
        Cell Get(std::size_t i) const { return i < at.size() && at[i] ? cells[at[i] - 1] : Cell{}; }
    };
    struct Cost {   // for the lab report, since the last one
        std::uint64_t rounds = 0, searches = 0, checked = 0, dropped = 0;
        double searchMs = 0, tableMs = 0, putMs = 0, listMs = 0, afterLoadMs = 0;
    };

    cSC4TrafficSimulator& s;
    const double perTen;         // trips there and back for ten who drive to work
    const std::uint32_t groups;
    ShopMap map;
    Table table;
    std::map<std::uint32_t, Home> homes;   // by the CellKey of the lot's corner
    bool afterLoad = true, second = false, all = false, roadsChanged = false;
    Cost cost;
    std::vector<RouteRecord> records;

    Shopping(cSC4TrafficSimulator& sim, double shoppers, int setting)
        : s(sim), perTen(shoppers), groups(setting > 0 ? std::uint32_t(setting) : sim.cellsX_ <= 256 ? 24 : 4), map(sim) {}

    static double Since(std::chrono::steady_clock::time_point began) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    }
    static bool Same(const SC4RectInt32& a, const SC4RectInt32& b) { return a.x0 == b.x0 && a.z0 == b.z0 && a.x1 == b.x1 && a.z1 == b.z1; }

    // One route of `count` shoppers into the table, cell by cell as ApplyRoute puts commuters on the road: mode 0 the way there,
    // 1 the way back, 2 one route both ways. A count of 0u - n takes n off.
    void Leg(Table& to, const std::vector<std::uint8_t>& route, const SC4RectInt32& origin, const SC4RectInt32& home, int destX, int destZ,
             int mode, std::uint32_t count) {
        if (!ReadRoute(route, records)) return;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const RouteRecord& r = records[i];
            if (r.type > 8 || !map.InCity(r.x, r.z)) continue;
            const int e = i == 0 ? FirstEntry(r, origin) : r.entry;
            int o = r.exit;
            const bool last = i + 1 == records.size();
            if (last && mode == 1) {
                o = r.x < home.x0 ? 2 : r.x > home.x1 ? 0 : r.z < home.z0 ? 3 : 1;
            } else if (last) {
                const int dx = std::int16_t(destX - r.x), dz = std::int16_t(destZ - r.z);
                o = std::abs(dx) + std::abs(dz) != 1 ? -1 : dx == -1 ? 0 : dz == -1 ? 1 : dx == 1 ? 2 : 3;
            }
            if (r.type == 1) {
                if (to.at.empty()) to.at.resize(std::size_t(s.cellsX_) * std::size_t(s.cellsZ_));
                std::uint32_t& place = to.at[std::size_t(r.x) * std::size_t(s.cellsZ_) + std::size_t(r.z)];
                if (!place) {
                    to.cells.emplace_back();
                    place = std::uint32_t(to.cells.size());
                }
                Cell& cell = to.cells[place - 1];
                if (e >= 0 && o >= 0) {
                    cell.sides[mode == 1][std::size_t(4 * e + o)] += count;
                    if (mode == 2) cell.sides[1][std::size_t(4 * o + e)] += count;
                } else {
                    cell.unknown[std::size_t(e < 0 ? 2 : e & 1)] += mode == 2 ? 2 * count : count;
                }
            }
            if (!last && (e < 0 || o < 0)) return;   // as ApplyRoute: an unknown side mid-route ends the route
        }
    }
    void Change(Table& to, const Home& home, const Way& way, std::uint32_t count) {
        if (count == 0) return;
        Leg(to, way.there, home.rect, home.rect, way.x, way.z, way.oneRoad ? 2 : 0, count);
        if (!way.oneRoad) Leg(to, way.back, way.shop, home.rect, way.x, way.z, 1, count);
    }
    // The home's shoppers on (`add`) or off the table.
    void Change(Table& to, const Home& home, bool add) {
        for (const Way& way : home.ways) Change(to, home, way, add ? way.trips : 0u - way.trips);
    }

    // Whole trips without chance: the rest of a trip counts or not by the home's place.
    std::uint32_t Trips(std::uint32_t drivers, int x, int z) const {
        const std::uint64_t parts = std::uint64_t(std::llround(double(drivers) * perTen * 65536.0 / 10.0));
        return std::uint32_t((parts + ((BatchOrder(x, z) >> 8) & 0xffff)) >> 16);
    }
    // Half to each goal, the odd one by the home's place; a goal without a way has no trips.
    static void Share(Home& home) {
        const std::uint32_t near = home.oneWay ? home.trips : (home.trips + ((BatchOrder(home.rect.x0, home.rect.z0) >> 24) & 1)) / 2;
        home.ways[0].trips = home.ways[0].found ? near : 0;
        home.ways[1].trips = home.ways[1].found ? home.trips - near : 0;
    }
    void Search(Home& home) {
        const auto began = std::chrono::steady_clock::now();
        s.host_->PrepareLotLookup();
        for (int goal = 0; goal < 2 && !home.oneWay; ++goal) {
            cSC4TripData trip;
            ++cost.searches;
            if (!map.Search(home.rect, goal, trip)) continue;
            Way& way = home.ways[std::size_t(goal)];
            way.found = true;
            way.oneRoad = trip.flags & 1;
            way.x = trip.sourceX;
            way.z = trip.sourceZ;
            way.shop = map.LotRect(way.x, way.z);
            way.there = std::move(trip.route);
            if (!way.oneRoad) way.back = std::move(trip.routeReversed);
            home.oneWay = goal == 0 && (map.DestinationByte(way.x, way.z) & 2);
        }
        cost.searchMs += Since(began);
    }

    // A home finished its commuters' search in step 18, or (`now`) the first step of work after loading.
    void Passed(ITrafficLot& source, bool now) {
        const std::list<cSC4TripData>* trips = source.TripList(source.TrafficSource());
        if (!trips) return;
        SC4RectInt32 rect;
        source.OccupiedRect(rect);
        if (!map.InCity(rect.x0, rect.z0)) return;
        bool lives = false;
        std::uint32_t drivers = 0;
        for (const cSC4TripData& group : *trips) {
            if ((group.flags & 2) || group.type > 2) continue;   // probes and freight
            lives = true;
            if (HasCommuteRoute(group) && (group.extra & 2)) drivers += group.count;
        }
        const std::uint32_t key = CellKey(rect.x0, rect.z0);
        auto at = homes.find(key);
        if (!lives && at == homes.end()) return;
        int x = 0, z = 0;
        source.Location(x, z);
        if (!source.IsSameLot(s.host_->LotAt(x, z, 0))) return;   // bulldozed since the round began
        if (at != homes.end() && !Same(at->second.rect, rect)) {   // a new building: a new home
            Change(table, at->second, false);
            homes.erase(at);
            at = homes.end();
        }
        const std::uint32_t wanted = Trips(drivers, rect.x0, rect.z0);
        Home* home = at == homes.end() ? nullptr : &at->second;
        const bool turn = BatchOrder(rect.x0, rect.z0) % groups == s.round_ % groups;
        if (now || all || turn || (home ? home->again : wanted > 0)) {
            Home anew;
            anew.rect = rect;
            anew.trips = wanted;
            anew.round = s.round_;
            if (wanted > 0) Search(anew);
            Share(anew);
            const auto began = std::chrono::steady_clock::now();
            if (home) Change(table, *home, false), homes.erase(at);
            if (wanted > 0) Change(table, homes.emplace(key, std::move(anew)).first->second, true);
            cost.tableMs += Since(began);
        } else if (home && wanted != home->trips && 4 * std::abs(std::int64_t(wanted) - std::int64_t(home->trips)) >= home->trips) {
            const auto began = std::chrono::steady_clock::now();
            Change(table, *home, false);   // off by a quarter: the same ways, the new number
            home->trips = wanted;
            Share(*home);
            Change(table, *home, true);
            cost.tableMs += Since(began);
        }
    }
    std::vector<std::unique_ptr<ITrafficLot>> List() {
        std::vector<std::unique_ptr<ITrafficLot>> lots;
        s.host_->AllLots(lots);
        map.List(lots, ShopMap::kCentrePercent);
        return lots;
    }
    // The first step of work after loading: every home searches on the roads as they are. As these may be half empty, every home
    // searches once more in the next step 18 that runs from its beginning (`second`).
    void AfterLoad() {
        platform::SimProfileScope profile("traffic shoppers: search after loading");
        const auto began = std::chrono::steady_clock::now();
        for (const auto& lot : List()) Passed(*lot, true);
        afterLoad = false;
        second = true;
        roadsChanged = false;
        cost.afterLoadMs += Since(began);
        if (platform::SimProfileOn()) platform::SimProfileApart(Since(began));
    }
    bool Holds(const std::vector<std::uint8_t>& route) const {
        int x = 0, z = 0;
        return s.ConfirmRoute(route) && !s.TurnsAgainstRule(route, x, z);
    }
    // Step 0: homes and ways that no longer hold leave the table, and the table goes on the roads.
    void Round() {
        ++cost.rounds;
        auto began = std::chrono::steady_clock::now();
        // Every lot is looked at: one deleted for a road or a new zone sends no lot message, and an abandoned one still stands.
        for (const auto& lot : List()) {
            if (!lot->Livable()) continue;
            SC4RectInt32 rect;
            lot->OccupiedRect(rect);
            const auto at = homes.find(CellKey(rect.x0, rect.z0));
            if (at != homes.end() && Same(at->second.rect, rect)) at->second.stands = true;
        }
        for (auto at = homes.begin(); at != homes.end();) {
            Home& home = at->second;
            if (!std::exchange(home.stands, false)) {
                Change(table, home, false);
                at = homes.erase(at);
                continue;
            }
            for (Way& way : home.ways) {
                if (!way.found) continue;
                ++cost.checked;
                if ((map.DestinationByte(way.x, way.z) & 1) && (!roadsChanged || (Holds(way.there) && (way.oneRoad || Holds(way.back))))) continue;
                ++cost.dropped;
                Change(table, home, way, 0u - way.trips);
                way = {};
                home.again = true;
            }
            ++at;
        }
        roadsChanged = false;
        cost.listMs += Since(began);
        began = std::chrono::steady_clock::now();
        PutOnRoads();
        cost.putMs += Since(began);
    }

    // A count of the table as cars on the road: with car pools a fifth fewer.
    static std::uint32_t Cars(std::uint32_t shoppers, bool carpool) { return carpool ? RoundHalfEven(float(shoppers) * 0.8f) : shoppers; }
    static float Cars(const Cell& cell, bool carpool) {
        float cars = 0;
        for (const auto& half : cell.sides)
            for (std::uint32_t n : half) cars += float(Cars(n, carpool));
        for (std::uint32_t n : cell.unknown) cars += float(Cars(n, carpool));
        return cars;
    }
    // As ApplyRoute: volume, a bridge's levels, and the counts by direction (which stop at 65,535).
    void PutOnRoads() {
        if (table.at.empty()) return;
        const bool carpool = s.host_->OrdinanceOn(kOrdinanceCarpool);
        for (int x = 0; x < s.cellsX_; ++x)
            for (int z = 0; z < s.cellsZ_; ++z) {
                const std::uint32_t place = table.at[std::size_t(x) * std::size_t(s.cellsZ_) + std::size_t(z)];
                if (!place) continue;
                const Cell& cell = table.cells[place - 1];
                std::array<float, 2> level{};
                float cars = 0;
                for (int evening = 0; evening < 2; ++evening)
                    for (std::size_t k = 0; k < 16; ++k) {
                        const std::uint32_t n = Cars(cell.sides[std::size_t(evening)][k], carpool);
                        if (!n) continue;
                        cars += float(n);
                        // The level by the side in. In the evening a route both ways is stored with its sides swapped: straight over
                        // a bridge both agree, and SumBridge reads the same.
                        level[(k >> 2) & 1] += float(n);
                        std::uint16_t& count = s.EdgeDensityEntry(x, z, 1, evening != 0).current[k];
                        count = std::uint16_t(std::min<std::uint64_t>(0xffff, std::uint64_t(count) + n));
                    }
                for (std::size_t a = 0; a < 3; ++a) {
                    const float n = float(Cars(cell.unknown[a], carpool));
                    cars += n;   // once, though one of both levels counts on each
                    if (a != 1) level[0] += n;
                    if (a != 0) level[1] += n;
                }
                const NetworkInfo* info = s.GetNetworkInfo(1, x, z);
                if (cars == 0 || !info || !s.tunables_.travelTypeEnabled[1]) continue;
                s.volume_[1]->GetGridData()[std::size_t(x)][std::size_t(z)] += cars;
                const auto bridge = info->highway == HighwayCell::Bridge ? s.bridges_.find(CellKey(x, z)) : s.bridges_.end();
                if (bridge != s.bridges_.end())
                    for (std::size_t a = 0; a < 2; ++a) bridge->second[a].volume += level[a];
            }
    }

    std::string Line(const SC4RectInt32& lot) {
        const auto own = homes.find(CellKey(lot.x0, lot.z0));
        if (own != homes.end() && Same(own->second.rect, lot)) {
            const Home& home = own->second;
            if (!home.again && !home.ways[0].found && !home.ways[1].found) return "No shop within reach by car";
        }
        bool shop = false;   // only a shop has shoppers to count: most buildings are not asked of every home
        for (int x = lot.x0; x <= lot.x1 && !map.shops.empty(); ++x)
            for (int z = lot.z0; z <= lot.z1; ++z) shop = shop || (map.DestinationByte(x, z) & 1);
        if (!shop) return {};
        std::uint64_t shoppers = 0;
        for (const auto& [key, home] : homes)
            for (const Way& way : home.ways)
                if (way.found && way.x >= lot.x0 && way.x <= lot.x1 && way.z >= lot.z0 && way.z <= lot.z1) shoppers += way.trips;
        return shoppers ? "Shoppers by car: about " + std::to_string(shoppers) : std::string();
    }

    // Kit verb shopprobe LABEL kept: the table against its own kept ways put on anew (`differing` cells must be none), against
    // `reference` (slice 2's: every home searched now, cars in fractions), and what the shoppers cost since the last report.
    void Report(std::FILE* out, const char* label, const std::vector<std::array<float, 3>>& reference) {
        Table anew;
        std::uint64_t oneWay = 0, noShop = 0, trips = 0, wayCells = 0, waysHash = 14695981039346656037ull, wayBytes = 0;
        std::uint32_t oldest = s.round_;
        const auto hash = [&](std::uint64_t value) { waysHash = (waysHash ^ value) * 1099511628211ull; };
        for (const auto& [key, home] : homes) {
            Change(anew, home, true);
            oneWay += home.oneWay;
            noShop += !home.ways[0].found && !home.ways[1].found;
            trips += home.trips;
            oldest = std::min(oldest, home.round);
            hash(key);
            wayBytes += sizeof(home);
            for (const Way& way : home.ways) {
                hash(way.trips);
                wayBytes += way.there.capacity() + way.back.capacity();
                for (const auto* route : {&way.there, way.oneRoad ? &way.there : &way.back}) {
                    for (std::uint8_t b : *route) hash(b);
                    if (ReadRoute(*route, records))
                        for (const RouteRecord& r : records) wayCells += r.type == 1 && map.InCity(r.x, r.z) ? way.trips : 0;
                }
            }
        }
        const bool carpool = s.host_->OrdinanceOn(kOrdinanceCarpool);
        std::uint64_t cells = 0, counts = 0, differing = 0, busy = 0, within = 0;
        double carCells = 0, referenceCells = 0;
        for (std::size_t i = 0; i < reference.size(); ++i) {
            const Cell cell = table.Get(i);
            differing += !(cell == anew.Get(i));
            cells += !(cell == Cell{});
            for (const auto& half : cell.sides)
                for (std::uint32_t n : half) counts += n;
            for (std::uint32_t n : cell.unknown) counts += n;
            const double cars = Cars(cell, carpool), all = reference[i][0];
            carCells += cars;
            referenceCells += all;
            if (std::max(cars, all) >= 200) {
                ++busy;
                within += std::fabs(cars - all) <= 0.25 * all;
            }
        }
        const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
        std::fprintf(out, "shopprobe %s kept homes=%llu oneway=%llu noshop=%llu trips=%llu ways=%llu oldest=%u round=%u cells=%llu "
                          "counts=%llu carcells=%.0f waycells=%llu differing=%llu\n",
                     label, u(homes.size()), u(oneWay), u(noShop), u(trips), u(waysHash % 1000000000), oldest, s.round_, u(cells), u(counts),
                     carCells, u(wayCells), u(differing));
        std::fprintf(out, "shopprobe %s reference total=%+.2f%% busycells=%llu within=%llu withinshare=%.1f%%\n", label,
                     referenceCells > 0 ? 100 * (carCells - referenceCells) / referenceCells : 0.0, u(busy), u(within),
                     busy ? 100.0 * double(within) / double(busy) : 0.0);
        std::fprintf(out, "shopprobe %s cost=kept rounds=%llu searches=%llu searchms=%.2f tablems=%.2f putms=%.2f listms=%.2f "
                          "afterloadms=%.2f checked=%llu dropped=%llu onewayhomes=%llu waybytes=%llu tablebytes=%llu\n",
                     label, u(cost.rounds), u(cost.searches), cost.searchMs, cost.tableMs, cost.putMs, cost.listMs, cost.afterLoadMs,
                     u(cost.checked), u(cost.dropped), u(oneWay), u(wayBytes),
                     u(table.at.capacity() * sizeof(std::uint32_t) + table.cells.capacity() * sizeof(Cell)));
        cost = {};
    }
};

std::string cSC4TrafficSimulator::ShopperLine(int x, int z) {
    ITrafficLot* lot = shopping_ ? host_->LotAt(x, z, 0) : nullptr;
    if (!lot) return {};
    SC4RectInt32 rect;
    lot->OccupiedRect(rect);
    return shopping_->Line(rect);
}

void cSC4TrafficSimulator::SetShopWayForTest(const SC4RectInt32& home, const SC4RectInt32& shop, int shopX, int shopZ,
                                             const std::vector<std::uint8_t>& there, const std::vector<std::uint8_t>& back, std::uint32_t trips) {
    Shopping::Home& entry = shopping_->homes[CellKey(home.x0, home.z0)];
    entry.rect = home;
    entry.trips = trips;
    entry.oneWay = true;
    entry.ways[0] = {true, back.empty(), shopX, shopZ, trips, shop, there, back};
    shopping_->Change(shopping_->table, entry, true);
    shopping_->afterLoad = shopping_->roadsChanged = false;
}

std::uint8_t cSC4TrafficSimulator::DestinationByte(int x, int z) const {
    const std::size_t row = std::size_t(x + 1), column = std::size_t(z + 1);
    if (!cellTripFlags_.Contains(row, column)) return 0;
    return cellTripFlags_[row][column];
}

template <class T> cSC4SimGrid<T>* cSC4TrafficSimulator::MakeGrid(std::uint32_t id, int tract) {
    auto* grid = new cSC4SimGrid<T>();
    grid->AddRef();
    grid->Init();
    grid->SetTractSize(tract);
    grid->SetInstanceID(id);
    return grid;
}

// The grids the city file's record referenced, by instance id: Read loaded them, Init keeps them (§1 "Init after Read"), so the
// maps a save published are there at once and the first searches see the saved volumes.
template <class T> void cSC4TrafficSimulator::AdoptSavedGrid(cSC4SimGrid<T>*& member, std::uint32_t id) {
    if (member) return;
    for (const cRetainedReference& ref : loaded_.grids) {
        auto* grid = dynamic_cast<cSC4SimGrid<T>*>(ref.get());
        if (member || !grid || grid->GetInstanceID() != id) continue;
        if (grid->GetTractCountX() <= 0 || grid->GetGridData().size() != std::size_t(grid->GetTractCountX())) continue;
        grid->AddRef();
        member = grid;
    }
}

// ---- Init / Shutdown (§1) -----------------------------------------------------------------------------------------------------

bool cSC4TrafficSimulator::Init() {
    if (initialized_) return true;
    initialized_ = true;
    if (!graph_) graph_ = new PathGraph(*this);
    travelTypeAffectedByTraffic_.fill(true);
    ReadSimulatorTunableValues(host_->SimulatorExemplar());
    cIGZMessageTarget2* target = this;
    host_->AddAgent(target, 0, "cSC4TrafficSimulator", 2);
    host_->AddAgent(target, 6, "cSC4TrafficSimulator", 2);
    host_->AddAgent(target, 4, "cSC4TrafficSimulator", 2);
    for (std::uint32_t m : {0x99ef1142u, 0x99ef1143u, 0x26d31ec1u, 0xe8bda2e7u, 0xc53d10aau, 0x8a0d15dau, 0xea0d163eu, 0x08dac3e7u, 0xc2c09554u})
        host_->AddNotification(target, m);
    host_->CityCellCount(cellsX_, cellsZ_);
    InitWaterPathFinder();                   // i386 Init: the boats' route finder (+0x118)
    nextAccidentCheck_ = 0;                  // i386 Init: the accident clock counts seconds from here
    accidentTimer_.SetUnits(cRZTimer::kSeconds);
    accidentTimer_.Start();
    host_->EnsureDepartments(tunables_.value_de0, tunables_.value_de4);   // 0x0071f1af..0x0071f45e
    InitGrid(cellsX_, cellsZ_);
    AdoptSavedGrid(airMap_, 0x89d5c3a2);
    AdoptSavedGrid(peakVolume_, 0x69d5c3ac);
    AdoptSavedGrid(commercialMap_, 0xcabd2925);
    AdoptSavedGrid(commercialWork_, 0xcabd2926);
    AdoptSavedGrid(tripLengthMap_, 0x69d5c3bf);
    for (int n = 0; n < 6; ++n) AdoptSavedGrid(volume_[std::size_t(n)], 0x69d5c3e0u + std::uint32_t(n));
    AdoptSavedGrid(congestionMap_, 0x69d5c402);
    AdoptSavedGrid(peakRatio_, 0x69d5c40e);
    if (Debug()) {
        int adopted = 0;
        for (void* g : {(void*)airMap_, (void*)peakVolume_, (void*)commercialMap_, (void*)commercialWork_, (void*)tripLengthMap_, (void*)congestionMap_,
                        (void*)peakRatio_, (void*)volume_[0], (void*)volume_[1], (void*)volume_[2], (void*)volume_[3], (void*)volume_[4], (void*)volume_[5]})
            adopted += g ? 1 : 0;
        std::fprintf(stderr, "traffic: adopted %d saved grids\n", adopted);
        auto snapshot = [&](cSC4SimGrid<std::uint8_t>* g, std::vector<std::uint8_t>& out) {
            if (!g) return;
            for (auto& column : g->GetGridData()) out.insert(out.end(), column.begin(), column.end());
        };
        snapshot(congestionMap_, savedCongestion_);
        snapshot(tripLengthMap_, savedTripLength_);
    }
    if (!airMap_) airMap_ = MakeGrid<std::uint8_t>(0x89d5c3a2, 1);
    if (!peakVolume_) peakVolume_ = MakeGrid<float>(0x69d5c3ac, 1);
    if (!commercialMap_) commercialMap_ = MakeGrid<std::uint8_t>(0xcabd2925, 4);
    if (!commercialWork_) commercialWork_ = MakeGrid<std::uint8_t>(0xcabd2926, 4);
    if (!tripLengthMap_) tripLengthMap_ = MakeGrid<std::uint8_t>(0x69d5c3bf, 1);
    for (int n = 0; n < 6; ++n)
        if (!volume_[std::size_t(n)]) volume_[std::size_t(n)] = MakeGrid<float>(0x69d5c3e0u + std::uint32_t(n), 1);
    if (!congestionMap_) congestionMap_ = MakeGrid<std::uint8_t>(0x69d5c402, 1);
    if (!peakRatio_) peakRatio_ = MakeGrid<float>(0x69d5c40e, 1);
    if (!pf_) {
        pf_ = new cSC4PathFinder(graph_);
        pf_->AddRef();
        pf_->Init();
    }
    if (!pf2_) {
        pf2_ = new cSC4PathFinder(graph_);
        pf2_->AddRef();
        pf2_->Init();
    }
    if (!homeGraph_ && host_->RouteBatches()) homeGraph_ = new HomeGraph(*this);
    if (const char* units = std::getenv("SC4_TRAFFICUNITS")) SetUnitsPerSlice(std::atoi(units));
    cycleState_ = 0;
    if (Debug()) std::fprintf(stderr, "traffic: init %dx%d commute max %.2f units/slice %d\n", cellsX_, cellsZ_, tunables_.tripScale, unitsPerSlice_);
    return true;
}

cISC4PathFinder* cSC4TrafficSimulator::CreatePathFinder() {
    if (!graph_) return nullptr;
    auto* finder = new cSC4PathFinder(graph_);
    finder->AddRef();
    finder->Init();
    return finder;
}

cSC4TrafficSimulator::~cSC4TrafficSimulator() {
    Shutdown();
    delete graph_;
}

bool cSC4TrafficSimulator::Shutdown() {
    if (!initialized_) return true;
    initialized_ = false;
    sources_.clear();
    ShutdownWaterPathFinder();
    DropMapDensities();
    for (cSC4PathFinder** pf : {&pf_, &pf2_})
        if (*pf) { (*pf)->Release(); *pf = nullptr; }
    delete homeGraph_;
    homeGraph_ = nullptr;
    delete lowerGraph_;
    lowerGraph_ = nullptr;
    delete shopping_;
    shopping_ = nullptr;
    for (HomeGraph* graph : moreGraphs_) delete graph;
    moreGraphs_.clear();
    auto drop = [](auto*& grid) { if (grid) { grid->Release(); grid = nullptr; } };
    drop(airMap_); drop(peakVolume_); drop(commercialMap_); drop(commercialWork_); drop(tripLengthMap_);
    drop(congestionMap_); drop(peakRatio_);
    for (auto*& grid : volume_) drop(grid);
    cIGZMessageTarget2* target = this;
    for (std::uint32_t m : {0xc2c09554u, 0x08dac3e7u, 0x99ef1142u, 0x99ef1143u, 0x26d31ec1u, 0xe8bda2e7u, 0xc53d10aau, 0x8a0d15dau, 0xea0d163eu})
        host_->RemoveNotification(target, m);
    host_->RemoveAgent(target);
    host_->EndOfWork();
    return true;
}

// ---- messages (§3.1) ------------------------------------------------------------------------------------------------------

bool cSC4TrafficSimulator::DoMessage(cIGZMessage2* raw) {
    if (!raw || !initialized_) return true;
    auto* message = static_cast<cIGZMessage2Standard*>(raw);
    const std::uint32_t type = message->GetType();
    switch (type) {
        case 0x66956810: networkChanged_ = true; return true;   // SimBegin
        case 0x66956814: return DoDailySimulation();
        case 0x66956816: DoMonthlySimulation(); return true;
        case 0x26d31ec1: DoPostCityInit(); return true;
        case 0xc2c09554: UpdateTravelStrategies(host_->SimulatorExemplar()); return true;
        case 0x08dac3e7:   // funding changed (Windows 0x0072420e): only the Mass Transit department moves the stop cost scale
            if (static_cast<std::uint32_t>(message->GetData2()) == 0xc921ceeb) UpdateTransitSwitchCostScale();
            return true;
        case 0xc53d10aa:
            if (message->GetData1() == 0xe7e2c2db && message->GetData2() == 0xc9133286) ReadSimulatorTunableValues(host_->SimulatorExemplar());
            return true;
        case 0x8a0d15da: AddNeighborConnection(int(message->GetData1()), int(message->GetData2()), int(message->GetData3())); return true;
        case 0xea0d163e: RemoveNeighborConnection(int(message->GetData1()), int(message->GetData2()), int(message->GetData3())); return true;
        case 0x99ef1142:
        case 0x99ef1143: {
            // Windows 0x00724301: only a network piece (type 0xc772bf98) counts; the flag (+0x91c) is set on its way out (0x00724556)
            if (message->GetData3() != 0xc772bf98) return true;
            networkChanged_ = true;
            auto* occupant = dynamic_cast<cSC4NetworkOccupant*>(static_cast<cISC4Occupant*>(message->GetVoid1()));
            if (occupant) DoNetworkOccupantChanged(occupant, type == 0x99ef1142);
            return true;
        }
        case 0xe8bda2e7: {
            // Windows 0x007245f5: a lot that leaves the livable state is handled on the message's copy alone (0x0071e2f0)
            if (message->GetData1() == 3) DoLotDeactivated(host_->LotFromMessage(message->GetIGZUnknown(), true));
            else if (message->GetData2() == 3) DoLotActivated(host_->LotFromMessage(message->GetIGZUnknown(), false));
            return true;
        }
        default: return true;
    }
}

// ---- the network model (traffic-network.md §4.2 - §4.6) ---------------------------------------------------------------------

void cSC4TrafficSimulator::DoConnectionsChanged(int x1, int z1, int x2, int z2) {
    if (cellsX_ <= 0 || cellsZ_ <= 0) return;
    if (shopping_) shopping_->roadsChanged = true;   // port: the shoppers' ways are checked at the next step 0
    const SC4RectInt32 r{std::max(x1 - 2, 0), std::max(z1 - 2, 0), std::min(x2 + 2, cellsX_ - 1), std::min(z2 + 2, cellsZ_ - 1)};
    InvalidateIntersectionData(r.x0, r.z0, r.x1, r.z1);
    for (int x = r.x0; x <= r.x1; ++x)
        for (int z = r.z0; z <= r.z1; ++z) {
            grid_[std::size_t(x)][std::size_t(z)].clear();
            CellConnections(x, z) = TrafficCellConnections{};
            if (!bridges_.empty()) bridges_.erase(CellKey(x, z));
        }
    std::vector<cSC4NetworkOccupant*> occupants;
    host_->NetworkOccupantsInRect(r.x0, r.z0, r.x1, r.z1, occupants);
    auto setConnection = [&](int x, int z, int entry, int exit, int t) {   // SetConnection 0x0070EAB0
        CellConnections(x, z).masks[std::size_t(t)] |= std::uint16_t(1u << (exit + 4 * entry));
        const int nx = x + kSideX[exit], nz = z + kSideZ[exit];
        if (PriorMarks(t) && unsigned(nx) < unsigned(cellsX_) && unsigned(nz) < unsigned(cellsZ_))
            CellConnections(nx, nz).priorCar[std::size_t((exit + 2) & 3)] |= std::uint16_t(0x1111u << entry);
    };
    // Lane continuity (RemoveBadElevatedPaths 0x00715940, §4.4): a car leaving through `exit` after entering from `entry` may only
    // have come from the previous cell's lanes that end near this piece's lane starts, next to elevated or highway pieces.
    auto laneContinuity = [&](int cx, int cz, cISC4PathInfo* paths, int entry, int exit) {
        if (!paths) return;
        std::vector<std::uint32_t> keys;
        paths->GetPathsFromEntryEdge(1, std::uint8_t(entry), keys);
        std::vector<cS3DVector3> starts;
        for (std::uint32_t key : keys) {
            if ((key & 0xff) != std::uint32_t(exit)) continue;
            if (const tPath* path = paths->GetPath(key, nullptr); path && !path->points.empty()) starts.push_back(path->points.front());
        }
        if (starts.empty()) return;
        const int px = cx + kSideX[entry], pz = cz + kSideZ[entry];
        std::vector<cSC4NetworkOccupant*> previous;
        if (unsigned(px) < unsigned(cellsX_) && unsigned(pz) < unsigned(cellsZ_)) host_->NetworkOccupantsInRect(px, pz, px, pz, previous);
        for (cSC4NetworkOccupant* other : previous) {
            cISC4PathInfo* otherPaths = other->HasAnyNetworkFlag(0x1f4f) ? other->GetPathInfo() : nullptr;
            if (otherPaths) {
                std::uint16_t mask = 0;
                for (const cS3DVector3& v : starts)
                    for (std::uint32_t key : otherPaths->GetPathsNearEndPoint(1, v, 0xff, std::uint8_t((entry + 2) & 3), 4.0f))
                        mask = std::uint16_t(mask | (1u << ((key >> 8) & 0xff)));
                std::uint16_t& word = CellConnections(cx, cz).priorCar[std::size_t(entry)];
                word = std::uint16_t((word & ~(0xfu << (4 * exit))) | (mask << (4 * exit)));
            }
            other->Release();
        }
    };
    // NAM.dll's vertical path separation (Windows hook 0071ab60, nam-dll PathJumping.cpp SetConnections): lane continuity for
    // cars, trains, light rail and monorail, each on its own path type, the prior-cell bits of every network ORed into the same
    // word; the entry/exit nibble is cleared first only while it still says "anything". Tunnel portal cells are skipped.
    const native::NamSettings* nam = native::NamOn();
    const bool namPaths = nam && nam->verticalPathSeparation;
    auto namLaneContinuity = [&](int cx, int cz, cISC4PathInfo* paths, int entry, int exit, int n) {
        std::uint16_t& word = CellConnections(cx, cz).priorCar[std::size_t(entry)];
        const std::uint16_t keep = std::uint16_t(~(0xfu << (4 * exit)));
        if ((word | keep) == 0xffff) word &= keep;
        if (!paths) return;
        const std::uint32_t pathType = kPathTypeOfNetwork[n];
        std::vector<std::uint32_t> keys;
        paths->GetPathsFromEntryEdge(pathType, std::uint8_t(entry), keys);
        const int px = cx + kSideX[entry], pz = cz + kSideZ[entry];
        for (std::uint32_t key : keys) {
            if ((key & 0xff) != std::uint32_t(exit)) continue;
            const tPath* path = paths->GetPath(key, nullptr);
            if (!path || path->points.empty()) continue;
            std::vector<cSC4NetworkOccupant*> previous;
            if (unsigned(px) < unsigned(cellsX_) && unsigned(pz) < unsigned(cellsZ_)) host_->NetworkOccupantsInRect(px, pz, px, pz, previous);
            for (cSC4NetworkOccupant* other : previous) {
                cISC4PathInfo* otherPaths = other->HasAnyNetworkFlag(0x1f4f) ? other->GetPathInfo() : nullptr;
                if (otherPaths) {
                    std::uint16_t mask = 0;
                    for (std::uint32_t k : otherPaths->GetPathsNearEndPoint(pathType, path->points.front(), 0xff,
                                                                            std::uint8_t((entry + 2) & 3), 4.0f))
                        mask = std::uint16_t(mask | (1u << ((k >> 8) & 0xff)));
                    word = std::uint16_t(word | ((mask & 0xf) << (4 * exit)));
                }
                other->Release();
            }
        }
    };
    for (cSC4NetworkOccupant* occupant : occupants) {
        bool takesPart = false;
        for (int k = 0; k < 13 && !takesPart; ++k) takesPart = kTakesPart[k] && occupant->IsOfType(std::uint32_t(k));
        if (takesPart && !occupant->HasAnyNetworkFlag(kNetworkFlagNoTraffic)) {
            float position[3] = {};
            static_cast<const cSC4NetworkOccupant*>(occupant)->GetPosition(position);
            int cx = 0, cz = 0;
            host_->PositionToCell(position[0], position[2], cx, cz);
            if (unsigned(cx) < unsigned(cellsX_) && unsigned(cz) < unsigned(cellsZ_)) {
                cISC4PathInfo* paths = nullptr;
                bool pathsFetched = false;
                for (int n = 0; n < 6; ++n) {
                    const std::uint32_t p = kPathTypeOfNetwork[n];
                    std::uint32_t count = 0;
                    for (int e = 0; e < 4; ++e) {
                        bool found = false;
                        for (int x = 0; x < 4; ++x) {
                            if (!occupant->PathConnectionExists(p, std::uint8_t(e), std::uint8_t(x))) continue;
                            ++count;
                            found = true;
                            for (int t = 0; t < 9; ++t) {
                                if (kNetworkOfType[t] != n) continue;
                                CellConnections(cx, cz).masks[std::size_t(t)] |= std::uint16_t(1u << (x + 4 * e));
                                if (t == 1 && !namPaths) {
                                    if (!pathsFetched) { paths = occupant->GetPathInfo(); pathsFetched = true; }
                                    laneContinuity(cx, cz, paths, e, x);
                                }
                            }
                            if (namPaths && n != 0 && n != 3 && !TunnelAt(cx, cz)) {   // car, train, light rail, monorail networks
                                if (!pathsFetched) { paths = occupant->GetPathInfo(); pathsFetched = true; }
                                namLaneContinuity(cx, cz, paths, e, x, n);
                            }
                        }
                        if (!found) {
                            if (!pathsFetched) { paths = occupant->GetPathInfo(); pathsFetched = true; }
                            if (paths && paths->GetPath(p, std::uint8_t(e), 0xff, 0, nullptr)) {   // the piece allows a turn-around
                                ++count;
                                for (int t = 0; t < 9; ++t)
                                    if (kNetworkOfType[t] == n) setConnection(cx, cz, e, e, t);
                            }
                        }
                    }
                    if ((count & 0xffff) == 0) continue;
                    std::vector<NetworkInfo>& cell = grid_[std::size_t(cx)][std::size_t(cz)];
                    NetworkInfo* info = FindNetworkInfo(n, cx, cz);
                    const bool only = !info;
                    if (!info) {
                        if (!cell.empty()) cell.back().flag7 = 0;   // creation quirk: the old tail's flags are cleared
                        cell.push_back(NetworkInfo{});
                        info = &cell.back();
                        info->networkType = std::uint8_t(n);
                    }
                    info->connectionCount = std::uint8_t(count);
                    info->potholePenalty = n == 1 && IsRoadDamaged(cx, cz) ? tunables_.potholePenalty : 0.0f;
                    if (occupant->HasAnyNetworkFlag(kNetworkFlagBridge)) info->flag7 |= 1;
                    const int type = RoadTypeOf(*occupant, n);
                    info->pieceType = std::uint8_t(type < 0 ? 0 : type);
                    info->highway = HighwayCell::None;   // of a cell with one road piece only
                    info->circle = n == 1 && only && occupant->IsTrafficCircleOffRing();
                    info->turningLane = n == 1 && only && type == 0 && occupant->IsRoadVariant();
                    info->inverseCapacity = type < 0 ? 1.0f : RoadInverseCapacity(*info);
                    if (n == 1 && highwayRules_ && only) SetHighwayCell(*occupant, cx, cz, *info);
                    else if (n == 1 && !only) bridges_.erase(CellKey(cx, cz));
                    for (int t = 0; t < 9; ++t) {
                        if (kNetworkOfType[t] != n) continue;
                        edgeDensities_.try_emplace(EdgeDensityKey(cx, cz, t, false));
                        edgeDensities_.try_emplace(EdgeDensityKey(cx, cz, t, true));
                    }
                }
            }
        }
        occupant->Release();
    }
    // 4. the transit switches over R grown by one more
    ApplyTransitSwitches(SC4RectInt32{std::max(r.x0 - 1, 0), std::max(r.z0 - 1, 0), std::min(r.x1 + 1, cellsX_ - 1), std::min(r.z1 + 1, cellsZ_ - 1)});
    // 5. the tunnels: every cell of the same rectangle that is a tunnel record's key is a portal (wormhole bit 2), whatever the
    // record carries (TN29)
    for (int x = std::max(r.x0 - 1, 0); x <= std::min(r.x1 + 1, cellsX_ - 1); ++x)
        for (int z = std::max(r.z0 - 1, 0); z <= std::min(r.z1 + 1, cellsZ_ - 1); ++z)
            if (TunnelAt(x, z)) CellConnections(x, z).wormhole |= 2;
    // 6. the ferries (traffic-network.md §4.9.2), over the same rectangle
    FerryConnectionsChanged(SC4RectInt32{std::max(r.x0 - 1, 0), std::max(r.z0 - 1, 0), std::min(r.x1 + 1, cellsX_ - 1), std::min(r.z1 + 1, cellsZ_ - 1)});
    networkChanged_ = subnetworksStale_ = true;
    continueSearch_ = false;
}

// ---- transit switches (traffic-network.md §4.7) -----------------------------------------------------------------------------

namespace {
constexpr std::uint32_t kPropertySwitchRules = 0xe90e25a1, kPropertySwitchTimeFactor = 0xe90e25a2, kPropertySwitchCapacity = 0xe90e25a3;
constexpr std::uint32_t kSubwayAccessOccupantType = 0x8a13918a;   // the subway entrance occupant a subway switch is entered at
constexpr std::uint32_t kPropertySwitchToll = 0x0bfc0a4c, kPropertySwitchIsIntersection = 0x4bfc47b0;
constexpr int kSwitchRotation[4][4] = {{2, 3, 0, 1}, {1, 2, 3, 0}, {0, 1, 2, 3}, {3, 0, 1, 2}};   // ROT[facing][i] (0x00AB3280)

// A float property that an exemplar may also hold as an integer.
bool SwitchFloatProperty(const cISCPropertyHolder* holder, std::uint32_t id, float& out) {
    if (cSCPropertyHelp::GetPropertyValue(holder, id, out)) return true;
    std::uint32_t whole = 0;
    if (!cSCPropertyHelp::GetPropertyValue(holder, id, whole)) return false;
    out = float(whole);
    return true;
}
}  // namespace

// Both grids cover the cells of the connection table (the original's: fixed 256 x 256, packed (x << 8) | z; the port's
// CellTableSide() a side, CellIndex); they exist once a switch does.
std::uint32_t cSC4TrafficSimulator::SwitchIdAt(int x, int z) const {
    const unsigned side = unsigned(CellTableSide());
    if (!(unsigned(x) < side && unsigned(z) < side) || switchIds_.empty()) return 0;
    return switchIds_[CellIndex(x, z)];
}

void cSC4TrafficSimulator::SetSwitchIdAt(int x, int z, std::uint32_t id) {
    const unsigned side = unsigned(CellTableSide());
    if (!(unsigned(x) < side && unsigned(z) < side)) return;
    if (switchIds_.empty()) {
        switchIds_.assign(std::size_t(side) * side, 0);
        switchModes_.assign(std::size_t(side) * side, 0);
    }
    switchIds_[CellIndex(x, z)] = id;
}

std::uint8_t cSC4TrafficSimulator::SwitchModeMaskAt(int x, int z) const {
    const unsigned side = unsigned(CellTableSide());
    if (!(unsigned(x) < side && unsigned(z) < side) || switchModes_.empty()) return 0;
    return switchModes_[CellIndex(x, z)];
}

// §4.7.2: four bytes per rule: 0x82 = kind 1 (else 0), the side bits (bit 7 - i = the i-th side, turned by the lot's facing), from, to.
// After a load the original (0x00715cb0) puts the building's rules behind the saved ones, so the list grows with each load. The
// duplicates change no connection.
void cSC4TrafficSimulator::ReadTransitSwitchRules(TransitSwitch& out, const std::vector<std::uint8_t>& bytes, int facing, bool append) {
    if (!append) out.rules.clear();
    out.toMask = 0;
    out.flags = 0;
    for (std::size_t i = 0; i + 4 <= bytes.size(); i += 4) {
        TransitSwitchRule rule;
        rule.kind = bytes[i] == 0x82 ? 1 : 0;
        for (int s = 0; s < 4; ++s) rule.side[kSwitchRotation[facing & 3][s]] = ((bytes[i + 1] >> (7 - s)) & 1) != 0;
        rule.from = bytes[i + 2];
        rule.to = bytes[i + 3];
        if (rule.kind == 0 && rule.to < 16) out.toMask = std::uint16_t(out.toMask | (1u << rule.to));
        switch (rule.to) {
            case 2: out.flags |= 0x01; break;
            case 3: out.flags |= 0x02; break;
            case 6: out.flags |= 0x04; break;
            case 7: out.flags |= 0x08; break;
            case 8: out.flags |= 0x10; break;
            default: break;
        }
        if ((rule.from == 6 && rule.to == 7) || (rule.from == 7 && rule.to == 6)) out.flags |= 0x40;
        out.rules.push_back(rule);
    }
}

// §4.7.1 steps 1-5: a lot whose building has the rules property becomes a switch over its rectangle.
// A subway switch's access point is the cell of the first subway entrance occupant (type 0x8a13918a) on the lot, else its NW cell.
bool cSC4TrafficSimulator::ActivateTransitSwitch(ITrafficLot* lot) {
    const cISCPropertyHolder* building = lot ? host_->LotBuildingProperties(lot) : nullptr;
    std::vector<std::uint8_t> bytes;
    if (!building || !cSCPropertyHelp::GetPropertyValue(building, kPropertySwitchRules, bytes)) return false;
    if (bytes.size() % 4 != 0) return false;
    SC4RectInt32 rect;
    lot->OccupiedRect(rect);
    if (switchIds_.empty()) {
        switchIds_.assign(std::size_t(CellTableSide()) * std::size_t(CellTableSide()), 0);   // 0x10000 up to 256 cells
        switchModes_.assign(std::size_t(CellTableSide()) * std::size_t(CellTableSide()), 0);
    }
    if (SwitchIdAt(rect.x0, rect.z0) != 0) DeactivateTransitSwitch(rect);   // port guard: activated twice
    TransitSwitch entry;
    entry.occupant = lot->Building();
    entry.cost = 1.0f;
    SwitchFloatProperty(building, kPropertySwitchTimeFactor, entry.cost);
    SwitchFloatProperty(building, kPropertySwitchCapacity, entry.capacity);
    SwitchFloatProperty(building, kPropertySwitchToll, entry.toll);
    cSCPropertyHelp::GetPropertyValue(building, kPropertySwitchIsIntersection, entry.countsAsIntersection);
    ReadTransitSwitchRules(entry, bytes, lot->Facing());
    if (entry.flags & 0x04) {
        entry.hasAccessPoint = true;
        int accessX = rect.x0, accessZ = rect.z0;
        if (!host_->FirstOccupantCellOfType(rect, kSubwayAccessOccupantType, accessX, accessZ)) {
            accessX = rect.x0;
            accessZ = rect.z0;
        }
        entry.accessX = std::uint16_t(accessX);   // a byte in the original
        entry.accessZ = std::uint16_t(accessZ);
    }
    std::uint8_t modes = 0;
    for (const TransitSwitchRule& rule : entry.rules)
        if (rule.kind == 0 && rule.from < 8) modes = std::uint8_t(modes | (1u << rule.from));
    const std::uint32_t id = nextSwitchId_++;
    for (int x = std::max(rect.x0, 0); x <= std::min(rect.x1, lastX_); ++x)
        for (int z = std::max(rect.z0, 0); z <= std::min(rect.z1, lastZ_); ++z) {
            switchIds_[CellIndex(x, z)] = id;
            switchModes_[CellIndex(x, z)] = modes;
        }
    if (Debug()) {
        std::fprintf(stderr, "traffic: transit switch %u at (%d,%d)..(%d,%d) facing %d capacity %.0f time factor %.2f flags %02x modes %02x, %zu rules:", id, rect.x0,
                     rect.z0, rect.x1, rect.z1, lot->Facing(), entry.capacity, entry.cost, entry.flags, modes, entry.rules.size());
        for (const TransitSwitchRule& rule : entry.rules)
            std::fprintf(stderr, " %s %d>%d sides %d%d%d%d;", rule.kind ? "out" : "in", rule.from, rule.to, rule.side[0], rule.side[1], rule.side[2], rule.side[3]);
        std::fprintf(stderr, "\n");
    }
    transitSwitches_[id] = std::move(entry);
    return true;
}

// 0x00720430 (the first steps of DoPostCityInit): the saved switches keep their ids, load, capacity, time factor, toll and access
// point, and the grids say which cells they cover. Each building's rules that are not
// among the saved ones are added; a subway switch without an access point gets its building's first cell.
void cSC4TrafficSimulator::RestoreTransitSwitches(std::vector<std::unique_ptr<ITrafficLot>>& lots) {
    const auto identity = [](cIGZUnknown* object) -> void* {   // the object's cIGZUnknown, whatever interface points at it
        void* unknown = nullptr;
        if (!object || !object->QueryInterface(1, &unknown)) return object;
        static_cast<cIGZUnknown*>(unknown)->Release();
        return unknown;
    };
    nextSwitchId_ = std::max(loaded_.nextSwitchId, 1u);
    if (loaded_.switches.empty()) return;
    std::unordered_map<void*, ITrafficLot*> lotOf;
    for (auto& lot : lots)
        if (cIGZUnknown* object = lot->Building() ? host_->BuildingObject(lot->Building()) : nullptr) lotOf[identity(object)] = lot.get();
    for (const LoadedCycle::SavedSwitch& saved : loaded_.switches) {
        const auto found = saved.building.get() ? lotOf.find(identity(saved.building.get())) : lotOf.end();
        if (saved.id == 0 || found == lotOf.end()) continue;   // port guard: a switch whose building is gone
        ITrafficLot* lot = found->second;
        TransitSwitch entry = saved.entry;
        entry.occupant = lot->Building();
        std::vector<std::uint8_t> bytes;
        if (const cISCPropertyHolder* building = host_->LotBuildingProperties(lot)) cSCPropertyHelp::GetPropertyValue(building, kPropertySwitchRules, bytes);
        ReadTransitSwitchRules(entry, bytes, lot->Facing(), true);
        // The original keeps the building's rules a second time at every load, and every save writes them all; here each stays once.
        std::vector<TransitSwitchRule> once;
        for (const TransitSwitchRule& rule : entry.rules)
            if (std::find(once.begin(), once.end(), rule) == once.end()) once.push_back(rule);
        entry.rules = std::move(once);
        if (!(entry.flags & 0x04)) {
            entry.hasAccessPoint = false;
        } else if (!entry.hasAccessPoint) {
            entry.hasAccessPoint = true;
            void* occupant = nullptr;
            if (saved.building.get()->QueryInterface(kGZIID_cISC4Occupant, &occupant) && occupant) {
                SC4CellRect cells{};
                static_cast<cISC4Occupant*>(occupant)->GetBoundingCityCells(cells);
                static_cast<cISC4Occupant*>(occupant)->Release();
                entry.accessX = std::uint16_t(cells.x0);
                entry.accessZ = std::uint16_t(cells.z0);
            }
        }
        nextSwitchId_ = std::max(nextSwitchId_, saved.id + 1);
        transitSwitches_[saved.id] = std::move(entry);
    }
    const auto* ids = dynamic_cast<cSC4SimGrid<std::uint32_t>*>(loaded_.switchIdGrid.get());
    const auto* modes = dynamic_cast<cSC4SimGrid<std::uint8_t>*>(loaded_.switchModeGrid.get());
    if (!ids || !modes) return;
    const int width = std::min({ids->GetTractCountX(), modes->GetTractCountX(), cellsX_});
    const int height = std::min({ids->GetTractCountZ(), modes->GetTractCountZ(), cellsZ_});
    for (int x = 0; x < width; ++x)
        for (int z = 0; z < height; ++z) {
            const std::uint32_t id = ids->GetTractValue(x, z);
            if (id == 0 || !transitSwitches_.count(id)) continue;
            SetSwitchIdAt(x, z, id);
            switchModes_[CellIndex(x, z)] = modes->GetTractValue(x, z);
        }
}

// §4.7.5 step 1: the switch at the rectangle's NW cell goes, with its cells of both grids.
bool cSC4TrafficSimulator::DeactivateTransitSwitch(const SC4RectInt32& rect) {
    const std::uint32_t id = SwitchIdAt(rect.x0, rect.z0);
    if (id == 0) return false;
    transitSwitches_.erase(id);
    for (int x = std::max(rect.x0, 0); x <= std::min(rect.x1, lastX_); ++x)
        for (int z = std::max(rect.z0, 0); z <= std::min(rect.z1, lastZ_); ++z) {
            switchIds_[CellIndex(x, z)] = 0;
            switchModes_[CellIndex(x, z)] = 0;
        }
    return true;
}

// §4.7.4: every switch cell of the rectangle loses its own connections (the subway's stay) and gets what its rules give: travel
// inside the lot, the type changes on the way in from each neighbour cell and on the way out to it.
void cSC4TrafficSimulator::ApplyTransitSwitches(const SC4RectInt32& r1) {
    if (switchIds_.empty()) return;
    const auto inCity = [this](int x, int z) { return x >= 0 && z >= 0 && x <= lastX_ && z <= lastZ_; };
    auto setConnection = [&](int x, int z, int entry, int exit, int t) {   // SetConnection 0x0070EAB0
        if (t < 0 || t > 8) return;                                         // port guard: no shipped rule names another type
        CellConnections(x, z).masks[std::size_t(t)] |= std::uint16_t(1u << (exit + 4 * entry));
        const int nx = x + kSideX[exit], nz = z + kSideZ[exit];
        if (PriorMarks(t) && inCity(nx, nz)) CellConnections(nx, nz).priorCar[std::size_t((exit + 2) & 3)] |= std::uint16_t(0x1111u << entry);
    };
    const auto hasExit = [&](int x, int z, int t, int exit) {   // some entry of the cell leads out through `exit`
        return ((CellConnections(x, z).masks[std::size_t(t)] >> exit) & 0x1111) != 0;
    };
    const auto setSwitch = [&](int x, int z, int from, int side, int to) {
        std::uint16_t& word = CellConnections(x, z).switches[std::size_t(from)];
        word = std::uint16_t((word & ~(0xfu << (4 * side))) | (std::uint32_t(to & 0xf) << (4 * side)));
    };
    for (int x = r1.x0; x <= r1.x1; ++x)
        for (int z = r1.z0; z <= r1.z1; ++z) {
            const std::uint32_t id = SwitchIdAt(x, z);
            if (id == 0) continue;
            const TransitSwitch& sw = transitSwitches_[id];
            TrafficCellConnections& cell = CellConnections(x, z);
            for (int t = 0; t < 9; ++t) {
                if (t == 6) continue;
                cell.masks[std::size_t(t)] = 0;
                cell.switches[std::size_t(t)] = 0xffff;
            }
            for (int d = 0; d < 4; ++d) {
                const int nx = x + kSideX[d], nz = z + kSideZ[d];
                if (!inCity(nx, nz)) continue;
                if (SwitchIdAt(nx, nz) == id) {
                    for (const TransitSwitchRule& rule : sw.rules) {
                        if (rule.kind != 0 || !rule.side[d]) continue;
                        for (int k = 0; k < 4; ++k)
                            if (rule.side[k]) setConnection(x, z, k, d, rule.to);
                    }
                    continue;
                }
                const int ns = (d + 2) & 3;   // the neighbour's side that faces this cell
                for (const TransitSwitchRule& rule : sw.rules) {
                    if (!rule.side[d] || rule.from > 8 || rule.to > 8) continue;
                    if (rule.kind == 1) {   // out of the switch onto the neighbour
                        if (FindNetworkInfo(kNetworkOfType[rule.to], nx, nz)) {
                            if (rule.from == rule.to) {
                                for (int k = 0; k < 4; ++k) setConnection(x, z, k, d, rule.from);
                            } else {
                                setSwitch(x, z, rule.from, d, rule.to);
                            }
                        }
                        for (int k = 0; k < 4; ++k)
                            if (k != ns && hasExit(nx, nz, rule.to, k)) setConnection(nx, nz, ns, k, rule.to);
                    } else {                // from the neighbour into the switch
                        if (FindNetworkInfo(kNetworkOfType[rule.from], nx, nz)) {
                            if (rule.from != rule.to) {
                                setSwitch(nx, nz, rule.from, ns, rule.to);
                            } else {
                                for (int j = 0; j < 4; ++j)
                                    if ((CellConnections(nx, nz).masks[std::size_t(rule.from)] >> (4 * j)) & 0xf) setConnection(nx, nz, j, ns, rule.from);
                            }
                        }
                        if (rule.from == 1)
                            for (int k = 0; k < 4; ++k)
                                if (k != ns && hasExit(nx, nz, 1, k)) setConnection(nx, nz, ns, k, 1);
                    }
                }
            }
        }
}

// port (mod "realistic"): a roundabout is the edge of a square of 2x2 to 5x5 cells of local road (road, street, one-way, dirt road)
// that cars can drive all the way round one way and never the other. Not one: a cell of it with road on all four sides (a road
// goes through) or with a link off the map. A one-way city block of 4x4 or 5x5 looks the same, so these two count only with no lot
// and no network piece above ground inside the edge. Known limit: a 2x2 or 3x3 block that other roads only meet at T joins, or an
// empty larger one, looks the same.
bool cSC4TrafficSimulator::OneWayRing(int x0, int z0, int span) const {
    constexpr std::uint32_t kLocalRoad = 1u << 0 | 1u << 3 | 1u << 10 | 1u << 11;   // network types
    // the edge of `span` + 1 cells from (x0, z0), walked clockwise, driven clockwise or (`against`) the other way
    const auto drives = [this, x0, z0, span](bool against) {
        int cx = x0, cz = z0;
        for (int i = 0; i < 4 * span; ++i) {
            if (unsigned(cx) >= unsigned(cellsX_) || unsigned(cz) >= unsigned(cellsZ_)) return false;
            const NetworkInfo* info = FindNetworkInfo(1, cx, cz);
            if (!info || !((kLocalRoad >> info->pieceType) & 1)) return false;
            const int ahead = (2 + i / span) & 3;                      // the side the walk leaves through: E, S, W, N
            const int behind = (ahead + (i % span ? 2 : 1)) & 3;       // and came in through (a corner turns)
            const int from = against ? ahead : behind, to = against ? behind : ahead;
            const unsigned mask = CellConnections(cx, cz).masks[1];
            if (!((mask >> (to + 4 * from)) & 1) || (mask & (0x1111u << from))) return false;
            int roads = 0;
            for (int side = 0; side < 4; ++side) {
                if (!((mask >> (4 * side)) & 0xf) && !(mask & (0x1111u << side))) continue;
                ++roads;
                if (unsigned(cx + kSideX[side]) >= unsigned(cellsX_) || unsigned(cz + kSideZ[side]) >= unsigned(cellsZ_)) return false;
            }
            if (roads == 4) return false;
            cx += kSideX[ahead];
            cz += kSideZ[ahead];
        }
        return true;
    };
    return drives(false) || drives(true);
}

bool cSC4TrafficSimulator::Roundabout(int x, int z) const {
    if (!realisticJunctions_) return false;
    const auto builtInside = [this](int x0, int z0, int span) {
        for (int x = x0 + 1; x < x0 + span; ++x)
            for (int z = z0 + 1; z < z0 + span; ++z)
                if (host_->CellHasLot(x, z)) return true;
        std::vector<cSC4NetworkOccupant*> pieces;
        host_->NetworkOccupantsInRect(x0 + 1, z0 + 1, x0 + span - 1, z0 + span - 1, pieces);
        bool built = false;
        for (cSC4NetworkOccupant* piece : pieces) {
            built = built || !(piece->IsOfType(4) || piece->IsOfType(7));   // pipes and subway tunnels are underground
            piece->Release();
        }
        return built;
    };
    for (int span = 1; span <= 4; ++span)
        for (int x0 = x - span; x0 <= x; ++x0)
            for (int z0 = z - span; z0 <= z; ++z0)
                if ((x == x0 || x == x0 + span || z == z0 || z == z0 + span) && OneWayRing(x0, z0, span) &&
                    (span < 3 || !builtInside(x0, z0, span)))
                    return true;
    return false;
}

// port (mod "realistic"): a lot came or went: the cells of every 4x4 or 5x5 ring whose inside it reaches need their capacities
// again. (A road or rail there is a connection change, which already reaches them.)
void cSC4TrafficSimulator::InsideRingChanged(int x0, int z0, int x1, int z1) {
    if (!realisticJunctions_) return;
    for (int span = 3; span <= 4; ++span)
        for (int cx = x0 - span + 1; cx < x1; ++cx)
            for (int cz = z0 - span + 1; cz < z1; ++cz)
                if (OneWayRing(cx, cz, span)) InvalidateIntersectionData(cx, cz, cx + span, cz + span);
}

// ---- port (mod "realistic"): highway ramps and bridges ------------------------------------------------------------------------------
//
// A one-lane ramp carries 1,200 cars (2,000 an hour, where the game's 4,000 stand for three lanes), not the 4,000 of its road type. On
// a bridge cell each level has its own cars, capacity and speed, where the game adds both up on the wider road. Both come from the
// lanes of the piece. Only with the shipped highway capacity: the Network Addon Mod and other traffic mods count in other units. Nor with
// a tuning that keeps part of the cars from pass to pass: a level's share of those is in no count.

constexpr float kShippedHighwayCapacity = 4000.0f, kRampInverseCapacity = 1.0f / 1200.0f;

float cSC4TrafficSimulator::PeakLoad(int x, int z) const {
    if (!peakRatio_ || x < 0 || z < 0 || x >= cellsX_ || z >= cellsZ_ || BridgeLevels(x, z)) return 0.0f;
    return peakRatio_->GetTractValue(x, z);
}

const std::array<BridgeLevel, 2>* cSC4TrafficSimulator::BridgeLevels(int x, int z) const {
    const auto it = bridges_.find(CellKey(x, z));
    return it == bridges_.end() ? nullptr : &it->second;
}

float cSC4TrafficSimulator::RoadInverseCapacity(const NetworkInfo& info) const {
    if (info.highway == HighwayCell::Ramp) return kRampInverseCapacity;
    if (info.highway == HighwayCell::TwoRamps) return kRampInverseCapacity / 2;
    return tunables_.inverse_e58[info.pieceType] / (info.turningLane ? 1.25f : 1.0f);   // port (mod "roadstyles"): a quarter more
}

std::string cSC4TrafficSimulator::HighwayKind(int x, int z) const {
    static constexpr const char* kKinds[] = {"", "Highway ramp, 1 lane, ", "2 highway ramps, 1 lane each, ", "Highway merge", "Highway exit",
                                             "Bridge, each level with its own traffic"};
    const NetworkInfo* info = GetNetworkInfo(1, x, z);
    std::string kind = kKinds[info ? std::size_t(info->highway) : 0];
    if (info && (info->highway == HighwayCell::Ramp || info->highway == HighwayCell::TwoRamps)) {   // as it is: less near an intersection
        const std::string cars = std::to_string(std::lround(1.0f / info->inverseCapacity));
        kind += cars.size() > 3 ? cars.substr(0, cars.size() - 3) + "," + cars.substr(cars.size() - 3) : cars;
    }
    return kind;
}

void cSC4TrafficSimulator::SetHighwayCell(cSC4NetworkOccupant& piece, int x, int z, NetworkInfo& info) {
    constexpr std::uint32_t kPartOfIntersection = 0x100000;   // set on the pieces of the highway intersection rules
    cISC4PathInfo* paths = piece.GetPathInfo();
    if (!paths || (!piece.IsOfType(2) && !piece.IsOfType(12))) return;
    struct Axis { float low = FLT_MAX, high = -FLT_MAX; int lanes = 0; } axes[2];   // by the side entered through: west-east, north-south
    bool straight = true;
    int links = 0, fewest = INT32_MAX, most = 0;
    unsigned entries = 0, exits = 0;   // the sides used
    for (int e = 0; e < 4; ++e) {
        std::vector<std::uint32_t> keys;
        paths->GetPathsFromEntryEdge(1, std::uint8_t(e), keys);
        for (std::uint32_t key : keys)
            if (const tPath* path = paths->GetPath(key, nullptr))
                for (const cS3DVector3& point : path->points) {
                    axes[e & 1].low = std::min(axes[e & 1].low, point.y);
                    axes[e & 1].high = std::max(axes[e & 1].high, point.y);
                }
        for (int o = 0; o < 4; ++o) {
            const int lanes = paths->GetLaneCount(1, std::uint8_t(e), std::uint8_t(o));
            if (lanes == 0) continue;
            ++links;
            entries |= 1u << e;
            exits |= 1u << o;
            straight = straight && (o == (e ^ 2) || o == e);   // back out of its own side stays on its road too
            axes[e & 1].lanes = std::max(axes[e & 1].lanes, lanes);
            fewest = std::min(fewest, lanes);
            most = std::max(most, lanes);
        }
    }
    const bool intersection = piece.HasNetworkFlag(kPartOfIntersection);
    // A bridge: both roads straight, no turn from one to the other, no stop, and at least 2 m from one to the other all over the cell
    if (straight && axes[0].lanes && axes[1].lanes && !paths->IsIntersection(1) &&
        std::max(axes[0].low - axes[1].high, axes[1].low - axes[0].high) >= 2.0f) {
        std::array<BridgeLevel, 2> levels;
        for (int a = 0; a < 2; ++a) {   // an intersection's own ramps have no road type at their sides
            const int type = RoadTypeOf(piece, 1, 5u << a);
            if (type < 0 && !(intersection && axes[a].lanes == 1)) return;
            levels[std::size_t(a)].pieceType = type < 0 ? info.pieceType : std::uint8_t(type);
            levels[std::size_t(a)].inverseCapacity = type < 0 ? kRampInverseCapacity : tunables_.inverse_e58[std::size_t(type)];
        }
        SumBridge(x, z, levels);
        bridges_[CellKey(x, z)] = levels;
        info.highway = HighwayCell::Bridge;
        return;
    }
    if (!intersection || links == 0) return;
    const auto two = [](unsigned sides) { return (sides & (sides - 1)) != 0; };   // two ramps: neither starts nor ends together
    if (most == 1) info.highway = links == 2 && two(entries) && two(exits) ? HighwayCell::TwoRamps : HighwayCell::Ramp;
    else if (links == 2 && fewest == 1 && (exits & (exits - 1)) == 0) info.highway = HighwayCell::Merge;
    else if (links == 2 && fewest == 1 && (entries & (entries - 1)) == 0) info.highway = HighwayCell::Exit;
    info.inverseCapacity = RoadInverseCapacity(info);
}

// The cars on each level, from the counts by side of this pass (an exact sum below 65,535 a turn). Between its cell's turn in state 2,
// which empties the volume, and state 6, which clears the counts, the counts are no longer in the volume. What the volume holds
// beyond them, the background traffic, is on both levels.
void cSC4TrafficSimulator::SumBridge(int x, int z, std::array<BridgeLevel, 2>& levels) const {
    bool counted = (cycleState_ < 3 || cycleState_ > 7) && cycleState_ != 11;
    if (cycleState_ == 2) counted = scan_.state == 0 || (scan_.state == 1 && (z > scan_.z || (z == scan_.z && x > scan_.x)));
    float rest = volume_[1] ? volume_[1]->GetCellValue(x, z) : 0.0f;
    levels[0].volume = levels[1].volume = 0.0f;
    for (int t = 0; t < 9 && counted; ++t) {
        if (kNetworkOfType[t] != 1 || !tunables_.travelTypeEnabled[std::size_t(t)]) continue;
        const float weight = t == kTruckTravelType ? truckWeight_ : 1.0f;
        for (const bool evening : {false, true}) {
            const TrafficEdgeDensity& density = GetTrafficEdgeDensity(x, z, t, evening);
            for (std::size_t k = 0; k < 16; ++k) levels[(k >> 2) & 1].volume += float(density.current[k]) * weight;
        }
    }
    rest = std::max(rest - levels[0].volume - levels[1].volume, 0.0f);
    for (BridgeLevel& level : levels) level.volume += rest;
}

void cSC4TrafficSimulator::SetTrafficCircle(int x, int z, bool circle) {
    NetworkInfo* info = FindNetworkInfo(1, x, z);
    if (!info) return;
    info->circle = circle;
    InvalidateIntersectionData(x, z, x, z);
}

// §4.6: car capacity falls near intersections (the tuned factors 0.7 / 0.8 / 0.9 at 0 / 1 / 2 cells).
// Port (mod "realistic"): a roundabout's cells are no intersections. A road changed beside a ring reaches the ring's far side (5)
// and its approaches (n - 1 = 2); the dirty rectangle, DoConnectionsChanged's 2 cells and n + 2 more, covers both. A bridge's
// levels do not meet either: no intersection, and as on every elevated piece none near it counts. A traffic circle counts as an
// intersection one cell further away than it is (0.8 on its cell, 0.9 beside it); where intersections meet, the nearest counts.
// The quarter more of a turning lane (mod "roadstyles") counts on a circle's cell as on a crossing's: 1,000 where that has 875.
// Its piece learns here whether it is part of a ring, so that its look, lights and name change with the capacity.
void cSC4TrafficSimulator::UpdateIntersectionData() {
    if (!IntersectionDirty() || cellsX_ <= 0) return;
    const int n = tunables_.count_ec0;
    const int reach = realisticJunctions_ ? n + 2 : n;
    int x0, z0, x1, z1;
    GetIntersectionDirtyRect(x0, z0, x1, z1);
    x0 = std::max(x0 - reach, 0); z0 = std::max(z0 - reach, 0);
    x1 = std::min(x1 + reach, cellsX_ - 1); z1 = std::min(z1 + reach, cellsZ_ - 1);
    intersectionDirty_ = false;
    struct Frame { int x, z, depth, side; };
    // the cells away an intersection on this cell counts from: 0, a traffic circle 1; -1: none
    const auto junction = [this](const NetworkInfo& at, int x, int z) {
        return at.connectionCount > 2 && at.highway != HighwayCell::Bridge && !Roundabout(x, z) ? int(at.circle) : -1;
    };
    for (int x = x0; x <= x1; ++x)
        for (int z = z0; z <= z1; ++z) {
            NetworkInfo* info = FindNetworkInfo(1, x, z);
            if (!info || info->pieceType == 2 || info->highway == HighwayCell::Bridge) continue;
            if (info->circle) {
                std::vector<cSC4NetworkOccupant*> pieces;
                host_->NetworkOccupantsInRect(x, z, x, z, pieces);
                for (cSC4NetworkOccupant* piece : pieces) {
                    if (piece->IsTrafficCircleOffRing()) piece->SetOnRing(Roundabout(x, z));
                    piece->Release();
                }
            }
            int best = n + 1;
            if (const int own = junction(*info, x, z); own >= 0) best = own;   // a circle's own cell: none can be nearer than 1
            else {
                std::vector<Frame> stack{{x, z, 0, 0}};
                while (!stack.empty()) {
                    Frame& f = stack.back();
                    if (f.side == 0) {   // entering the cell
                        const NetworkInfo* here = FindNetworkInfo(1, f.x, f.z);
                        if (const int away = f.depth > 0 && here ? junction(*here, f.x, f.z) : -1; away >= 0) best = std::min(best, f.depth + away);
                        if (!here || f.depth >= best || (CellConnections(f.x, f.z).wormhole & 2)) { stack.pop_back(); continue; }
                    }
                    if (f.side >= 4) { stack.pop_back(); continue; }
                    const int side = f.side++;
                    const std::uint16_t conn = CellConnections(f.x, f.z).masks[1];
                    bool exits = false;
                    for (int e = 0; e < 4; ++e) exits = exits || ((conn >> (side + 4 * e)) & 1);
                    const int nx = f.x + kSideX[side], nz = f.z + kSideZ[side];
                    if (exits && unsigned(nx) < unsigned(cellsX_) && unsigned(nz) < unsigned(cellsX_))
                        stack.push_back({nx, nz, f.depth + 1, 0});
                }
            }
            info->inverseCapacity = RoadInverseCapacity(*info);
            if (best < n && std::size_t(best) < tunables_.inverse_ec8.size())
                info->inverseCapacity = info->inverseCapacity * tunables_.inverse_ec8[std::size_t(best)];
        }
}

void cSC4TrafficSimulator::BumpCellCount(int type, bool inserted) {
    std::uint32_t& c = cellCounts_[std::size_t(type)];
    if (inserted) ++c;
    else if (c > 0) --c;
}

void cSC4TrafficSimulator::SyncBudgetCounters() {
    counters_.c908 = cellCounts_[0]; counters_.c90c = cellCounts_[1]; counters_.c910 = cellCounts_[2]; counters_.c914 = cellCounts_[3];
    counters_.c920 = cellCounts_[6]; counters_.c924 = cellCounts_[7]; counters_.c928 = cellCounts_[8]; counters_.c92c = cellCounts_[9];
    counters_.c930 = cellCounts_[10]; counters_.c938 = cellCounts_[12];
}

// §3.6: the per-type cell counts (and the department costs from them) and the intact / damaged road and rail cell sets.
void cSC4TrafficSimulator::NetworkBookkeeping(cSC4NetworkOccupant* occupant, bool inserted) {
    float position[3] = {};
    static_cast<const cSC4NetworkOccupant*>(occupant)->GetPosition(position);
    int x = 0, z = 0;
    host_->PositionToCell(position[0], position[2], x, z);
    // the original keys the cell as ((x & 0xff) << 8) | (z & 0xff); the port's CellKey is the same cell, wide enough for 512
    const std::uint32_t key = WideCells() ? CellKey(x, z) : CellKey(x & 0xff, z & 0xff);
    auto roadChanged = [&](int t) {   // DoRoadChanged 0x007155D0
        BumpCellCount(t, inserted);
        SyncBudgetCounters();
        UpdateRoadsBudget();
        if (t == 2 || t == 12) return;
        if (inserted) healthyRoads_.Insert(key), ++roadPotholeTotal_;
        else {
            if (!healthyRoads_.Erase(key) && damagedRoads_.Erase(key)) {
                --roadPotholeCount_;
                --statRoadPotholes_;
                host_->PostPotholeMessage3(x, z, 0);
            }
            --roadPotholeTotal_;
        }
    };
    if (occupant->IsOfType(6)) roadChanged(6);
    if (occupant->IsOfType(0)) roadChanged(0);
    for (int t : {10, 3, 2, 12})
        if (occupant->IsOfType(std::uint32_t(t))) { roadChanged(t); break; }
    if (occupant->IsOfType(1)) {   // DoRailChanged 0x00715790
        BumpCellCount(1, inserted);
        if (!occupant->IsOfType(0) && !occupant->IsOfType(3)) {
            std::uint32_t ox = 0, oz = 0;
            occupant->GetOccupiedCell(ox, oz);
            const std::uint32_t railKey = WideCells() ? CellKey(int(ox), int(oz)) : CellKey(int(ox & 0xff), int(oz & 0xff));
            if (inserted) healthyRail_.Insert(railKey), ++railPotholeTotal_;
            else {
                if (!healthyRail_.Erase(railKey) && damagedRail_.Erase(railKey)) {
                    --railPotholeCount_;
                    --statRoadPotholes_;   // quirk: the road pothole count
                    host_->PostPotholeMessage3(int(ox), int(oz), 0);
                }
                --railPotholeTotal_;
            }
        }
        SyncBudgetCounters();
        UpdateMassTransitBudget();
    }
    if (occupant->IsOfType(7) && !(occupant->GetNetworkFlag() & 0x80000000u)) {
        BumpCellCount(7, inserted);
        SyncBudgetCounters();
        UpdateMassTransitBudget();
    }
}

// traffic-network.md §4.8 (0x007140E0, Mac i386 0x0005dcd6). The key is the portal's cell. Removed: the record goes (the rebuild
// that follows clears the wormhole bit). Inserted: nothing without a paired portal or without one of the network types 2, 6, 0,
// 1, 10, 12, 9; otherwise the record (found or made, then overwritten) holds the other portal's cell, the travel-type mask (every
// type but Walk: the test meant to use the type's transit networks always passes) and per travel type the straight-line length
// between the portals x 1 / max speed x 1/16.
void cSC4TrafficSimulator::DoTunnelChanged(cSC4NetworkOccupant* portal, bool inserted) {
    float position[3] = {};
    static_cast<const cSC4NetworkOccupant*>(portal)->GetPosition(position);   // vslot 0x148
    int x = 0, z = 0;
    host_->PositionToCell(position[0], position[2], x, z);
    // the original: (x << 8) | (z & 0xff) in 16 bits
    const std::uint32_t key = WideCells() ? CellKey(x, z) : CellKeyFromNarrow(std::uint16_t((x << 8) | (z & 0xff)));
    if (!inserted) {
        tunnels_.erase(key);
        return;
    }
    void* raw = nullptr;
    if (!portal->QueryInterface(kGZCLSID_cSC4NetworkTunnelOccupant, &raw) || !raw) return;
    auto* tunnel = static_cast<cSC4NetworkTunnelOccupant*>(raw);
    cSC4NetworkOccupant* other = tunnel->GetOtherEndOccupant();   // the member read directly (no interface), as the original does
    tunnel->Release();
    if (!other) return;
    other->AddRef();
    float far[3] = {};
    static_cast<const cSC4NetworkOccupant*>(other)->GetPosition(far);
    int ox = 0, oz = 0;
    host_->PositionToCell(far[0], far[2], ox, oz);
    other->Release();
    int type = -1;
    for (int candidate : {2, 6, 0, 1, 10, 12, 9}) {
        if (portal->IsOfType(std::uint32_t(candidate))) {
            type = candidate;
            break;
        }
    }
    // NAM.dll's tunnels (its hook at Windows 00714222): after monorail, dirt road (RHW), street and light rail portals.
    if (const native::NamSettings* nam = native::NamOn(); type < 0 && nam && nam->tunnels) {
        for (int candidate : {11, 3, 8}) {
            if (portal->IsOfType(std::uint32_t(candidate))) {
                type = candidate;
                break;
            }
        }
    }
    if (type < 0) return;
    TunnelInfo record;
    record.otherX = WideCells() ? std::uint16_t(ox) : std::uint16_t(std::uint8_t(ox));   // bytes in the original
    record.otherZ = WideCells() ? std::uint16_t(oz) : std::uint16_t(std::uint8_t(oz));
    for (int t = 1; t < 9; ++t) record.travelTypes = std::uint16_t(record.travelTypes | (1u << t));
    const float dx = position[0] - far[0], dy = position[1] - far[1], dz = position[2] - far[2];
    const float length = std::sqrt(dz * dz + dy * dy + dx * dx);
    for (int t = 0; t < 9; ++t) record.cost[std::size_t(t)] = length * tunables_.inverseMaximumSpeed[std::size_t(t)][std::size_t(type)] * 0.0625f;
    record.networkType = std::uint16_t(type);
    tunnels_[key] = record;
}

// §3.6 bookkeeping, then the network part (traffic-network.md §3).
void cSC4TrafficSimulator::DoNetworkOccupantChanged(cSC4NetworkOccupant* occupant, bool inserted) {
    NetworkBookkeeping(occupant, inserted);
    float position[3] = {};
    static_cast<const cSC4NetworkOccupant*>(occupant)->GetPosition(position);
    int x = 0, z = 0;
    host_->PositionToCell(position[0], position[2], x, z);
    bool takesPart = false;
    for (int k = 0; k < 13 && !takesPart; ++k) takesPart = kTakesPart[k] && occupant->IsOfType(std::uint32_t(k));
    if (takesPart) {   // a tunnel portal (QI 0x8a4bd52b)
        void* raw = nullptr;
        if (occupant->QueryInterface(kGZCLSID_cSC4NetworkTunnelOccupant, &raw) && raw) {
            DoTunnelChanged(occupant, inserted);
            static_cast<cSC4NetworkTunnelOccupant*>(raw)->Release();
        }
    }
    if (!takesPart || unsigned(x) >= unsigned(cellsX_) || unsigned(z) >= unsigned(cellsZ_)) return;
    if (!inserted) {
        for (int t = 0; t < 9; ++t) {
            edgeDensities_.erase(EdgeDensityKey(x, z, t, false));
            edgeDensities_.erase(EdgeDensityKey(x, z, t, true));
        }
        if (!mapDensities_.empty()) mapDensities_[std::size_t(x) * std::size_t(cellsZ_) + std::size_t(z)] = {};   // a map pass between two slices
    }
    DoConnectionsChanged(x, z, x, z);
}

// ---- lots (§4.1.3) ----------------------------------------------------------------------------------------------------------

void cSC4TrafficSimulator::DoLotActivated(ITrafficLot* lot) {
    if (!lot) return;
    // traffic-network.md §4.7.1 / §4.9.1: a station's lot or a ferry terminal's (its building has property 0x0bd86fd3, whether or
    // not the terminal is accepted), then the rebuild over the lot
    const bool station = ActivateTransitSwitch(lot);
    const cISCPropertyHolder* building = host_->LotBuildingProperties(lot);
    const bool ferry = building && building->HasProperty(0x0bd86fd3);
    if (ferry) DoFerryTerminalActivated(lot);
    if (station || ferry) {
        SC4RectInt32 rect;
        lot->OccupiedRect(rect);
        DoConnectionsChanged(rect.x0, rect.z0, rect.x1, rect.z1);
    }
    cISCPropertyHolder* holder = lot->Properties();
    int lx = 0, lz = 0;
    lot->Location(lx, lz);
    if (holder) {
        const std::uint32_t buckets = tunables_.value_ea4 ? tunables_.value_ea4 : 1;
        const std::uint32_t b = strategyBucketCounter_;
        platform::DetTrace("trafficlot", (std::uint64_t(std::uint32_t(lx)) << 32) | std::uint32_t(lz));
        strategyBucketCounter_ = (strategyBucketCounter_ + 1) % buckets;
        cSCPropertyHelp::SetPropertyValue(holder, kLotStrategyBucket, b);
        strategyBuckets_.emplace(b, std::make_pair(lx, lz));
        cSCPropertyHelp::SetPropertyValue(holder, kLotStrategyDraw, std::uint8_t(random_->RandomUint32Uniform(100)));
    }
    // Windows 0x00723fe6: the building's transit budget item moves to the lot and into the budget. The costs of the
    // station items add up in the total the strike check reads (+0x778); a lot without one may carry the other purpose.
    bool added = false;
    std::int64_t cost = 0;
    if (host_->AddLotBudgetItem(lot, kBudgetPurposeTransitStation, added, cost)) {
        if (added) strikeEligible_ += cost;
    } else {
        host_->AddLotBudgetItem(lot, kBudgetPurposeTransitOther, added, cost);
    }
    if (cycleState_ == 10 || !holder) return;
    std::uint8_t bits = 0;
    for (int k = 0; k < 4; ++k)
        if (GetMaxTripCapacity(holder, std::uint32_t(k)) > 0) {
            bits = std::uint8_t(bits | (1u << k));
            ++connectionCounts_[std::size_t(k)];
        }
    SC4RectInt32 rect;
    lot->OccupiedRect(rect);
    for (int x = rect.x0; x <= rect.x1; ++x)
        for (int z = rect.z0; z <= rect.z1; ++z) graph_->SetDestinationByte(x, z, bits);
}

void cSC4TrafficSimulator::DoLotDeactivated(ITrafficLot* lot) {
    if (!lot) return;
    cISCPropertyHolder* holder = lot->Properties();
    int lx = 0, lz = 0;
    lot->Location(lx, lz);
    std::uint32_t b = 0;
    if (holder && cSCPropertyHelp::GetPropertyValue(holder, kLotStrategyBucket, b)) {
        for (auto it = strategyBuckets_.lower_bound(b); it != strategyBuckets_.end() && it->first == b; ++it)
            if (it->second == std::make_pair(lx, lz)) { strategyBuckets_.erase(it); break; }
    }
    SC4RectInt32 rect;
    lot->OccupiedRect(rect);
    if (DeactivateTransitSwitch(rect)) DoConnectionsChanged(rect.x0 - 1, rect.z0 - 1, rect.x1 + 1, rect.z1 + 1);   // §4.7.5
    RemoveFerryTerminal(rect);   // §4.9.4
    // Windows 0x0071e4ac: the lot's budget items leave the budget; a station item's cost leaves the strike total.
    std::int64_t cost = 0;
    if (host_->RemoveLotBudgetItem(lot, kBudgetPurposeTransitStation, cost)) strikeEligible_ -= cost;
    host_->RemoveLotBudgetItem(lot, kBudgetPurposeTransitOther, cost);
    if (cycleState_ != 10) {
        const std::uint8_t bits = DestinationByte(rect.x0, rect.z0);
        for (int k = 0; k < 4; ++k)
            if ((bits >> k) & 1) --connectionCounts_[std::size_t(k)];
    }
    for (int x = rect.x0; x <= rect.x1; ++x)
        for (int z = rect.z0; z <= rect.z1; ++z) graph_->SetDestinationByte(x, z, 0);
}

// ---- DoPostCityInit (§3.5) ------------------------------------------------------------------------------------------------

void cSC4TrafficSimulator::DoPostCityInit() {
    if (!initialized_ || cellsX_ <= 0) return;
    const auto t0 = std::chrono::steady_clock::now();
    if (std::getenv("SC4_TRAFFICDUMP")) DumpTrips("trips_saved.txt");
    // The cell counts and the damage sets are the record's (Read). The original can recount the pieces here (Windows 0x007208a5),
    // but nothing ever sets the flag that asks for it.
    SyncBudgetCounters();
    // the saved edge densities; DoConnectionsChanged below adds the missing network cells and drops cells that lost their network
    if (loaded_.valid) {
        for (const auto& [key, record] : loaded_.edgeDensities) edgeDensities_[key] = record;
        if (Debug()) std::fprintf(stderr, "traffic: densities: %zu read, %zu kept\n", loaded_.edgeDensities.size(), edgeDensities_.size());
        for (const auto& [id, holder] : loaded_.pools) neighborPools_[id] = holder;   // a repeated id: the last one wins
        if (loaded_.destinations.size() == cellTripFlags_.size())
            for (std::size_t row = 0; row < cellTripFlags_.size(); ++row)
                if (loaded_.destinations[row].size() == cellTripFlags_[row].size())
                    for (std::size_t column = 0; column < cellTripFlags_.Columns(); ++column) cellTripFlags_.Set(row, column, loaded_.destinations[row][column]);
    }
    // The transit switches: the record's table, or without a record one switch for each lot with the rules property.
    transitSwitches_.clear();
    switchIds_.clear();
    switchModes_.clear();
    nextSwitchId_ = 1;
    {
        std::vector<std::unique_ptr<ITrafficLot>> lots;
        host_->AllLots(lots);
        if (loaded_.valid) RestoreTransitSwitches(lots);
        else for (auto& lot : lots) ActivateTransitSwitch(lot.get());
        if (Debug())
            std::fprintf(stderr, "traffic: %zu transit switches, %zu saved, %zu lots\n", transitSwitches_.size(), loaded_.switches.size(), lots.size());
    }
    realisticJunctions_ = host_->RealisticJunctions();
    countLower_ = realisticJunctions_ && host_->CountLowerJobs();
    secondSearch_ = realisticJunctions_ && host_->SecondSearch();
    truckWeight_ = realisticJunctions_ ? host_->TruckWeight() : 1.0f;
    parkingMinutes_ = realisticJunctions_ ? host_->ParkingMinutes() : 0.0f;
    if (parkingMinutes_ > 0.0f) FillParkingTable(parking_);
    delete shopping_;   // port: shoppers, from a load on like the rest of the mod
    const float shoppers = realisticJunctions_ ? host_->Shoppers() : 0.0f;
    shopping_ = shoppers > 0.0f ? new Shopping(*this, shoppers, host_->ShopGroups()) : nullptr;
    shareMonth_ = ~0u;
    const auto shipped = [this](int k) { return std::fabs(tunables_.inverse_e58[std::size_t(k)] * kShippedHighwayCapacity - 1.0f) < 1e-4f; };
    highwayRules_ = realisticJunctions_ && !native::NamOn() && shipped(2) && shipped(12) && tunables_.value_bd4 == 0.0f;
    DoConnectionsChanged(0, 0, cellsX_ - 1, cellsZ_ - 1);
    // register the neighbour connections (an Add for each, in list order), then one pool sweep (traffic-network.md §2.7.2)
    std::vector<void*> connections;
    host_->NeighborGetAllConnections(connections);
    for (void* connection : connections) {
        int x = 0, z = 0;
        host_->NeighborConnectionCell(connection, x, z);
        const int type = host_->NeighborConnectionType(connection);
        if (type >= 0) AddNeighborConnection(type, x, z);
        if (Debug()) {
            const TrafficNeighborConnection* record = GetTrafficNeighborConnection(x, z);
            std::fprintf(stderr, "traffic: neighbour connection type %d at (%d,%d): other side %s, city %s, pool %u cost %.2f\n", type, x, z,
                         host_->NeighborFindConnectionOnOtherSide(connection) ? "yes" : "no", host_->NeighborConnectionCity(connection) ? "yes" : "no",
                         record ? record->pool : 0u, record ? record->cost : 0.0f);
        }
    }
    RemoveUnusedPools();
    for (int x = -1; x <= cellsX_; ++x)
        for (int z = -1; z <= cellsZ_; ++z) {
            const bool ring = x == -1 || z == -1 || x == cellsX_ || z == cellsZ_;
            if (ring && !HasMapExit(x, z)) graph_->SetDestinationByte(x, z, 0);
        }
    UpdateSubnetworks();       // §1 step 7: the labels, then the info at once
    UpdateSubnetworkInfo();
    UpdateTransitSwitchCostScale();   // Windows 0x00720873
    // The destination map and its free counts come from the record; a city without one builds them from the lots (as states 5
    // and 10 do). Then the interrupted phase resumes (§3.5 steps 8 and 11).
    if (loaded_.valid) {
        for (int k = 0; k < 4; ++k) connectionCounts_[std::size_t(k)] = int(loaded_.freeDestinations[std::size_t(k)]);
    } else {
        std::fill(connectionCounts_.begin(), connectionCounts_.end(), 0);
        cycleState_ = 0;
        WorkOnClearTripDestinations();
        WorkOnRefreshCommuteMap();
    }
    if (Debug()) {
        double sums[6] = {};
        for (int n = 0; n < 6; ++n)
            if (volume_[std::size_t(n)])
                for (auto& column : volume_[std::size_t(n)]->GetGridData()) for (float v : column) sums[n] += v;
        std::fprintf(stderr, "traffic: volume at load: walk %.0f road %.0f rail %.0f subway %.0f el %.0f mono %.0f\n", sums[0], sums[1], sums[2], sums[3], sums[4], sums[5]);
        std::fprintf(stderr, "traffic: tunables: generates traffic");
        for (int t = 0; t < 9; ++t) std::fprintf(stderr, " %d", int(tunables_.travelTypeEnabled[std::size_t(t)]));
        std::fprintf(stderr, "; start costs neutral/transit/car");
        for (const auto* a : {&tunables_.values_ee0, &tunables_.values_f04, &tunables_.values_f28}) {
            std::fprintf(stderr, " [");
            for (float v : *a) std::fprintf(stderr, " %.2f", v);
            std::fprintf(stderr, " ]");
        }
        std::fprintf(stderr, "; strategies");
        for (std::uint8_t v : travelStrategies_) std::fprintf(stderr, " %u", unsigned(v));
        std::fprintf(stderr, "\n");
    }
    if (Debug() && loaded_.valid) {   // what the record gave (tools/identity/trafficrecord.py decodes the same fields from a save)
        const TrafficStatsRow& road = statsPublished_[0];
        float switchTraffic = 0;
        for (const auto& [id, sw] : transitSwitches_) switchTraffic += sw.traffic + sw.usage + sw.percent;
        std::fprintf(stderr, "traffic: record: state %u processed %u day %u total %u days %u pass %u/%u/%u published0 %.6g %u %d %d %.6g %u potholes %d freight %u "
                     "commute %.6g income %.6g/%.6g strike %d/%d densities %zu switch traffic %.6g\n", loaded_.state, loaded_.processed, loaded_.dayIndex, loaded_.total,
                     loaded_.days, loaded_.passTotal, loaded_.toReRoute, loaded_.toSearch, road.average, road.congested, road.maxX, road.maxZ, road.max, unsigned(road.records),
                     int(statRoadPotholes_), unsigned(freightByte_), avgCarCommute_, transitIncome_, incomeAcc_, int(strikeState_), strikeDays_,
                     loaded_.edgeDensities.size(), switchTraffic);
    }
    ResumeLoadedCycle();
    for (auto& [cell, levels] : bridges_) SumBridge(CellKeyX(cell), CellKeyZ(cell), levels);   // the saved place in the cycle is known now
    std::vector<std::pair<std::uint64_t, TrafficEdgeDensity>>().swap(loaded_.edgeDensities);   // in the table now; a large city's are tens of MB
    // strategy buckets from the lots, in list order
    strategyBuckets_.clear();
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    for (auto& lot : lots) {
        std::uint32_t b = 0;
        int lx = 0, lz = 0;
        lot->Location(lx, lz);
        if (lot->Properties() && cSCPropertyHelp::GetPropertyValue(lot->Properties(), kLotStrategyBucket, b)) strategyBuckets_.emplace(b, std::make_pair(lx, lz));
    }
    // Step 13: total, dayIndex and processed keep their loaded values. The original also recomputes days = lots/18 here (Mac
    // 0x100081f7f) and ignores the saved one. Port (reload routing loss, DECISIONS 2026-12-21): in a city wider than 256 cells that
    // makes days ~6x too large, so every day ends after one slice and state 18 never finishes; there a valid, non-zero saved days
    // is kept. A city up to 256 cells recomputes it as the original does. With route batches the count of days says when the next
    // batch is due (SearchBatches), so it is kept too. There neither the day nor the day the next batch is due is ever past the share of the
    // round that is done, and at pace 1 no batch is taken to earn a rest of more than kLongestRest days (a rule of thumb: one that
    // does, from a lag and costly searches together, only searches sooner after a load). A record where one of these fails
    // was left by another way of searching (without the mod, at another pace, the mod off and on again), and goes on from the day its
    // searches are worth.
    days_ = (WideCells() || homeGraph_) && loaded_.valid && loaded_.days != 0 ? loaded_.days : std::uint32_t(lots.size()) / 18;
    if (homeGraph_ && cycleState_ == 18 && total_ != 0) {
        const std::uint64_t due = std::uint64_t(processed_) * days_ / total_;   // the day the next batch is due
        if (std::max<std::uint64_t>(dayIndex_, due) > BatchShare() || (BatchPace() == 1 && due > dayIndex_ + kLongestRest)) {
            days_ = std::uint32_t(BatchRound());
            dayIndex_ = std::uint32_t(BatchShare());
        }
    }
    UpdateMassTransitBudget();
    UpdateRoadsBudget();
    UpdateIntersectionData();
    if (Debug()) {
        std::size_t cells = 0, records = 0;
        for (int x = 0; x < cellsX_; ++x)
            for (int z = 0; z < cellsZ_; ++z) {
                records += grid_[std::size_t(x)][std::size_t(z)].size();
                cells += grid_[std::size_t(x)][std::size_t(z)].empty() ? 0 : 1;
            }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "traffic: post city init: %zu network cells, %zu records, %zu lots, free destinations %d/%d/%d/%d (%.1f ms)\n", cells,
                     records, lots.size(), connectionCounts_[0], connectionCounts_[1], connectionCounts_[2], connectionCounts_[3], ms);
    }
    host_->EndOfWork();
}

// §3.5 steps 8 and 11: the cycle goes on from the saved state. 16-18 hold the source at the saved phase cell again (ConfirmTrips
// takes a source whole, so it goes on after it; the trip searches go on inside it), 15 goes on after the lot at that cell, 12/13
// become 8, 1/14 restart at 0. A city without a record (new) starts at 0.
void cSC4TrafficSimulator::ResumeLoadedCycle() {
    const LoadedCycle& L = loaded_;
    if (!L.valid) return;
    tripCapacityTotals_ = {int(L.jobCapacity[0]), int(L.jobCapacity[1]), int(L.jobCapacity[2]), tripCapacityTotals_[3]};
    attempted_ = L.attempted;
    routed_ = L.routed;
    carLenSum_ = L.carLenSum; carLenCount_ = L.carLenCount;
    freightLenSum_ = L.freightLenSum; freightCount_ = L.freightCount;
    typeCountsPublished_ = L.typeCountsPublished;
    typeCountsBuilding_ = L.typeCountsBuilding;
    processed_ = L.processed; dayIndex_ = L.dayIndex; total_ = L.total;
    passTotal_ = L.passTotal; toReRoute_ = L.toReRoute; toSearch_ = L.toSearch;
    passCounters_ = L.passCounters;
    rerouteBucket_ = std::uint8_t(L.passCounters[2] & 3);
    strategyBucketCounter_ = L.strategyBucketCounter;
    strategyBucket_ = L.strategyBucket;
    std::uint32_t state = L.state;
    if (state == 12 || state == 13) state = 8;
    if (state == 1 || state == 14 || state > 19) state = 0;
    cycleState_ = state;
    // the sliced states go on from the cell the file's scanning iterator stood at
    ResetScan();
    // (a finished walk stands past the last row, and stays finished)
    if (L.scanState == 2 || (L.scanState >= 0 && L.scanState < 2 && L.scanX >= 0 && L.scanX <= lastX_ && L.scanZ >= 0 && L.scanZ <= lastZ_)) {
        scan_.state = L.scanState;
        scan_.x = L.scanX;
        scan_.z = L.scanZ;
    }
    if (state == 19) RestartFerryPass();   // traffic-network.md §4.9.3: re-route every pair after load, no counter rotation
    std::size_t held = 0;
    bool found = false;
    if (state >= 15 && state <= 18) {
        ResetSources();
        for (std::size_t i = 0; i < sources_.size() && !found; ++i) {
            int x = 0, z = 0;
            sources_[i]->Location(x, z);
            if (std::int16_t(x) == L.phaseX && std::int16_t(z) == L.phaseZ) { held = i; found = true; }
        }
        sourceIndex_ = !found ? 0 : (state == 15 || state == 16) ? held + 1 : held;
        if (homeGraph_ && state == 18 && !found)   // the home is gone (it can be before the save): on with the one after it
            for (int x = 0, z = 0; sourceIndex_ < sources_.size(); ++sourceIndex_) {
                sources_[sourceIndex_]->Location(x, z);
                if (BatchOrder(x, z) > BatchOrder(L.phaseX, L.phaseZ)) break;
            }
    }
    if (Debug())
        std::fprintf(stderr, "traffic: resume state %u at (%d,%d): source %zu of %zu%s, processed %u of %u, day %u, %zu edge densities\n", state, L.phaseX,
                     L.phaseZ, sourceIndex_, sources_.size(), found ? "" : " (cell not found)", processed_, total_, dayIndex_, L.edgeDensities.size());
}

// ---- the work cycle (§3.2 - §3.4) -------------------------------------------------------------------------------------------

void cSC4TrafficSimulator::ResetSources() {
    sources_.clear();
    host_->AllTrafficSources(sources_);
    sourceIndex_ = 0;
    if (!homeGraph_ || cycleState_ != 18) return;
    std::vector<std::pair<std::uint32_t, std::unique_ptr<ITrafficLot>>> order;
    for (auto& source : sources_) {
        int x = 0, z = 0;
        source->Location(x, z);
        order.emplace_back(BatchOrder(x, z), std::move(source));
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (std::size_t i = 0; i < order.size(); ++i) sources_[i] = std::move(order[i].second);
}

// The place of a home in the rounds of a city with route batches: its cell (the off-map ring too), scrambled one to one. It is the same
// after a load, comes up once, and neighbours, who want the same jobs and streets, are seldom in one batch.
std::uint32_t cSC4TrafficSimulator::BatchOrder(int x, int z) {
    std::uint32_t k = std::uint32_t(x + 1) * 1026u + std::uint32_t(z + 1);
    k = (k ^ (k >> 16)) * 0x85ebca6bu;
    k = (k ^ (k >> 13)) * 0xc2b2ae35u;
    return k ^ (k >> 16);
}

void cSC4TrafficSimulator::EnterState(std::uint32_t state) {
    cycleState_ = state;
    switch (state) {
        case 16: case 17: case 18:
            ResetSources();
            if (state == 18) typeCountsBuilding_.fill(0);
            if (state == 18 && shopping_) shopping_->all = std::exchange(shopping_->second, false);   // port
            break;
        case 15: case 1: ResetSources(); break;
        case 19: EnterFerryState(); break;
        case 2:
            ResetScan();
            for (auto& row : statsWork_) row = TrafficStatsRow{};
            statsCompare_.fill(-1.0f);
            statsCount_.fill(0);
            roadLoadsWork_.fill(0);
            roadCapacityWork_ = 0;
            for (auto& row : switchStatsWork_) row = TransitSwitchStatsRow{};
            commercialWork_->SetTractValues(0);
            break;
        case 4:
            ResetScan();
            commercialMap_->GetGridData() = commercialWork_->GetGridData();
            break;
        case 10:
            std::fill(connectionCounts_.begin(), connectionCounts_.end(), 0);
            ResetScan();
            break;
        case 5: case 6: ResetScan(); break;
        case 13:
            workingSubnetworks_.assign(nextSubnetworkId_, SubnetworkInfo{});
            ResetScan();
            break;
        default: break;
    }
}

// The scanning iterator the sliced states share (Windows +0x818; 0x0060c860 puts it at a cell): the city's cells row by
// row. A walk that has not started hands out its own cell first.
void cSC4TrafficSimulator::ResetScan() {
    DropMapDensities();   // a pass starts, or goes on after a load
    scan_.rect.left = 0;
    scan_.rect.top = 0;
    scan_.rect.right = lastX_;
    scan_.rect.bottom = lastZ_;
    scan_.remaining = 1;   // the step
    scan_.Set(0, 0);
}

bool cSC4TrafficSimulator::NextScanCell(int& x, int& z) { return scan_.Next(x, z); }

bool cSC4TrafficSimulator::WorkOnSimCycle(const cSC4LimitTimer& timer) {
    UpdateIntersectionData();
    // native (hugegrowth mod): a slice is k x unitsPerSlice_, as the city has k times a large city's sources, so a cycle takes
    // as many days. The confirm and search work budgets are units x kConfirmWorkPerUnit and units x kSearchWorkPerUnit (below), so
    // they scale with k too: the cycle runs k times the searches a day (cheap ones: k x 663). A wide city's search slice still
    // yields to the 4 ms timer (SplitSearchSlices); a confirm slice does not. k = 1 is the original.
    int units = unitsPerSlice_ * int(host_->GrowthScale());
    bool finished = true;
    platform::SimProfileScope profile("traffic state ");
    if (profile.On()) profile.Suffix(std::to_string(cycleState_));
    switch (cycleState_) {
        case 0: StartRecalc(); break;
        case 16: finished = ConfirmTripsPhase(std::int64_t(units) * kConfirmWorkPerUnit); break;
        case 17:
        case 18:
        {
            std::int64_t work = std::int64_t(units) * kSearchWorkPerUnit;
            if (SplitSearchSlices() && sliceWorkLeft_ > 0) work = sliceWorkLeft_;   // the rest of a slice a timer stopped
            const std::int64_t had = work;
            const std::uint32_t before = processed_;
            const auto began = LogClock();
            finished = SearchPhase(cycleState_ == 17, work, &timer);
            sliceWorkLeft_ = !finished && SplitSearchSlices() && work > 0 ? work : 0;
            if (!Debug()) break;
            OneByOne& log = oneByOne_;
            log.all += LogClock() - began;
            log.searches += processed_ - before;
            log.work += had - work;
            if (!finished && (sliceWorkLeft_ > 0 || !DayQuotaMet())) break;   // the day goes on
            const auto ms = [](std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
            if (log.search != log.search.zero())
                std::fprintf(stderr, "traffic: one by one: state %u homes %zu searches %zu work %lld, search %.3f ms enter %.3f ms\n", cycleState_, log.homes,
                             log.searches, (long long)log.work, ms(log.search - log.applied), ms(log.all - log.search + log.applied));
            log = {};
            break;
        }
        case 15: finished = FinishTripMap(timer); break;
        case 2: finished = CreateMaps(timer); break;
        case 4: finished = CreateFinalMap(timer); break;
        case 5:
            finished = WorkOnClearTripDestinations(timer);
            if (finished && Debug())
                std::fprintf(stderr, "traffic: job capacity $%d $$%d $$$%d; commuters $%u $$%u $$$%u\n", tripCapacityTotals_[0],
                             tripCapacityTotals_[1], tripCapacityTotals_[2], attempted_[0], attempted_[1], attempted_[2]);
            break;
        case 11: WorkOnUpdateNeighborConnections(); break;
        case 3: ReduceTransitSwitches(); break;
        case 7: DumpEdgeDensities(); break;
        case 6: finished = ReduceEdgeDensities(timer); break;
        case 10: finished = WorkOnRefreshCommuteMap(timer); break;
        case 8: FinalCalculations(); break;
        case 12: UpdateSubnetworks(); break;
        case 13: finished = UpdateSubnetworkInfo(timer); break;
        case 19: finished = WorkOnFerryRoutes(units); break;
        default: break;
    }
    if (!finished) return false;
    std::uint32_t next = kNext[cycleState_ % 20];
    if (next == 12 && !subnetworksStale_) next = 13;
    EnterState(next);
    return true;
}

// §3.3: one call per simulator delivery; false = not done for today (the simulator calls again within the day).
bool cSC4TrafficSimulator::DoDailySimulation() {
    if (shopping_ && shopping_->afterLoad) shopping_->AfterLoad();   // port: before the day's timer starts
    const cSC4LimitTimer timer(4);   // 0x0068bf50(4): the states take it and stop when it runs out
    const int day = host_->DayOfMonth();
    if (day != lastDayOfMonth_) {
        lastDayOfMonth_ = day;
        if (day == 1) {
            host_->SetBudgetIncome(true, 2, std::int64_t(transitIncome_));
            host_->SetBudgetIncome(false, 5, std::int64_t(tollIncome_));
            SetLastMonthlyIncome(int(tollIncome_ + transitIncome_));
        }
        const std::uint32_t buckets = tunables_.value_ea4 ? tunables_.value_ea4 : 1;
        const std::uint32_t period = std::max<std::uint32_t>(1, tunables_.value_ea0 / buckets);
        if (host_->SimDateNumber() % period == 0) {
            for (auto it = strategyBuckets_.lower_bound(strategyBucket_); it != strategyBuckets_.end() && it->first == strategyBucket_; ++it)
                if (ITrafficLot* lot = host_->LotAt(it->second.first, it->second.second, 0))
                    if (lot->Properties())
                        cSCPropertyHelp::SetPropertyValue(lot->Properties(), kLotStrategyDraw, std::uint8_t(random_->RandomUint32Uniform(100)));
            strategyBucket_ = (strategyBucket_ + 1) % buckets;
        }
    }
    bool result = false;
    for (;;) {
        if (timer.Expired()) break;
        const bool finished = WorkOnSimCycle(timer);
        if (finished) {
            const std::uint32_t s = cycleState_;
            if (s == 16) {
                total_ = passTotal_;
                days_ = std::max<std::uint32_t>(1, total_ / 20);
                dayIndex_ = processed_ = 0;
                toReRoute_ = toSearch_ = 0;
                const std::uint32_t keep1 = passCounters_[1], keep2 = passCounters_[2];
                passCounters_.fill(0);
                passCounters_[1] = keep1;
                passCounters_[2] = keep2;
                continue;
            }
            if (s == 17) {
                total_ = toReRoute_;
                days_ = std::max<std::uint32_t>(1, total_ / 18);
                dayIndex_ = processed_ = 0;
                passCounters_[1] = 0;
                result = true;
                break;
            }
            if (s == 18) {
                total_ = toSearch_;
                days_ = std::max<std::uint32_t>(1, total_ / 18);
                dayIndex_ = processed_ = 0;
                passTotal_ = 0;
                result = true;
                break;
            }
            if (s == 2 || s == 11) { result = true; break; }
            continue;
        }
        if (sliceWorkLeft_ > 0) continue;   // port: a split slice is finished before the day's quota is looked at (the timer ends the call)
        if (DayQuotaMet()) {
            ++dayIndex_;
            if (Debug()) std::fprintf(stderr, "traffic: day %u state %u: %u of %u searched (day %u of %u), %llu nodes so far\n", host_->SimDateNumber(),
                                      cycleState_, processed_, total_, dayIndex_, days_, (unsigned long long)SearchNodes());
            result = true;
            break;
        }
    }
    host_->EndOfWork();
    return result;
}

bool cSC4TrafficSimulator::DayQuotaMet() const {
    return cycleState_ >= 16 && cycleState_ <= 18 && dayIndex_ < days_ &&
           std::uint64_t(processed_) >= std::uint64_t(total_) * (dayIndex_ + 1) / days_;
}

// ---- states 0, 16, 17, 18 (§4.3, §4.4) ------------------------------------------------------------------------------------

void cSC4TrafficSimulator::StartRecalc() {
    cycleStartDate_ = host_->SimDateNumber();   // the record's cycle start date (GetSimDateNumber)
    ++round_;
    incomeAcc_ = feeAcc_ = 0.0;
    tripCapacityTotals_.fill(0);
    attempted_.fill(0);
    routed_.fill(0);
    rerouteBucket_ = std::uint8_t((rerouteBucket_ + 1) & 3);
    passCounters_[2] = rerouteBucket_;
    carLenSum_ = freightLenSum_ = 0;
    carLenCount_ = freightCount_ = 0;
    RecalculateNeighborConnectionCapacities();
    if (parkingMinutes_ > 0.0f) FillParkingTable(parking_);   // port
    if (shopping_) shopping_->Round();                         // port
    if (platform::SimProfileOn()) platform::SimProfileMarkDay();   // lab: the day of step 0
}

// port (mod "realistic", realistic.parking): each lot's job places, spread evenly over its cells.
void cSC4TrafficSimulator::FillParkingTable(ParkingTable& table) const {
    std::vector<double> places(std::size_t(cellsX_) * std::size_t(cellsZ_), 0.0);
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    for (auto& lot : lots) {
        const cISCPropertyHolder* holder = lot->Properties();
        std::uint32_t jobs = 0;
        for (std::uint32_t wealth = 0; holder && wealth < 3; ++wealth) jobs += GetMaxTripCapacity(holder, wealth);
        if (jobs == 0) continue;
        SC4RectInt32 r;
        lot->OccupiedRect(r);
        const double share = double(jobs) / double((r.x1 - r.x0 + 1) * (r.z1 - r.z0 + 1));
        for (int x = std::max(r.x0, 0); x <= std::min(r.x1, cellsX_ - 1); ++x)
            for (int z = std::max(r.z0, 0); z <= std::min(r.z1, cellsZ_ - 1); ++z) places[std::size_t(x) * cellsZ_ + z] = share;
    }
    table.Fill(cellsX_, cellsZ_, places);
}

// Port (pace): the original's WorkOnConfirmTrips (Mac 0x1000866ba) has no source or trip count. It walks the sources under the
// daily call's 4 ms cSC4DynamicLimitTimer only (deadline check at 0x1000867be-0x1000867ce, every source while the timer's step is
// 0x400) and returns false only when the timer runs out (0x1000867e5) or true when the sources are done (0x1000867dc), like
// WorkOnFullTrips. DoDailySimulation (0x10007ea57-0x10007ea8e) then ends the day if the quota is met: max(quota, 4 ms) a day.
// Confirming does no path search, so 4 ms covers many trips: in OCB-D2 city A (OpenSC4 S11) the original confirmed the whole
// first cycle (~1,900 trips, 256 done at the save) in its first daily call and entered state 18 on day 2. OCB counts the work
// instead of the time, by the same slice units (units x kConfirmWorkPerUnit, so C6's k scales it too):
// kConfirmSourceWork a source, kConfirmTripWork a trip, and one per two route bytes a route walk reads. A slice ends at the
// first source boundary once the work is spent (always at least one source). The original has no work count here, only
// its 4 ms timer; the weights are estimates and the budget is fitted to what its timed calls got through (a quota not yet met can
// bring another call the same day). Unrouted: a city A pass is ~3,560 sources, ~1,900 of them with a trip, at least ~18,000 of
// work. Routed: the mature OCB-D1 city's trips cost 15-21 each, and the original does 1,290-1,670 of them in one call (S12), up to
// ~35,600. Those calls finished the pass, so they are lower bounds on its rate.
bool cSC4TrafficSimulator::ConfirmTripsPhase(std::int64_t work) {
    while (sourceIndex_ < sources_.size()) {
        if (work <= 0) return false;
        ITrafficLot& source = *sources_[sourceIndex_++];
        if (realisticJunctions_) {   // port: a missing note is made before the refresh, which puts those moving in into a failed group
            unsigned wealths = 0;
            if (CommuteNote* note = source.Commute(wealths)) {
                *note = LastCommute(source, wealths);
                // a home still waiting for its second search after a whole round without one: the game's rule again
                if (note->failedRound && note->failedRound == note->round && round_ > note->round + 1) --note->failedRound;
            }
        }
        source.RefreshTrafficSource(source.TrafficSource());   // UpdateTrafficVolume
        work -= kConfirmSourceWork + ConfirmSourceTrips(source);
    }
    return true;
}

std::int64_t cSC4TrafficSimulator::ConfirmSourceTrips(ITrafficLot& source) {
    std::list<cSC4TripData>* trips = source.TripList(source.TrafficSource());
    if (!trips) return 0;
    std::int64_t work = 0;
    auto walked = [&work](const std::vector<std::uint8_t>& route) { work += std::int64_t(route.size() + 1) / 2; };
    const bool reroute = ((++passCounters_[3]) & 3) == rerouteBucket_;
    for (const cSC4TripData& trip : *trips) passCounters_[7] += trip.kind == 0 ? 1 : 0;
    if (reroute) {
        for (auto a = trips->begin(); a != trips->end(); ++a) {
            if (a->kind != 3) continue;
            bool absorbed = false;
            for (auto b = std::next(a); b != trips->end();) {
                if (b->type == a->type && b->index == a->index) {
                    a->count += b->count;
                    a->kind = 0;
                    absorbed = true;
                    b = trips->erase(b);
                } else {
                    ++b;
                }
            }
            if (absorbed) ++passCounters_[5];
        }
    }
    SC4RectInt32 rect;
    source.OccupiedRect(rect);
    for (cSC4TripData& trip : *trips) {
        ++processed_;
        work += kConfirmTripWork;
        if (trip.kind == 3) {
            if (CapacityStillAvailable(trip)) {
                trip.kind = trip.type == 3 ? 0 : 1;
                if (!reroute && (walked(trip.route), ConfirmRoute(trip.route))) {
                    const bool probe = (trip.flags & 2) != 0;
                    if (trip.type == 3) {
                        if (!probe) { walked(trip.route); ApplyRoute(trip.route, trip.count, rect, trip.sourceX, trip.sourceZ, 0, trip.type); }
                        trip.kind = 3;
                    } else if (trip.flags & 1) {
                        if (!probe) { walked(trip.route); ApplyRoute(trip.route, trip.count, rect, trip.sourceX, trip.sourceZ, 2, trip.type); }
                        trip.kind = 3;
                    } else if ((walked(trip.routeReversed), ConfirmRoute(trip.routeReversed))) {
                        if (!probe) {
                            walked(trip.route);
                            walked(trip.routeReversed);
                            ApplyRoute(trip.route, trip.count, rect, trip.sourceX, trip.sourceZ, 0, trip.type);
                            ApplyRoute(trip.routeReversed, trip.count, rect, trip.sourceX, trip.sourceZ, 1, trip.type);
                        }
                        trip.kind = 3;
                    } else {
                        ++passCounters_[6];
                    }
                    if (trip.kind == 3) ++passCounters_[0];
                }
            } else {
                trip.kind = 0;
                ++passCounters_[4];
            }
        } else if (trip.kind == 5) {
            trip.kind = 0;
            ++passCounters_[8];
        }
        if (trip.kind == 1) ++toReRoute_;
        else if (trip.kind == 0) ++toSearch_;
    }
    return work;
}

// SetupTrip 0x0070EC40 for pf (the outbound leg).
void cSC4TrafficSimulator::SetupTripFor(const Finders& f, const SC4RectInt32& home, cSC4TripData& trip, bool goOn) {
    cSC4PathFinder* pf = &f.out;
    pf->SetTrafficDensity(trip.count);
    if (trip.kind == 1) {
        pf->SetTripDestinationFilter(3);
        SC4RectInt32 rect{trip.sourceX, trip.sourceZ, trip.sourceX, trip.sourceZ};
        if (unsigned(trip.sourceX) < unsigned(cellsX_) && unsigned(trip.sourceZ) < unsigned(cellsZ_))
            if (ITrafficLot* lot = host_->LotAt(trip.sourceX, trip.sourceZ, 0)) lot->OccupiedRect(rect);
        pf->SetEndRect(rect);
    } else {
        pf->SetTripDestinationFilter(0);
        pf->ClearAllDestinationFlags();
        pf->SetDestinationFlag((trip.flags & 2) && trip.type == 0 ? 7 : std::uint8_t(1u << (trip.type & 7)));
    }
    pf->SetMaxWorkTime(0);
    f.back.SetMaxWorkTime(0);
    pf->SetStartRect(home);
    pf->ClearAllFlags();
    pf->ClearAllTravelTypeFlags();
    pf->SetStartingCostArray(nullptr);
    pf->SetMaxTripLength(tunables_.tripScale);
    const bool parks = parkingMinutes_ > 0.0f && trip.type <= 2 && !(trip.flags & 2);   // port: commuters have to park
    pf->SetParking(parks ? &parking_ : nullptr, parkingMinutes_);
    if (trip.type <= 2) {
        if (goOn) pf->SetFlag(4);
        pf->SetTravelTypeFlag(0x1cf, false);
        if (trip.flags & 4) {
            pf->SetTravelTypeFlag(std::uint16_t(1u << (trip.index & 0xf)), true);
        } else {
            pf->SetTravelTypeFlag(0x3, true);
            float* costs = trip.index == 0 ? tunables_.values_f04.data() : trip.index == 1 ? tunables_.values_f28.data() : tunables_.values_ee0.data();
            pf->SetStartingCostArray(costs);
        }
    } else {
        pf->SetFlag(1);
        pf->SetTravelTypeFlag(0x30, true);
    }
}

// PerformPathSearch 0x0071C6C0 (searches never suspend here: no work-time limit).
int cSC4TrafficSimulator::PerformPathSearch(const Finders& f, const SC4RectInt32& home, cSC4TripData& trip) {
    cSC4PathFinder* pf_ = &f.out;   // not always the members of these names
    cSC4PathFinder* pf2_ = &f.back;
    if (pf_->FindPath() != 1) return 0;
    int ex = 0, ez = 0;
    pf_->GetEndCell(ex, ez);
    trip.sourceX = std::int16_t(ex);
    trip.sourceZ = std::int16_t(ez);
    if (trip.type == 3 || pf_->WasTripReversible()) {
        if (trip.type != 3) trip.flags |= 1;
        pf_->GetCompressedRoute(trip.route, trip.extra);
        if (f.graph.TakesTrips()) ApplyTrip(trip, pf_->GetTrafficArrived(), home, f.own);
        return 1;
    }
    trip.flags &= std::uint8_t(~1u);
    // the return leg: pf2 from the destination back to the source (traffic-simulator.md §4.4, TS17)
    if (unsigned(ex) < unsigned(cellsX_) && unsigned(ez) < unsigned(cellsZ_)) {
        SC4RectInt32 r;
        cISCPropertyHolder* holder = nullptr;
        if (f.graph.LotAtCell(ex, ez, r, holder)) pf2_->SetStartRect(r);
    } else {
        int hx = ex, hz = ez;
        const std::uint8_t last = pf_->GetLastTravelType();
        const TrafficNeighborConnection* record = GetTrafficNeighborConnection(ex, ez);
        if ((last == 1 || last == 2) && record && (record->types & 0x1108)) FindHighwayReturnTile(hx, hz, false, f.graph.RightHandTraffic());
        pf2_->SetStartRect(SC4RectInt32{hx, hz, hx, hz});
    }
    SC4RectInt32 end = pf_->StartRect();
    if (!(unsigned(end.x0) < unsigned(cellsX_) && unsigned(end.z0) < unsigned(cellsZ_))) {
        const TrafficNeighborConnection* record = GetTrafficNeighborConnection(end.x0, end.z0);
        if (record && (record->types & 0x1108)) {
            int hx = end.x0, hz = end.z0;
            FindHighwayReturnTile(hx, hz, true, f.graph.RightHandTraffic());
            end = {hx, hz, hx, hz};
        }
    }
    pf2_->SetEndRect(end);
    pf2_->ClearAllFlags();
    pf2_->SetFlag(1);
    pf2_->SetTrafficDensity(pf_->GetTrafficArrived());
    pf2_->SetTripDestinationFilter(3);
    pf2_->SetTravelTypeMasks(pf_->AllowedTravelTypes(), std::uint16_t(1u << (pf_->GetLastTravelType() & 0xf)));
    pf2_->SetStartingCostArray(const_cast<float*>(pf_->StartingCosts()));
    int px = 0, pz = 0;
    std::uint8_t side = 0;
    if (pf_->ParkAndRide(px, pz, side)) {
        pf2_->SetParkAndRide(px, pz, side);
        pf2_->SetFlag(8);
    }
    if (pf2_->FindPath() != 1) return 0;
    std::uint32_t backTypes = 0;
    pf_->GetCompressedRoute(trip.route, trip.extra);
    pf2_->GetCompressedRoute(trip.routeReversed, backTypes);
    trip.extra |= backTypes;
    if (f.graph.TakesTrips()) ApplyTrip(trip, pf_->GetTrafficArrived(), home, f.own);
    return 1;
}

void cSC4TrafficSimulator::ApplyTrip(const cSC4TripData& trip, std::uint32_t count, const SC4RectInt32& home, HomeGraph* own) {
    if (trip.flags & 2) return;   // a placeholder takes no road and no job
    const auto began = own ? std::chrono::steady_clock::time_point{} : LogClock();
    const bool oneRoute = trip.type == 3 || (trip.flags & 1);
    ApplyRoute(trip.route, count, home, trip.sourceX, trip.sourceZ, oneRoute && trip.type != 3 ? 2 : 0, trip.type, own);
    if (!oneRoute) ApplyRoute(trip.routeReversed, count, home, trip.sourceX, trip.sourceZ, 1, trip.type, own);
    if (!own && Debug()) oneByOne_.applied += LogClock() - began;
}

bool cSC4TrafficSimulator::SearchTrip(const Finders& f, const SC4RectInt32& home, std::list<cSC4TripData>& trips,
                                      std::list<cSC4TripData>::iterator it, bool& goOn) {
    cSC4TripData& trip = *it;
    const bool reRoute = trip.kind == 1;
    SetupTripFor(f, home, trip, goOn);
    const bool found = PerformPathSearch(f, home, trip) != 0;
    goOn = false;
    trip.kind = found ? 3 : 5;
    if (!found) return false;
    trip.distance = f.out.GetTripLength();
    const std::uint32_t arrived = f.out.GetTrafficArrived();
    if (reRoute || arrived >= trip.count) return true;
    cSC4TripData rest = trip;
    rest.count = trip.count - arrived;
    rest.kind = 0;
    trip.count = arrived;
    trips.insert(std::next(it), rest);
    goOn = true;
    return true;
}

// ReRouteTrips (17) and FullTrips (18): the source's status-1 (re-route) or status-0 (full search) trips.
// Port (phase 14, the 512x512 Cities mod): a slice is unitsPerSlice_ (64) units of search work (below). In a 512-cell city one slice
// took 22 ms on average and up to 98 ms (a 256-cell control: 12 ms at most), holding the frame. There a slice may stop when the
// daily call's timer runs out (after at least one search) and is finished by the next calls (SplitSearchSlices, DoDailySimulation):
// every day does the same searches in the same order, spread over more calls. A city up to 256 cells is unchanged.
bool cSC4TrafficSimulator::SplitSearchSlices() const {
    static const bool unitsOnly = std::getenv("SC4_TRAFFICUNITSONLY") != nullptr;   // dev: the original's slices in every city
    return WideCells() && !unitsOnly;
}

//
// Port (pace): the original's WorkOnFullTrips (Mac 0x100086c64; WorkOnReRouteTrips 0x100086846 the same) has no search count.
// It reads the daily call's 4 ms cSC4DynamicLimitTimer before each source (0x100086cfd/0x100086d04) and each trip
// (0x100086f0b/0x100086f11) and stops only when it runs out. DoDailySimulation (0x10007ea57-0x10007ea8e) makes one such call and
// then ends the day only if the day's quota is met, else it is called again within the day: max(quota, 4 ms of searching) a
// day. OCB measures the work instead of the time, so that a day's searches stay the same on every machine and under
// SC4_FIXEDSTEP: a search costs the nodes its path finders expand plus kSearchOverhead (its setup, start nodes, routes and the
// source's totals), and a slice ends at the first search boundary once units x kSearchWorkPerUnit work is spent (always at least
// one search; no search floor, as in the original). Calibration (OCB-D2; the original on the M4 Pro under Rosetta, its searches a
// day set against the nodes OCB expands for the same stretch of trips): ~6 us a search + ~110 ns a node fits searches of 44 nodes
// (D1: 290-408 a day), ~180 (city B: 1,711 of 2,031 after 10 days) and ~14,300 (city A's failing freight trips: 2 a day). A fit, not
// a measured constant: the original's cost varies with the machine. Part of the fixed cost may be TripNodeHashMap::Clear (0x1000d169c),
// which zeroes every 192 KB node block kept from earlier searches (so it can grow after a large one; not measured).
// A term growing with the search (its hash chains: a fixed 3,079 buckets) hardly improved the fit. A split slice
// (SplitSearchSlices) carries the work left to the next call. The quota floor is DoDailySimulation's.
std::uint64_t cSC4TrafficSimulator::SearchNodes() const {
    return batchNodes_ + (pf_ ? pf_->NodesExpandedTotal() : 0) + (pf2_ ? pf2_->NodesExpandedTotal() : 0);
}

// Port (route batches): the day's slice as above, but in whole batches, so that a batch can take the searches of several days. The days
// after it then search nothing: the count of days is set so that the day's quota (DayQuotaMet) stays met until as many days have
// passed as the searches would have taken one after another, at each day's work or the day's share of the round, whichever is more. Both
// are BatchPace times those of a city without batches, on every machine.
// The record holds both counts and the searches done, so a loaded city waits as long (up to kLongestRest); the round's own count of
// days follows from it.
bool cSC4TrafficSimulator::SearchBatches(std::int64_t& work) {
    work *= BatchPace();
    const std::int64_t day = work;
    if (processed_ > 0 && DayQuotaMet()) {
        work = 0;
        return false;
    }
    while (sourceIndex_ < sources_.size()) {
        const std::uint64_t share = BatchShare();
        if (SearchSliceSpent(work) && share > dayIndex_) {
            const std::uint64_t due = std::min(share, dayIndex_ + 1 + std::uint64_t((day / 2 - work) / day));
            days_ = std::uint32_t(std::max(due, total_ * due / (std::uint64_t(processed_) + 1) + 1));
            return false;
        }
        work -= SearchBatch();
    }
    return true;
}

std::int64_t cSC4TrafficSimulator::SearchBatch() {
    using Clock = std::chrono::steady_clock;
    const Clock::time_point began = LogClock();
    // what a search would ask live objects for or put right on the way
    native::NamOn();
    batchRightHand_ = host_->IsRightHandTraffic();
    batchCarpool_ = host_->OrdinanceOn(kOrdinanceCarpool);
    host_->PrepareLotLookup();
    for (auto& side : neighborConnections_)
        for (TrafficNeighborConnection& connection : side)
            if (connection.pool != 0 && !neighborPools_.count(connection.pool)) connection.pool = 0;

    std::vector<HomeSearch> homes;
    for (; sourceIndex_ < sources_.size() && homes.size() < batchHomes_; ++sourceIndex_) {
        ITrafficLot& source = *sources_[sourceIndex_];
        // a lot bulldozed since the round began (without batches it is still searched, and takes jobs and roads until the next round)
        int x = 0, z = 0;
        source.Location(x, z);
        if (graph_->InCity(x, z) && !source.IsSameLot(host_->LotAt(x, z, 0))) continue;
        std::list<cSC4TripData>* trips = source.TripList(source.TrafficSource());
        const auto waiting = trips ? std::count_if(trips->begin(), trips->end(), [](const cSC4TripData& t) { return t.kind == 0; }) : 0;
        if (waiting == 0) {
            CompleteTripSourceCalculations(source);
            continue;
        }
        homes.push_back({&source, trips});
        source.OccupiedRect(homes.back().rect);
        homes.back().work = waiting;
    }
    // Rounds: all homes left are searched, then entered in their order, but for those whose jobs are gone by then; these are the next
    // round's. The first of a round always fits. What is left after the last round is searched and entered one by one.
    struct Part {   // for the log
        std::size_t homes = 0;
        std::int64_t work = 0, longest = 0, cores[3] = {};
        Clock::duration time{};
        void Add(const std::vector<HomeSearch*>& searched, Clock::duration took) {
            const std::size_t counts[3] = {4, 8, 14};
            for (int i = 0; i < 3; ++i) {   // the searching's length in work units when each core takes the next home as it gets free
                std::vector<std::int64_t> busy(counts[i]);
                for (const HomeSearch* home : searched) *std::min_element(busy.begin(), busy.end()) += home->work;
                cores[i] += *std::max_element(busy.begin(), busy.end());
            }
            for (const HomeSearch* home : searched) {
                work += home->work;
                longest = std::max(longest, home->work);
            }
            homes += searched.size();
            time += took;
        }
    } once, again, alone;
    std::vector<HomeSearch*> left;
    for (HomeSearch& home : homes) left.push_back(&home);
    int rounds = 0;
    for (; !left.empty() && rounds < kBatchRounds; ++rounds) {
        const Clock::time_point start = LogClock();
        std::vector<HomeSearch*> order = left;   // the largest first: a single one can take as long as all the others
        std::stable_sort(order.begin(), order.end(), [](const HomeSearch* a, const HomeSearch* b) { return a->work > b->work; });
        std::vector<HomeGraph*> idle = moreGraphs_;
        idle.push_back(homeGraph_);
        std::mutex guard;   // of the two lists of graphs
        jobs::ParallelFor(order.size(), 1, [&](std::size_t at, std::size_t, std::size_t) {
            HomeGraph* graph = nullptr;
            {
                const std::lock_guard<std::mutex> lock(guard);
                if (idle.empty()) idle.push_back(moreGraphs_.emplace_back(new HomeGraph(*this)));
                graph = idle.back();
                idle.pop_back();
            }
            SearchHome(*graph, *order[at]);
            const std::lock_guard<std::mutex> lock(guard);
            idle.push_back(graph);
        });
        if (Debug()) (rounds == 0 ? once : again).Add(order, LogClock() - start);
        std::vector<HomeSearch*> later;
        for (HomeSearch* home : left) {
            if (StillFits(*home)) EnterHome(*home);
            else later.push_back(home);
        }
        left.swap(later);
    }
    for (HomeSearch* home : left) {
        const Clock::time_point start = LogClock();
        SearchHome(*homeGraph_, *home);
        if (Debug()) alone.Add({home}, LogClock() - start);
        EnterHome(*home);
    }
    std::int64_t work = 0;   // each home's last search: what it takes without batches
    for (const HomeSearch& home : homes) work += home.work;
    if (Debug() && !homes.empty()) {
        const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
        std::fprintf(stderr, "traffic: batch: homes %zu work %lld longest %lld on 4/8/14 cores %lld/%lld/%lld, again %zu homes work %lld, search %.3f ms enter %.3f ms, "
                     "rounds %d, again on 4/8/14 cores %lld/%lld/%lld ms %.3f, alone %zu homes work %lld ms %.3f, workers %zu\n",
                     once.homes, (long long)once.work, (long long)once.longest, (long long)once.cores[0], (long long)once.cores[1], (long long)once.cores[2],
                     again.homes, (long long)again.work, ms(once.time), ms(LogClock() - began - once.time - again.time - alone.time), rounds, (long long)again.cores[0],
                     (long long)again.cores[1], (long long)again.cores[2], ms(again.time), alone.homes, (long long)alone.work, ms(alone.time),
                     jobs::ParallelWidth());
    }
    return work;
}

void cSC4TrafficSimulator::SearchHome(HomeGraph& graph, HomeSearch& home) {
    graph.Start(home);
    const Finders finders{graph, graph.out, graph.back, &graph};
    const std::uint64_t before = graph.Nodes();
    bool goOn = false;
    for (auto it = home.trips.begin(); it != home.trips.end(); ++it) {
        if (it->kind != 0) continue;
        ++home.searches;
        if (SearchTrip(finders, home.rect, home.trips, it, goOn)) home.found.push_back(&*it);
        home.split += goOn ? 1 : 0;
    }
    home.work = std::int64_t(graph.Nodes() - before) + home.searches * kSearchOverhead;
}

bool cSC4TrafficSimulator::StillFits(const HomeSearch& home) const {
    return std::all_of(home.jobs.begin(), home.jobs.end(), [](const HomeSearch::Jobs& j) {
        return j.count == 0 || std::uint64_t(j.count) + GetTripCapacity(j.holder, j.kind + 4) <= GetTripCapacity(j.holder, j.kind);
    });
}

void cSC4TrafficSimulator::EnterHome(HomeSearch& home) {
    bool cleared = false;   // the place's bits were still set: an earlier home of the batch has not found it full too
    for (const HomeSearch::Full& f : home.full) {
        if (f.bits == 0) {
            if (cleared && FreeDestinations(f.x) != 0) --connectionCounts_[std::size_t(f.x)];
            cleared = false;
        } else if (const std::uint8_t bits = DestinationByte(f.x, f.z); bits & f.bits) {
            graph_->SetDestinationByte(f.x, f.z, std::uint8_t(bits & ~f.bits));
            cleared = graph_->InCity(f.x, f.z);
        }
    }
    home.live->swap(home.trips);
    for (const cSC4TripData* trip : home.found) ApplyTrip(*trip, trip->count, home.rect, nullptr);
    processed_ += home.searches;
    toSearch_ += home.split;
    total_ += home.split;
    passCounters_[9] += home.split;
    batchNodes_ += std::uint64_t(home.work - home.searches * kSearchOverhead);
    CompleteTripSourceCalculations(*home.source);
}

bool cSC4TrafficSimulator::SearchPhase(bool reRoute, std::int64_t& work, const cSC4LimitTimer* timer) {
    if (homeGraph_ && !reRoute && !SearchBatches(work)) return false;   // when they are done, only the end of the phase is left
    const Finders finders{*graph_, *pf_, *pf2_};
    const bool timed = timer && SplitSearchSlices();
    bool searched = false;
    while (sourceIndex_ < sources_.size()) {
        ITrafficLot& source = *sources_[sourceIndex_];
        std::list<cSC4TripData>* trips = source.TripList(source.TrafficSource());
        if (trips) {
            for (auto it = trips->begin(); it != trips->end(); ++it) {
                cSC4TripData& trip = *it;
                if (trip.kind != (reRoute ? 1 : 0)) continue;
                if (timed && searched && timer->Expired()) return false;
                if (SearchSliceSpent(work)) return false;
                work -= kSearchOverhead;
                searched = true;
                if (reRoute && !CapacityStillAvailable(trip)) {
                    trip.kind = 0;
                    ++toSearch_;
                    ++passCounters_[4];
                    continue;
                }
                SC4RectInt32 rect;
                source.OccupiedRect(rect);
                const std::uint64_t before = SearchNodes();
                const auto start = LogClock();
                const bool found = SearchTrip(finders, rect, *trips, it, continueSearch_);
                oneByOne_.search += LogClock() - start;
                homeSearched_ = true;
                work -= std::int64_t(SearchNodes() - before);
                ++processed_;
                if (found && reRoute) ++passCounters_[1];
                if (!found && reRoute && pf_->TurnedDownForParking()) {   // port: any job may still be had, in this round
                    trip.kind = 0;
                    ++toSearch_;
                }
                if (continueSearch_) {
                    ++toSearch_;
                    ++total_;
                    ++passCounters_[9];
                }
            }
            if (reRoute) {   // merge into each status-0 trip every later trip of its type and strategy
                for (auto a = trips->begin(); a != trips->end(); ++a) {
                    if (a->kind != 0) continue;
                    for (auto b = std::next(a); b != trips->end();) {
                        // port (parking): only groups still waiting are merged, as a group just turned away can stand before one
                        // that has its job and roads already; the searches to come are those of the groups that are left
                        if (b->type == a->type && b->index == a->index && (parkingMinutes_ <= 0.0f || b->kind == 0)) {
                            if (parkingMinutes_ > 0.0f && toSearch_ > 0) --toSearch_;
                            a->count += b->count;
                            b = trips->erase(b);
                        } else {
                            ++b;
                        }
                    }
                }
            } else {
                CompleteTripSourceCalculations(source);
            }
        }
        ++sourceIndex_;
        continueSearch_ = false;
        oneByOne_.homes += homeSearched_;
        homeSearched_ = false;
    }
    if (!reRoute) std::swap(typeCountsBuilding_, typeCountsPublished_);
    if (!reRoute) shareMonth_ = ~0u;   // port
    if (Debug()) std::fprintf(stderr, "traffic: search phase %s done at day %u: %u searched, %zu sources, %llu nodes so far\n",
                              reRoute ? "re-route" : "new", host_->SimDateNumber(), processed_, sources_.size(), (unsigned long long)SearchNodes());
    return true;
}

// §4.6: the source's average trip length into the trip-length map (0 when any trip failed).
void cSC4TrafficSimulator::CompleteTripSourceCalculations(ITrafficLot& source) {
    std::list<cSC4TripData>* trips = source.TripList(source.TrafficSource());
    if (!trips) return;
    if (realisticJunctions_) NoteCommute(source, *trips);   // port; on the thread that runs the simulator, with several cores too
    if (shopping_) shopping_->Passed(source, false);          // port: likewise
    float acc = 0;
    std::uint32_t n = 0;
    bool failed = false;
    for (cSC4TripData& trip : *trips) {
        ++passTotal_;
        const bool probe = (trip.flags & 2) != 0;
        if (trip.kind == 3) {
            trip.flags |= 8;
            const float t = float(trip.count) * trip.distance;
            acc += t;
            n += trip.count;
            if (!probe) {
                if (trip.type < 3) {
                    attempted_[trip.type] += trip.count;
                    routed_[trip.type] += trip.count;
                    carLenSum_ += float(trip.count) * trip.distance;
                    carLenCount_ += trip.count;
                } else {
                    freightLenSum_ += t;
                    freightCount_ += trip.count;
                }
                for (int i = 0; i < 9; ++i)
                    if ((trip.extra >> i) & 1) typeCountsBuilding_[std::size_t(i)] += trip.count;
            }
        } else if (trip.kind == 5) {
            trip.flags &= std::uint8_t(~8u);
            failed = true;
            const float t = float(trip.count) * tunables_.tripScale;
            acc += t;
            n += trip.count;
            if (trip.type < 3) {
                if (!probe) attempted_[trip.type] += trip.count;
            } else {
                freightLenSum_ += t;
                freightCount_ += trip.count;
            }
        } else {
            trip.flags &= std::uint8_t(~8u);
        }
    }
    if (n == 0) return;
    const float average = acc / float(std::int32_t(n));
    SC4RectInt32 rect;
    source.OccupiedRect(rect);
    if (rect.x0 < 0 || rect.z0 < 0 || lastX_ < rect.x0 || lastZ_ < rect.z0) {   // i386 0x0005397e: a neighbor connection
        host_->SetOffMapSourceCost(rect.x0, rect.z0, average);
        return;
    }
    if (!(unsigned(rect.x0) < unsigned(cellsX_) && unsigned(rect.z0) < unsigned(cellsZ_))) return;
    std::uint8_t v = 0;
    if (!failed) {
        const std::uint32_t r = RoundHalfEven(average / tunables_.longTrip * 255.0f);
        v = r > 255 ? 255 : (r == 0 ? 1 : std::uint8_t(r));
    }
    for (int x = rect.x0; x <= rect.x1 && x < cellsX_; ++x)
        for (int z = rect.z0; z <= rect.z1 && z < cellsZ_; ++z) tripLengthMap_->SetTractValue(x, z, v);
}

// ---- states 15, 2, 4, 3, 7, 6, 8 ----------------------------------------------------------------------------------------------

// §4.7: residential lots that are not traffic sources of their own (zones 8, 9 without road access) borrow a neighbour's value.
// State 15 (Windows 0x0070fef0): one source per turn, in slices of the daily step's time.
bool cSC4TrafficSimulator::FinishTripMap(const cSC4LimitTimer& timer) {
    static LimitCheckSite site;
    cSC4LimitCheck check(timer, site);
    while (sourceIndex_ < sources_.size()) {
        if (check.Expired()) return false;
        ITrafficLot& lot = *sources_[sourceIndex_++];
        lot.ClearTripFlag();
        const int zone = lot.ZoneType();
        if (!(zone == 8 || zone == 9) || lot.HasRoadAccess()) continue;
        int lx = 0, lz = 0;
        lot.Location(lx, lz);
        std::uint8_t value = 0;
        if (ITrafficLot* linked = lot.LinkedLot()) {
            int kx = 0, kz = 0;
            linked->Location(kx, kz);
            value = tripLengthMap_->GetCellValue(kx, kz);
        } else {
            bool open[4] = {true, true, true, true};
            bool done = false;
            for (int distance = 1; !done && (open[0] || open[1] || open[2] || open[3]); ++distance) {
                for (int d = 0; d < 4 && !done; ++d) {
                    if (!open[d]) continue;
                    const int x = lx + distance * kSideX[d], z = lz + distance * kSideZ[d];
                    ITrafficLot* other = unsigned(x) < unsigned(cellsX_) && unsigned(z) < unsigned(cellsZ_) ? host_->LotAt(x, z, 0) : nullptr;
                    if (!other || other->ZoneType() != zone) { open[d] = false; continue; }
                    if (other->IsSameLot(&lot) || !other->HasRoadAccess()) continue;
                    value = tripLengthMap_->GetCellValue(x, z);
                    done = true;
                }
            }
        }
        SC4RectInt32 rect;
        lot.OccupiedRect(rect);
        for (int x = rect.x0; x <= rect.x1 && x < cellsX_; ++x)
            for (int z = rect.z0; z <= rect.z1 && z < cellsZ_; ++z)
                if (x >= 0 && z >= 0) tripLengthMap_->SetTractValue(x, z, value);
    }
    return true;
}

// §4.9, state 2 (Windows 0x0071a0c0): one cell per turn of the scanning iterator, in slices of the daily step's time.
// Entering the state put the walk at cell (0, 0) and cleared the working statistics; the end of the walk publishes them.
// Per cell: every fourth cell in both directions writes its block of the commercial map; the first piece of each network
// type 0 - 5, the types in order, gives the cell's peak volume and peak volume / capacity, the accident-prone
// intersections and the statistics, and has its volume decayed; a transit switch on the cell publishes its usage, adds its
// share of capacity in use to the cell's peak ratio and to the statistics of its kinds.
bool cSC4TrafficSimulator::CreateMaps(const cSC4LimitTimer& timer) {
    static LimitCheckSite site;
    cSC4LimitCheck check(timer, site);
    if (scan_.state == 0 && mapDensities_.empty() && Debug()) {   // once a walk: the sums take long in a big city
        double sums[6] = {};
        for (int n = 0; n < 6; ++n)
            if (volume_[std::size_t(n)])
                for (auto& column : volume_[std::size_t(n)]->GetGridData()) for (float v : column) sums[n] += v;
        std::fprintf(stderr, "traffic: volume before maps: walk %.0f road %.0f rail %.0f subway %.0f el %.0f mono %.0f\n", sums[0], sums[1], sums[2], sums[3], sums[4], sums[5]);
    }
    // port: each stored density is read once into a table, where the original looks up the 48 cells around every block, about
    // 480 look-ups a block. The read is sliced by the map's buckets; a rehash moves entries, so then it starts over.
    // A block's cells reach past the east edge; up to 256 cells the original's x wraps there (x & 0xff).
    // A slice can end before the first block is written, and a block shows the roads as they are when it is written, as before
    // (when that is has always depended on the clock).
    const bool wide = WideCells();
    const int tableX = wide ? cellsX_ + 5 : std::min(cellsX_ + 5, 256);
    if (mapDensities_.empty() || (mapBucket_ < mapBuckets_ && mapBuckets_ != edgeDensities_.bucket_count())) {
        mapDensities_.assign(std::size_t(tableX) * std::size_t(cellsZ_), {});
        mapBuckets_ = edgeDensities_.bucket_count();
        mapBucket_ = 0;
    }
    for (; mapBucket_ < mapBuckets_; ++mapBucket_) {
        if (!platform::FixedStep() && check.Expired()) return false;   // a fixed-step run counts clock reads: none are added there
        for (auto it = edgeDensities_.cbegin(mapBucket_); it != edgeDensities_.cend(mapBucket_); ++it) {   // EdgeDensityKey taken apart
            const std::uint64_t key = it->first, type = key >> (wide ? 32 : 16) & 0xff, evening = key >> (wide ? 40 : 24);
            const int x = int(wide ? key >> 16 & 0xffff : key >> 8 & 0xff), z = int(wide ? key & 0xffff : key & 0xff);
            if (x >= tableX || z >= cellsZ_ || evening > 1) continue;
            std::array<std::uint16_t, 4>& cell = mapDensities_[std::size_t(x) * std::size_t(cellsZ_) + std::size_t(z)];
            const std::uint16_t density = it->second.density;
            if (type == 1 || type == 2 || type == 4) cell[evening] = std::uint16_t(cell[evening] + density);
            else if (type == 7 || type == 8) cell[2 + evening] = std::max(cell[2 + evening], density);
        }
    }
    const float commercialScale = tunables_.commercialTrafficScale;   // +0xd0c, property 0x0caaaeb8
    int x = 0, z = 0;
    for (;;) {
        if (check.Expired()) return false;
        if (!NextScanCell(x, z)) break;
        float b = 0, d = 0;   // the cell's peak volume and peak volume / capacity
        if ((x & 3) == 0 && (z & 3) == 0) {
            const int x0 = x, z0 = z;
            std::uint16_t maxM = 0, maxE = 0;
            for (int wz = std::max(0, z0 - 2); wz < std::min(cellsZ_, z0 + 6); ++wz) {
                const bool blockRow = z0 <= wz && wz < z0 + 4;
                const int fromX = blockRow ? std::max(0, x0 - 2) : x0, toX = blockRow ? x0 + 5 : x0 + 3;
                for (int wx = fromX; wx <= toX; ++wx) {
                    const auto& cell = mapDensities_[std::size_t(wide ? wx : wx & 0xff) * std::size_t(cellsZ_) + std::size_t(wz)];
                    maxM = std::max({maxM, cell[0], cell[2]});
                    maxE = std::max({maxE, cell[1], cell[3]});
                }
            }
            const std::uint16_t v = std::uint16_t(maxM + maxE);
            commercialWork_->SetTractValue(x >> 2, z >> 2, std::uint8_t(std::min<std::uint32_t>(255, RoundHalfEven(float(v) * commercialScale))));
        }
        bool any = false;
        const std::vector<NetworkInfo>& infos = grid_[std::size_t(x)][std::size_t(z)];
        for (int n = 0; n < 6; ++n) {
            const auto found = std::find_if(infos.begin(), infos.end(), [n](const NetworkInfo& info) { return info.networkType == n; });
            if (found == infos.end()) continue;
            const NetworkInfo& info = *found;
            any = true;
            float& vol = volume_[std::size_t(n)]->GetGridData()[std::size_t(x)][std::size_t(z)];
            if (n != 2 && n != 3) b = std::max(b, vol);
            const auto bridge = n == 1 && info.highway == HighwayCell::Bridge ? bridges_.find(CellKey(x, z)) : bridges_.end();
            BridgeLevel road{vol, info.inverseCapacity};
            if (bridge != bridges_.end())   // port: the fuller level
                for (const BridgeLevel& level : bridge->second)
                    if (&level == &bridge->second[0] || level.volume * level.inverseCapacity > road.volume * road.inverseCapacity) road = level;
            const float r = road.volume * road.inverseCapacity;
            d = std::max(d, r);
            if (n == 1 && keptCongestion_.PointCount()) {   // port: for RoadLoads, with the mod "realistic" only; every cell is above -1
                for (std::size_t k = 0; const float times : {-1.0f, 1.0f, 1.5f, 2.0f, 3.0f}) roadLoadsWork_[k++] += r > times;
                roadCapacityWork_ += road.inverseCapacity > 0.0f;
            }
            // a road or street cell joining more than three pieces is accident prone with the chance
            // accidentByCongestion(volume / capacity) x accidentByCapacity(capacity)
            if (std::uint32_t(n - 1) < 2u && info.connectionCount > 3) {
                const float byCongestion = accidentByCongestion_.GetOutputValue(r);
                if (0.0f < byCongestion) {
                    const float chance = accidentByCapacity_.GetOutputValue(1.0f / road.inverseCapacity) * byCongestion;
                    if (0.0f < chance) AddIntersectionToAccidentProneList(x, z, chance);
                }
            }
            // the working row holds the sum until the walk's end divides it by the count
            const std::size_t slot = (info.flag7 & 1) ? 13 : std::size_t(std::min<int>(info.pieceType, 12));
            TrafficStatsRow& row = statsWork_[slot];
            ++statsCount_[slot];
            row.average += r;
            if (r > statsCompare_[slot]) {
                statsCompare_[slot] = r;
                row.max = r;
                row.maxX = x;
                row.maxZ = z;
            }
            if (r > 1.0f) ++row.congested;
            ++row.records;
            vol = vol * tunables_.value_bd4;
            if (n == 1) vol += GetBackgroundTraffic(x, z);
            if (bridge != bridges_.end())
                for (BridgeLevel& level : bridge->second) level.volume = vol;   // the background alone
        }
        bool switchHere = false;
        if (const std::uint32_t id = SwitchIdAt(x, z)) {
            if (const auto entry = transitSwitches_.find(id); entry != transitSwitches_.end()) {
                TransitSwitch& sw = entry->second;
                switchHere = true;
                sw.usage = sw.traffic;
                const float ratio = sw.traffic / sw.capacity;
                d = std::max(d, ratio);
                sw.percent = ratio <= 1.0f ? ratio : 1.0f;
                for (std::size_t k = 0; k < switchStatsWork_.size(); ++k) {
                    if (k >= 8 || !(sw.flags & (1u << k))) continue;   // the kinds are the bits of the flags byte
                    TransitSwitchStatsRow& row = switchStatsWork_[k];
                    row.average += sw.percent;
                    ++row.count;
                    if (sw.percent < row.lowest) {
                        row.lowest = sw.percent;
                        row.x = x;
                        row.z = z;
                    }
                }
            }
        }
        if ((any || switchHere) && b < 1.0f) b = 1.0f;
        peakVolume_->SetTractValue(x, z, b);
        peakRatio_->SetTractValue(x, z, d);
    }
    // the walk is done: the sums become averages, the working rows are published and the cell counts replaced
    DropMapDensities();
    roadLoads_ = roadLoadsWork_;
    roadCapacity_ = roadCapacityWork_;
    for (std::size_t s = 0; s < statsWork_.size(); ++s) {
        TrafficStatsRow& row = statsWork_[s];
        if (statsCount_[s] != 0) row.average /= float(statsCount_[s]);
        statsPublished_[s] = row;
        if (s < 13) cellCounts_[s] = row.records;
    }
    for (std::size_t k = 0; k < switchStatsWork_.size(); ++k) {
        TransitSwitchStatsRow& row = switchStatsWork_[k];
        if (row.count != 0) row.average /= float(row.count);
        switchStatsPublished_[k] = row;
    }
    counters_.c908 = cellCounts_[0]; counters_.c90c = cellCounts_[1]; counters_.c910 = cellCounts_[2]; counters_.c914 = cellCounts_[3];
    counters_.c920 = cellCounts_[6]; counters_.c924 = cellCounts_[7]; counters_.c928 = cellCounts_[8]; counters_.c92c = cellCounts_[9];
    counters_.c930 = cellCounts_[10]; counters_.c938 = cellCounts_[12];
    UpdateRoadsBudget();
    UpdateMassTransitBudget();
    FinishedAccidentProneList();
    return true;
}

void cSC4TrafficSimulator::AddIntersectionToAccidentProneList(int x, int z, float chance) { accidentProne_.push_back({x, z, chance}); }

// The cycle's list replaces the published one (the original copies, then clears its working list).
void cSC4TrafficSimulator::FinishedAccidentProneList() {
    accidentProneFinished_ = accidentProne_;
    accidentProne_.clear();
}

// Monthly, at most once per accidentIntervalSeconds of real time: the published accident-prone intersections in a shuffled
// order, each drawn against its chance; the first one that hits, lies in the visible terrain rectangle (as cells: min floored,
// max rounded up) and has a network piece gets an accident (type 2, accidentDurationSeconds long) and the 0x0c05e4c3 message.
void cSC4TrafficSimulator::CheckForAccident() {
    const std::uint32_t now = accidentTimer_.GetElapsedTimeU32();
    if (Debug()) std::fprintf(stderr, "traffic: accident check at %u s (next %u), %zu prone intersections\n", now, nextAccidentCheck_, accidentProneFinished_.size());
    if (now <= nextAccidentCheck_ && !forceAccidentCheck_) return;
    forceAccidentCheck_ = false;
    const float interval = tunables_.accidentIntervalSeconds <= 0.0f ? 0.0f : tunables_.accidentIntervalSeconds;
    nextAccidentCheck_ = now + std::uint32_t(std::int64_t(interval));
    float rect[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    host_->VisibleTerrainRect(rect);
    const int minX = int(std::floor(rect[0] * 0.0625f)), minZ = int(std::floor(rect[1] * 0.0625f));
    const int maxX = int(std::ceil(rect[2] * 0.0625f)), maxZ = int(std::ceil(rect[3] * 0.0625f));
    LinearRandomIterator order(int(accidentProneFinished_.size()), false);
    order.Reset(true);
    std::uint32_t index = 0;
    while (order.Next(index)) {
        const PotentialAccident& candidate = accidentProneFinished_[index];
        const float draw = float(random_->RandomDoubleRangeUniform(0.0, 1.0));
        if (candidate.chance <= draw) continue;
        if (candidate.x < minX || candidate.z < minZ || maxX < candidate.x || maxZ < candidate.z) continue;
        const float ms = tunables_.accidentDurationSeconds * 1000.0f;
        if (!host_->CreateAccidentAtCell(candidate.x, candidate.z, 2, ms <= 0.0f ? 0u : std::uint32_t(std::int64_t(ms)))) continue;
        host_->PostAccidentMessage(candidate.x, candidate.z);
        if (Debug()) std::fprintf(stderr, "traffic: accident at %d,%d (chance %.4f, %zu prone)\n", candidate.x, candidate.z, double(candidate.chance), accidentProneFinished_.size());
        return;
    }
}

// §4.10, state 4 (Windows 0x0070f460): one cell per turn of the scanning iterator, in slices of the daily step's time; the
// end of the walk tells the city the traffic maps changed.
bool cSC4TrafficSimulator::CreateFinalMap(const cSC4LimitTimer& timer) {
    static LimitCheckSite site;
    cSC4LimitCheck check(timer, site);
    const float scale = tunables_.value_eb0;
    int x = 0, z = 0;
    for (;;) {
        if (check.Expired()) return false;
        if (!NextScanCell(x, z)) break;
        const float b = peakVolume_->GetTractValue(x, z);
        if (b == 0.0f) {
            airMap_->SetTractValue(x, z, 0);
            congestionMap_->SetTractValue(x, z, 0);
            continue;
        }
        airMap_->SetTractValue(x, z, std::uint8_t(std::min<std::uint32_t>(255, RoundHalfEven(b * 0.1f))));
        const float c = CongestionCurve(false).GetOutputValue(peakRatio_->GetTractValue(x, z));
        std::uint8_t value = 1;
        if (c > 1.0f) {
            const std::uint32_t g = RoundHalfEven((c - 1.0f) * scale);
            value = g > 255 ? 255 : (g == 0 ? 1 : std::uint8_t(g));
        }
        congestionMap_->SetTractValue(x, z, value);
    }
    host_->PostTrafficMapChanged();
    if (Debug()) {
        std::uint32_t congestedCells = 0;
        for (int cx = 0; cx < cellsX_; ++cx)
            for (int cz = 0; cz < cellsZ_; ++cz)
                if (peakVolume_->GetTractValue(cx, cz) != 0.0f && CongestionCurve(false).GetOutputValue(peakRatio_->GetTractValue(cx, cz)) > 1.0f) ++congestedCells;
        std::fprintf(stderr, "traffic: maps published: road avg %.3f max %.3f at (%d,%d), %u congested cells; routed $%u/$$%u/$$$%u of %u/%u/%u, "
                     "car commute %.2f\n", statsPublished_[0].average, statsPublished_[0].max, statsPublished_[0].maxX, statsPublished_[0].maxZ,
                     congestedCells, routed_[0], routed_[1], routed_[2], attempted_[0], attempted_[1], attempted_[2],
                     carLenCount_ ? carLenSum_ / float(carLenCount_) : 0.0f);
        ScoreAgainstSaved();
        std::fprintf(stderr, "traffic: failed searches %u of %u\n", passCounters_[8], toSearch_);
    }
    return true;
}

// SC4_TRAFFICDEBUG: our published congestion and trip-length maps against the ones the city file carried (the original's last cycle).
void cSC4TrafficSimulator::ScoreAgainstSaved() {
    auto score = [&](const char* name, cSC4SimGrid<std::uint8_t>* grid, const std::vector<std::uint8_t>& saved, std::uint8_t busy) {
        if (!grid || saved.empty()) return;
        std::vector<std::uint8_t> ours;
        for (auto& column : grid->GetGridData()) ours.insert(ours.end(), column.begin(), column.end());
        if (ours.size() != saved.size()) return;
        std::size_t savedSet = 0, oursSet = 0, both = 0, savedBusy = 0, oursBusy = 0, bothBusy = 0;
        double savedSum = 0, oursSum = 0, absDiff = 0;
        for (std::size_t i = 0; i < ours.size(); ++i) {
            const int a = saved[i], b = ours[i];
            savedSet += a != 0; oursSet += b != 0;
            savedBusy += a > busy; oursBusy += b > busy; bothBusy += a > busy && b > busy;
            if (a != 0 && b != 0) { ++both; savedSum += a; oursSum += b; absDiff += std::abs(a - b); }
        }
        std::fprintf(stderr, "traffic: score %s: cells original %zu ours %zu both %zu; mean original %.1f ours %.1f |diff| %.1f; above %d: original %zu ours %zu "
                     "both %zu\n", name, savedSet, oursSet, both, both ? savedSum / double(both) : 0.0, both ? oursSum / double(both) : 0.0,
                     both ? absDiff / double(both) : 0.0, busy, savedBusy, oursBusy, bothBusy);
    };
    score("congestion", congestionMap_, savedCongestion_, 1);
    score("trip length", tripLengthMap_, savedTripLength_, 0);
    if (std::getenv("SC4_TRAFFICDUMP")) {
        static int cycle = 0;
        char path[64];
        std::snprintf(path, sizeof path, "trips_ours%d.txt", ++cycle);
        DumpTrips(path);
        std::snprintf(path, sizeof path, "maps%d.txt", cycle);
        if (std::FILE* f = std::fopen(path, "w")) {   // x z saved-trip ours-trip saved-congestion ours-congestion
            std::vector<std::uint8_t> trip, cong;
            for (auto& column : tripLengthMap_->GetGridData()) trip.insert(trip.end(), column.begin(), column.end());
            for (auto& column : congestionMap_->GetGridData()) cong.insert(cong.end(), column.begin(), column.end());
            for (std::size_t i = 0; i < trip.size() && i < savedTripLength_.size() && i < cong.size() && i < savedCongestion_.size(); ++i)
                if (trip[i] || savedTripLength_[i] || cong[i] || savedCongestion_[i])
                    std::fprintf(f, "%zu %zu %d %d %d %d\n", i / std::size_t(cellsZ_), i % std::size_t(cellsZ_), savedTripLength_[i], trip[i], savedCongestion_[i], cong[i]);
            std::fclose(f);
        }
    }
}

void cSC4TrafficSimulator::ReportTripsInRect(std::FILE* out, int x0, int z0, int x1, int z1) {
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    int shown = 0;
    for (auto& lot : lots) {
        SC4RectInt32 r;
        lot->OccupiedRect(r);
        if (r.x1 < x0 || r.x0 > x1 || r.z1 < z0 || r.z0 > z1) continue;
        ++shown;
        bool source = false;
        for (auto& s : sources_)
            if (s->IsSameLot(lot.get()) || lot->IsSameLot(s.get())) { source = true; break; }
        std::list<cSC4TripData>* trips = lot->TripList(lot->TrafficSource());
        const int trip = tripLengthMap_ && unsigned(r.x0) < unsigned(cellsX_) && unsigned(r.z0) < unsigned(cellsZ_) ? tripLengthMap_->GetCellValue(r.x0, r.z0) : -1;
        std::fprintf(out, "triprect: lot %d,%d..%d,%d zone %d road access %d source %d trip length map %d trips %zu\n", r.x0, r.z0, r.x1, r.z1, lot->ZoneType(),
                     lot->HasRoadAccess() ? 1 : 0, source ? 1 : 0, trip, trips ? trips->size() : std::size_t(0));
        if (!trips) continue;
        for (const cSC4TripData& t : *trips) {
            std::fprintf(out, "triprect:   type %u strategy %u flags %x status %u count %u dest %d,%d length %.3f types %x route %zu back %zu raw", t.type, t.index, t.flags,
                         t.kind, t.count, t.sourceX, t.sourceZ, t.distance, t.extra, t.route.size(), t.routeReversed.size());
            for (std::size_t i = 0; i < t.route.size() && i < 40; ++i) std::fprintf(out, " %02x", t.route[i]);
            std::fprintf(out, "\n");
        }
    }
    std::fprintf(out, "triprect %d,%d..%d,%d: %d lots, %zu sources in the cycle, state %d\n", x0, z0, x1, z1, shown, sources_.size(), int(cycleState_));
}

void cSC4TrafficSimulator::DumpTrips(const char* path) {
    std::FILE* f = std::fopen(path, "w");
    if (!f) return;
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    for (auto& lot : lots) {
        std::list<cSC4TripData>* trips = lot->TripList(lot->TrafficSource());
        if (!trips) continue;
        SC4RectInt32 r;
        lot->OccupiedRect(r);
        for (const cSC4TripData& t : *trips)
            std::fprintf(f, "%d %d %d %d %d type %u strategy %u flags %u status %u count %u dest %d %d len %.3f types %x route %zu back %zu\n", r.x0, r.z0, r.x1, r.z1,
                         lot->ZoneType(), t.type, t.index, t.flags, t.kind, t.count, t.sourceX, t.sourceZ, t.distance, t.extra, t.route.size(), t.routeReversed.size());
    }
    std::fclose(f);
}

namespace {
constexpr unsigned kCommuteTransitMask = 0x1cc;   // bus, passenger train, subway, el-train, monorail
constexpr unsigned kCommuteModeMask = 0x1ff;

// The way out by how it ends, an index of kArrivalLabels: by car, from a garage or station on foot, with transit, on foot.
std::size_t ArrivalOf(const std::vector<std::uint8_t>& route, std::vector<RouteRecord>& cells) {
    if (!ReadRoute(route, cells) || cells.empty()) return 3;
    unsigned used = 0;
    for (const RouteRecord& cell : cells) used |= 1u << cell.type;
    if (cells.back().type == 1) return 0;
    if (used & 2) return 1;
    return used & kCommuteTransitMask ? 2 : 3;
}

bool HasCommuteRoute(const cSC4TripData& trip) {
    // A trip waiting for a search (0, 1) can still hold its last route.
    return trip.kind != 4 && trip.kind != 5 && !trip.route.empty();
}

template <class Visitor>
void VisitReportedTrips(ITrafficHost& host, Visitor visit) {
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host.AllLots(lots);
    for (auto& lot : lots) {
        const auto* trips = lot->TripList(lot->TrafficSource());
        if (!trips) continue;
        for (const cSC4TripData& trip : *trips)
            if (!(trip.flags & 2)) visit(trip);   // reachability probes carry no commuters
    }
}
}  // namespace

void cSC4TrafficSimulator::ReportTruckLoad(std::FILE* out, const char* label) const {
    if (!host_) {
        std::fprintf(out, "truckload %s: no city\n", label);
        return;
    }
    std::uint64_t carCells = 0, truckCells = 0, trucks = 0;
    std::vector<std::unique_ptr<ITrafficLot>> sources;
    host_->AllTrafficSources(sources);
    std::vector<RouteRecord> records;
    for (const auto& source : sources) {
        const auto* trips = source->TripList(source->TrafficSource());
        if (!trips) continue;
        for (const cSC4TripData& trip : *trips) {
            if ((trip.flags & 2) || !HasCommuteRoute(trip)) continue;
            bool usesTruck = false;
            const auto countCells = [&](const std::vector<std::uint8_t>& route, std::uint64_t count) {
                if (!ReadRoute(route, records)) return;
                for (const RouteRecord& rec : records) {
                    if (unsigned(rec.x) >= unsigned(cellsX_) || unsigned(rec.z) >= unsigned(cellsZ_)) continue;
                    if (rec.type == 1) carCells += count;
                    if (rec.type == kTruckTravelType) {
                        truckCells += count;
                        usesTruck = true;
                    }
                }
            };
            // ApplyTrip uses the outbound path twice for a shared commute route. Freight only has an outbound leg.
            countCells(trip.route, trip.type != 3 && (trip.flags & 1) ? 2ull * trip.count : trip.count);
            if (trip.type != 3 && !(trip.flags & 1)) countCells(trip.routeReversed, trip.count);
            if (usesTruck) trucks += trip.count;
        }
    }
    // These are the game's round totals, which are still accumulating while sources are being searched.
    const float freightMinutes = freightCount_ ? freightLenSum_ / float(freightCount_) : 0.0f;
    std::fprintf(out, "truckload %s: car_cells=%llu truck_cells=%llu trucks=%llu freight_minutes=%.3f freight_trips=%u weight=%g\n",
                 label, static_cast<unsigned long long>(carCells), static_cast<unsigned long long>(truckCells),
                 static_cast<unsigned long long>(trucks), freightMinutes, freightCount_, truckWeight_);
}

cSC4TrafficSimulator::ModeSplit cSC4TrafficSimulator::CommuteModeSplit() const {
    ModeSplit out;
    if (!host_) return out;
    VisitReportedTrips(*host_, [&](const cSC4TripData& t) {
        if (t.type == 3) {
            out.freight += t.count;
            return;
        }
        out.commuters += t.count;
        if (!HasCommuteRoute(t)) {
            out.unrouted += t.count;
            return;
        }
        out.routed += t.count;
        out.minutes += double(t.count) * double(t.distance);
        for (int k = 0; k < 9; ++k)
            if ((t.extra >> k) & 1) out.byType[std::size_t(k)] += t.count;
        const bool transit = (t.extra & kCommuteTransitMask) != 0;
        if ((t.extra & kCommuteModeMask) == 1) out.walkOnly += t.count;
        if (transit) out.transit += t.count;
        if (t.index < 3) {
            out.byStrategy[t.index][0] += t.count;
            if (transit) out.byStrategy[t.index][1] += t.count;
            if (t.extra & 2) out.byStrategy[t.index][2] += t.count;
        }
    });
    return out;
}

void cSC4TrafficSimulator::ReportParkCount(std::FILE* out, const char* label) const {
    std::array<ParkCounts, kParkBandLabels.size()> bands{};
    ParkCounts outsideOrNoBuilding;
    std::uint64_t unrouted = 0;
    std::set<std::pair<int, int>> seenLots;
    std::vector<RouteRecord> route;
    // Job places around the destination, followed by the outside, 10+, and free/paid parking groups.
    constexpr std::size_t outside = kPlaceBandLabels.size();
    std::array<std::array<std::uint64_t, 5>, outside + 4> around{};
    ParkingTable table;
    if (host_) FillParkingTable(table);

    if (host_) VisitReportedTrips(*host_, [&](const cSC4TripData& trip) {
        if (trip.type == 3) return;
        if (!HasCommuteRoute(trip)) {
            unrouted += trip.count;
            return;
        }

        ParkCounts counts;
        counts.commuters = trip.count;
        if (trip.extra & 2) counts.anycar = trip.count;
        if (trip.extra & kCommuteTransitMask) counts.transit = trip.count;
        if ((trip.extra & kCommuteModeMask) == 1) counts.walk = trip.count;
        if (ReadRoute(trip.route, route)) {
            if (route.back().type == 1) counts.car = trip.count;
            if (route.back().type == 0 &&
                std::any_of(route.begin(), route.end(), [](const RouteRecord& cell) { return cell.type == 1; }))
                counts.carwalk = trip.count;
        }

        const bool inCity = unsigned(trip.sourceX) < unsigned(cellsX_) && unsigned(trip.sourceZ) < unsigned(cellsZ_);
        const std::size_t arrival = ArrivalOf(trip.route, route);
        const auto addArrival = [&](std::size_t row) {
            around[row][0] += trip.count;
            around[row][1 + arrival] += trip.count;
        };
        const float places = table.Places(trip.sourceX, trip.sourceZ);
        addArrival(inCity ? PlaceBand(places) : outside);
        if (inCity) {
            if (places >= 10.0f) addArrival(outside + 1);
            addArrival(places <= ParkingTable::kFreePlaces ? outside + 2 : outside + 3);
        }

        ITrafficLot* lot = nullptr;
        if (inCity) lot = host_->LotAt(trip.sourceX, trip.sourceZ, 0);
        if (!lot || !lot->Building()) {
            outsideOrNoBuilding += counts;
            return;
        }

        SC4RectInt32 rect;
        lot->OccupiedRect(rect);
        const auto width = std::max(0, rect.x1 - rect.x0 + 1);
        const auto depth = std::max(0, rect.z1 - rect.z0 + 1);
        const auto* holder = lot->Properties();
        std::uint64_t jobs = 0;
        // Capacity lanes 0–2 are jobs by wealth; lane 3 is freight.
        if (holder)
            for (unsigned wealth = 0; wealth < 3; ++wealth) jobs += GetMaxTripCapacity(holder, wealth);
        if (seenLots.emplace(rect.x0, rect.z0).second) {
            counts.lots = 1;
            counts.jobs = jobs;
        }
        bands[ParkBand(jobs, std::uint64_t(width) * std::uint64_t(depth))] += counts;
    });

    const auto print = [&](const char* band, const ParkCounts& counts) {
        std::fprintf(out, "parkcount %s band=%s lots=%llu jobs=%llu commuters=%llu car=%llu carwalk=%llu transit=%llu walk=%llu anycar=%llu",
                     label, band, (unsigned long long)counts.lots, (unsigned long long)counts.jobs,
                     (unsigned long long)counts.commuters, (unsigned long long)counts.car, (unsigned long long)counts.carwalk,
                     (unsigned long long)counts.transit, (unsigned long long)counts.walk, (unsigned long long)counts.anycar);
    };
    ParkCounts total = outsideOrNoBuilding;
    for (std::size_t i = 0; i < bands.size(); ++i) {
        print(kParkBandLabels[i], bands[i]);
        std::fputc('\n', out);
        total += bands[i];
    }
    print("outside-or-no-building", outsideOrNoBuilding);
    std::fputc('\n', out);
    print("total", total);
    std::fprintf(out, " unrouted=%llu allcommuters=%llu\n", (unsigned long long)unrouted,
                 (unsigned long long)(total.commuters + unrouted));
    std::fprintf(out, "parkcount %s note=car ends in car mode; carwalk uses a car and ends on foot. The outbound route shows modes, "
                      "but does not identify a parking facility. Transit, walk and anycar use the modesplit round-trip mask. "
                      "Transit and anycar can overlap arrival counts. The places= rows: the outbound route alone, by the job places a cell "
                      "over the 9x9 cells around the job.\n", label);
    std::fprintf(out, "parkcount %s searchnodes=%llu\n", label, (unsigned long long)SearchNodes());
    for (std::size_t row = 0; row < around.size(); ++row) {
        constexpr const char* groups[] = {"outside", "10+", "free", "paid"};
        const char* band = row < outside ? kPlaceBandLabels[row] : groups[row - outside];
        std::fprintf(out, "parkcount %s places=%s commuters=%llu", label, band, (unsigned long long)around[row][0]);
        for (std::size_t a = 0; a < kArrivalLabels.size(); ++a)
            std::fprintf(out, " %s=%llu", kArrivalLabels[a], (unsigned long long)around[row][1 + a]);
        std::fputc('\n', out);
    }
}

// Kit verb parkprobe (realistic.parking's measurement, PARKING_PLAN P1): every stored commuter group with a job, workers as weight,
// searched again to that job against the city as it stands, without parking and with each whole time. The game's setup and way
// back are used; no road or job is taken and the group is not changed. `walkCar`: no transit, with and without parking.
// `exact`: each search with parking once more without the estimate of the way left, and how many end differently.
void cSC4TrafficSimulator::ReportParkProbe(std::FILE* out, const char* label, bool walkCar, bool exact) {
    if (!host_ || !graph_) {
        std::fprintf(out, "parkprobe %s: no city\n", label);
        return;
    }
    static constexpr std::array<float, 3> kTops{0.4f, 0.6f, 0.8f};
    struct Probe final : PathGraph {
        using PathGraph::PathGraph;
        bool noEstimate = false;
        bool TakesTrips() override { return false; }
        void SetDestinationByte(int, int, std::uint8_t) override {}
        void DecrementFreeDestinations(int) override {}
        float NearestDestinationAttractiveness() override { return noEstimate ? 0.0f : PathGraph::NearestDestinationAttractiveness(); }
    } graph(*this);
    cSC4PathFinder there(&graph), back(&graph);
    for (cSC4PathFinder* finder : {&there, &back}) {
        finder->Init();
        finder->SetBatch(true);   // no clock read, no trace note
    }
    const Finders finders{graph, there, back};
    ParkingTable table;
    FillParkingTable(table);

    struct Row {
        std::uint64_t workers = 0, noReach = 0, paying = 0, changed = 0, payingChanged = 0, lost = 0, payingLost = 0, differ = 0, payingDiffer = 0;
        std::array<std::array<std::uint64_t, 5>, 4> moves{};   // by arrival without parking, then with it ([4]: out of reach)
    };
    // by top, then: 0 all, 1 job places around the job, 2 jobs per cell of the job's building; the band; wealth 0..2, 3 all
    std::map<std::array<int, 4>, Row> rows;
    struct Way { bool found = false; std::size_t arrival = 3; int x = 0, z = 0; };
    std::vector<RouteRecord> cells;
    std::uint64_t groups = 0, all = 0, withJob = 0, noReach = 0;

    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    for (auto& source : lots) {
        std::list<cSC4TripData>* trips = source->TripList(source->TrafficSource());
        if (!trips) continue;
        SC4RectInt32 home;
        source->OccupiedRect(home);
        for (const cSC4TripData& group : *trips) {
            if ((group.flags & 2) || group.type > 2) continue;   // probes and freight
            all += group.count;
            if (group.kind != 1 && group.kind != 3) continue;   // no job
            ++groups;
            withJob += group.count;
            const auto search = [&](float top, bool noEstimate) {
                cSC4TripData trip = group;
                trip.kind = 1;   // back to the same job
                graph.noEstimate = noEstimate;
                SetupTripFor(finders, home, trip, false);
                there.SetParking(top > 0.0f ? &table : nullptr, top);
                if (walkCar) {
                    const std::uint16_t start = there.StartTravelTypes() & 0x3;
                    there.SetTravelTypeMasks(there.AllowedTravelTypes() & 0x3, start ? start : 0x3);
                }
                Way way;
                way.found = PerformPathSearch(finders, home, trip) != 0;
                if (way.found) way = {true, ArrivalOf(trip.route, cells), trip.sourceX, trip.sourceZ};
                return way;
            };
            const Way base = search(0.0f, false);
            const int x = base.found ? base.x : group.sourceX, z = base.found ? base.z : group.sourceZ;
            const bool inCity = unsigned(x) < unsigned(cellsX_) && unsigned(z) < unsigned(cellsZ_);
            const int places = inCity ? int(PlaceBand(table.Places(x, z))) : int(kPlaceBandLabels.size());
            int lotBand = int(kParkBandLabels.size());
            if (ITrafficLot* job = inCity ? host_->LotAt(x, z, 0) : nullptr; job && job->Building()) {
                SC4RectInt32 r;
                job->OccupiedRect(r);
                std::uint64_t jobs = 0;
                for (unsigned w = 0; job->Properties() && w < 3; ++w) jobs += GetMaxTripCapacity(job->Properties(), w);
                lotBand = int(ParkBand(jobs, std::uint64_t(r.x1 - r.x0 + 1) * std::uint64_t(r.z1 - r.z0 + 1)));
            }
            if (!base.found) noReach += group.count;
            for (int t = 0; t < int(kTops.size()); ++t) {
                const float top = kTops[std::size_t(t)];
                Way with, sure;
                bool differs = false;
                if (base.found) {
                    with = search(top, false);
                    if (exact) {
                        sure = search(top, true);
                        differs = sure.found != with.found ||
                                  (with.found && (sure.arrival != with.arrival || sure.x != with.x || sure.z != with.z));
                    }
                }
                const bool pays = base.found && base.arrival == 0 && table.Minutes(base.x, base.z, top) > 0.0f;
                const int wealth = group.type;
                for (const std::array<int, 4>& key : {std::array{t, 0, 0, 3}, std::array{t, 0, 0, wealth}, std::array{t, 1, places, 3},
                                                      std::array{t, 1, places, wealth}, std::array{t, 2, lotBand, 3}, std::array{t, 2, lotBand, wealth}}) {
                    Row& row = rows[key];
                    const std::uint32_t n = group.count;
                    if (!base.found) {
                        row.noReach += n;
                        continue;
                    }
                    row.workers += n;
                    row.moves[base.arrival][with.found ? with.arrival : 4] += n;
                    if (pays) row.paying += n;
                    const std::uint32_t paid = pays ? n : 0;
                    if (!with.found) {
                        row.lost += n;
                        row.payingLost += paid;
                    } else if (with.arrival != base.arrival) {
                        row.changed += n;
                        row.payingChanged += paid;
                    }
                    if (differs) {
                        row.differ += n;
                        row.payingDiffer += paid;
                    }
                }
            }
        }
    }

    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    std::fprintf(out, "parkprobe %s travel=%s exact=%d groups=%llu allcommuters=%llu withjob=%llu noreach=%llu\n", label,
                 walkCar ? "walkcar" : "all", exact ? 1 : 0, u(groups), u(all), u(withJob), u(noReach));
    for (const auto& [key, row] : rows) {
        const auto [t, by, band, wealth] = key;
        const char* byName = by == 0 ? "all" : by == 1 ? "places" : "lot";
        const char* bandName = by == 0 ? "all"
                             : by == 1 ? (band < int(kPlaceBandLabels.size()) ? kPlaceBandLabels[std::size_t(band)] : "outside")
                                       : (band < int(kParkBandLabels.size()) ? kParkBandLabels[std::size_t(band)] : "none");
        static constexpr const char* kWealths[] = {"1", "2", "3", "all"};
        std::fprintf(out, "parkprobe %s top=%.1f by=%s band=%s wealth=%s workers=%llu noreach=%llu paying=%llu changed=%llu payingchanged=%llu "
                          "lost=%llu payinglost=%llu differ=%llu payingdiffer=%llu",
                     label, double(kTops[std::size_t(t)]), byName, bandName, kWealths[wealth], u(row.workers), u(row.noReach), u(row.paying),
                     u(row.changed), u(row.payingChanged), u(row.lost), u(row.payingLost), u(row.differ), u(row.payingDiffer));
        for (std::size_t from = 0; from < kArrivalLabels.size(); ++from)
            for (std::size_t to = 0; to <= kArrivalLabels.size(); ++to)
                if (row.moves[from][to])
                    std::fprintf(out, " %s>%s=%llu", kArrivalLabels[from], to < kArrivalLabels.size() ? kArrivalLabels[to] : "lost",
                                 u(row.moves[from][to]));
        std::fputc('\n', out);
    }
    std::fflush(out);
}

// ---- port (mod "realistic"): who has no job -----------------------------------------------------------------------------------

// The game's test for stored routes (ConfirmRoute) leaves out one rule of the car search: which side the car had entered the cell
// before through (cSC4PathFinder::FindPath, the prior-car words). True with the first cell where the route breaks it. A tunnel or ferry
// jump hides the side a cell was entered through: a turn that needs it sets `unchecked` instead.
bool cSC4TrafficSimulator::TurnsAgainstRule(const std::vector<std::uint8_t>& route, int& x, int& z, bool* unchecked) const {
    std::vector<RouteRecord> records;
    if (!ReadRoute(route, records)) return false;
    const auto inCity = [&](const RouteRecord& r) { return unsigned(r.x) < unsigned(cellsX_) && unsigned(r.z) < unsigned(cellsZ_); };
    const auto step = [](const RouteRecord& a, const RouteRecord& b) { return std::abs(b.x - a.x) + std::abs(b.z - a.z) == 1; };
    for (std::size_t i = 1; i + 1 < records.size(); ++i) {
        const RouteRecord &r = records[i], &next = records[i + 1], &last = records[i - 1];
        if (r.type != 1 || next.type != 1 || r.exit < 0 || !inCity(r) || !step(r, next)) continue;
        if (r.entry < 0 || !step(last, r) || (i > 1 && (last.entry < 0 || !step(records[i - 2], last)))) {
            if (unchecked) *unchecked = true;
            continue;
        }
        const unsigned prior = CellConnections(r.x, r.z).priorCar[std::size_t(r.entry & 3)] >> (4 * r.exit);
        bool allowed = i > 1 && ((prior >> last.entry) & 1);
        // the first cell's side is not in the route: any side a start could have had
        if (i == 1 && (last.exit < 0 || !inCity(last))) allowed = true;
        else if (i == 1)
            for (int side = 0; side < 4; ++side)
                allowed = allowed || (((CellConnections(last.x, last.z).masks[1] >> (4 * side + last.exit)) & 1) && ((prior >> side) & 1));
        if (!allowed) {
            x = r.x;
            z = r.z;
            return true;
        }
    }
    return false;
}

// Kit verb shopprobe (OCB-T1 slice 2: shopping only measured; T1_TRIPS_PLAN.md section 3, way (e)). Shopping trips are searched as
// the shoppers' (ShopMap), nothing of the city changes, and the load is summed in arrays of its own. Cars stay fractions, in the
// reference (every home) and in the samples alike: one home for each tile, or every home for one goal, the goals by turns (turns0,
// and turns1 the round after; turnsmean: their mean). `check`: 100 of the routes the 8x8 tiles use, tested. `kept`: the shoppers on
// the roads against the reference (Shopping::Report). Lots are looked up without the host's cache of lot views (LotRectAt).
void cSC4TrafficSimulator::ReportShopProbe(std::FILE* out, const char* label, bool check, int centrePercent, bool kept) {
    if (!host_ || !graph_) {
        std::fprintf(out, "shopprobe %s: no city\n", label);
        return;
    }
    if (kept && !shopping_) {
        std::fprintf(out, "shopprobe %s kept: shoppers are off\n", label);
        return;
    }
    constexpr double kTripsPerDriver = 0.3;   // three trips there and back for ten workers who drive to work
    ShopMap graph(*this);

    host_->PrepareLotLookup();
    const auto lotRect = [&](int x, int z) { return graph.LotRect(x, z); };
    struct Load { std::vector<std::array<float, 3>> cars; double driven = 0; };   // of a cell: crossings, then a bridge's two levels
    const auto cell = [&](int x, int z) { return std::size_t(x) * std::size_t(cellsZ_) + std::size_t(z); };
    const std::size_t cellCount = std::size_t(cellsX_) * std::size_t(cellsZ_);
    std::vector<RouteRecord> records;
    const auto drive = [&](Load& load, const std::vector<std::uint8_t>& route, const SC4RectInt32& origin, double cars) {
        int cells = 0;
        if (!ReadRoute(route, records)) return cells;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const RouteRecord& r = records[i];
            if (r.type != 1 || !graph.InCity(r.x, r.z) || !GetNetworkInfo(1, r.x, r.z)) continue;
            ++cells;
            std::array<float, 3>& at = load.cars[cell(r.x, r.z)];
            at[0] += float(cars);
            if (!BridgeLevels(r.x, r.z)) continue;
            const int entry = i == 0 ? FirstEntry(r, origin) : r.entry;
            for (int level = 0; level < 2; ++level)
                if (entry < 0 || level == (entry & 1)) at[std::size_t(1 + level)] += float(cars);   // no known side: both
        }
        load.driven += cars * cells;
        return cells;
    };

    struct Way { bool found = false; float minutes = 0; std::uint64_t places = 0; double micros = 0; cSC4TripData trip; SC4RectInt32 from{}; };
    struct Home { SC4RectInt32 rect{}; double drivers = 0; bool road = false; std::array<std::optional<Way>, 2> ways{}; };
    std::vector<Home> homes;
    const auto blockOf = ShopMap::Block;
    Load commuters;
    commuters.cars.resize(cellCount);
    const bool carpool = host_->OrdinanceOn(kOrdinanceCarpool);
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    graph.List(lots, centrePercent);
    for (auto& lot : lots) {
        SC4RectInt32 rect;
        lot->OccupiedRect(rect);
        const std::list<cSC4TripData>* trips = lot->TripList(lot->TrafficSource());
        if (!trips) continue;
        Home home{rect, 0, lot->HasRoadAccess()};
        bool lives = false;
        for (const cSC4TripData& group : *trips) {
            if ((group.flags & 2) || group.type > 2) continue;   // probes and freight
            lives = true;
            if (!HasCommuteRoute(group) || !(group.extra & 2)) continue;   // not by car
            home.drivers += group.count;
            const double cars = carpool ? std::ceil(double(float(group.count) * 0.8f)) : double(group.count);
            const bool oneRoad = group.flags & 1;
            drive(commuters, group.route, rect, oneRoad ? 2 * cars : cars);
            if (!oneRoad) drive(commuters, group.routeReversed, lotRect(group.sourceX, group.sourceZ), cars);
        }
        if (lives) homes.push_back(std::move(home));
    }
    std::sort(homes.begin(), homes.end(), [](const Home& a, const Home& b) {   // a tie in a tile goes by position
        return std::tie(a.rect.z0, a.rect.x0) < std::tie(b.rect.z0, b.rect.x0);
    });


    // goal 0: the nearest shop, 1: the nearest centre. Searched once: a sample's home searches as it does in the reference.
    const auto search = [&](Home& home, int goal) -> const Way& {
        std::optional<Way>& way = home.ways[std::size_t(goal)];
        if (way) return *way;
        way.emplace();
        way->from = home.rect;
        const std::uint64_t before = graph.there.NodesExpandedTotal() + graph.back.NodesExpandedTotal();
        const auto began = std::chrono::steady_clock::now();
        way->found = graph.Search(home.rect, goal, way->trip);
        way->micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - began).count();
        way->places = graph.there.NodesExpandedTotal() + graph.back.NodesExpandedTotal() - before;
        way->minutes = graph.there.GetTripLength();
        return *way;
    };
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    struct Tile { double drivers = 0; std::uint64_t homes = 0; Home* pick = nullptr; long off = 0; };
    const auto tilesOf = [&](int size) {
        std::map<std::pair<int, int>, Tile> tiles;
        for (Home& home : homes) {
            const auto at = blockOf(home.rect, size);
            Tile& tile = tiles[at];
            tile.drivers += home.drivers;
            tile.homes += home.drivers > 0;
            // the home with road access nearest the tile's middle (in half cells), whoever drives this round
            const long dx = home.rect.x0 + home.rect.x1 - (2 * at.second * size + size - 1);
            const long dz = home.rect.z0 + home.rect.z1 - (2 * at.first * size + size - 1);
            if (home.road && (!tile.pick || dx * dx + dz * dz < tile.off)) tile.pick = &home, tile.off = dx * dx + dz * dz;
        }
        return tiles;
    };
    const auto goalOf = [](const std::pair<int, int>& at) { return (at.first + at.second) & 1; };   // tiles take turns, as a chess board

    if (check) {
        const int reach = std::max<int>(1, int(tunables_.value_ea8));
        const auto beside = [&](const RouteRecord& r, const SC4RectInt32& lot) {
            const int dx = std::max({lot.x0 - r.x, r.x - lot.x1, 0}), dz = std::max({lot.z0 - r.z, r.z - lot.z1, 0});
            return (dx == 0 && dz <= reach) || (dz == 0 && dx <= reach);
        };
        std::uint64_t trips = 0, legal = 0, unchecked = 0, sameShop = 0, sameRoad = 0, stored = 0, turns = 0;
        constexpr int kCheckTile = 8;
        std::vector<std::pair<Home*, int>> used;   // the routes the tiles use, in the tiles' order over the map
        for (const auto& [at, tile] : tilesOf(kCheckTile))
            if (tile.drivers > 0 && tile.pick && search(*tile.pick, goalOf(at)).found) used.push_back({tile.pick, goalOf(at)});
        const std::size_t want = std::min<std::size_t>(100, used.size());
        for (std::size_t i = 0; i < want; ++i) {
            const auto [picked, goal] = used[i * used.size() / want];
            Home& home = *picked;
            const Way& way = search(home, goal);
            ++trips;
            const int sx = way.trip.sourceX, sz = way.trip.sourceZ;
            const SC4RectInt32 shop = lotRect(sx, sz);
            const auto fail = [&](const char* leg, const char* rule, int x, int z) {
                std::fprintf(out, "shopprobe %s check fail home=%d,%d shop=%d,%d way=%s rule=%s cell=%d,%d\n", label, home.rect.x0,
                             home.rect.z0, sx, sz, leg, rule, x, z);
            };
            const bool oneRoad = way.trip.flags & 1;
            sameRoad += oneRoad;
            bool good = true, same = true, unknown = false;
            for (int leg = 0; leg < (oneRoad ? 1 : 2); ++leg) {
                const auto& route = leg ? way.trip.routeReversed : way.trip.route;
                const char* name = leg ? "back" : "there";
                int x = -1, z = -1;
                if (!ConfirmRoute(route)) {
                    good = false;
                    ++stored;
                    fail(name, "stored", x, z);
                }
                if (TurnsAgainstRule(route, x, z, &unknown)) {
                    good = false;
                    ++turns;
                    fail(name, "turn", x, z);
                }
                if (leg && ReadRoute(route, records) && !records.empty() &&
                    !(beside(records.front(), shop) && beside(records.back(), home.rect))) {
                    same = false;
                    fail(name, "shop", records.front().x, records.front().z);
                }
            }
            legal += good && !unknown;
            unchecked += good && unknown;
            sameShop += same;
        }
        std::fprintf(out, "shopprobe %s check tile=%d homes=%llu routes=%llu trips=%llu legal=%llu unchecked=%llu sameshop=%llu sameroad=%llu "
                          "storedfail=%llu turnfail=%llu\n",
                     label, kCheckTile, u(homes.size()), u(used.size()), u(trips), u(legal), u(unchecked), u(sameShop), u(sameRoad),
                     u(stored), u(turns));
        return;
    }

    struct Run {
        Load load;
        double trips = 0, minutes = 0, there = 0, back = 0;
        std::array<std::uint64_t, 2> missedHomes{};
        std::array<double, 2> missedDrivers{};
        std::uint64_t searches = 0, places = 0, mostPlaces = 0, slow = 0;   // slow: over half a millisecond
        double micros = 0, longest = 0;
    };
    // `share` of the drivers' trips to one goal, the way `way` (none: no home to search from)
    const auto send = [&](Run& run, const Way* way, int goal, std::uint64_t count, double drivers, double share) {
        if (way) {
            ++run.searches;
            run.places += way->places;
            run.mostPlaces = std::max(run.mostPlaces, way->places);
            run.micros += way->micros;
            run.longest = std::max(run.longest, way->micros);
            run.slow += way->micros > 500;
        }
        if (!way || !way->found) {
            run.missedHomes[std::size_t(goal)] += count;
            run.missedDrivers[std::size_t(goal)] += drivers;
            return;
        }
        const double trips = drivers * share, cars = trips * (carpool ? 0.8 : 1.0);
        run.trips += trips;
        run.minutes += trips * double(way->minutes);
        const bool oneRoad = way->trip.flags & 1;
        const SC4RectInt32 from = way->from, shop = oneRoad ? from : lotRect(way->trip.sourceX, way->trip.sourceZ);
        run.there += trips * drive(run.load, way->trip.route, from, cars);
        run.back += trips * drive(run.load, oneRoad ? way->trip.route : way->trip.routeReversed, shop, cars);
    };
    constexpr std::array<const char*, 6> kNames{"all", "8x8", "16x16", "turns0", "turns1", "turnsmean"};
    std::array<Run, 5> runs;
    std::uint64_t driving = 0;
    double drivers = 0;
    for (Run& run : runs) run.load.cars.resize(cellCount);
    const auto sample = [&](Run& run, int size) {
        for (const auto& [at, tile] : tilesOf(size))
            if (tile.drivers > 0)
                send(run, tile.pick ? &search(*tile.pick, goalOf(at)) : nullptr, goalOf(at), tile.homes, tile.drivers, kTripsPerDriver);
    };
    if (kept) {
        for (Home& home : homes)
            for (int goal = 0; goal < 2 && home.drivers > 0; ++goal)
                send(runs[0], &search(home, goal), goal, 1, home.drivers, shopping_->perTen / 20);
        shopping_->Report(out, label, runs[0].load.cars);
        return;
    }
    const auto began = std::chrono::steady_clock::now();
    sample(runs[1], 8);   // before the reference, so that none of its searches is done yet
    const double sampleMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    for (Home& home : homes) {
        if (home.drivers <= 0) continue;
        ++driving;
        drivers += home.drivers;
        for (int goal = 0; goal < 2; ++goal) send(runs[0], &search(home, goal), goal, 1, home.drivers, kTripsPerDriver / 2);
    }
    sample(runs[2], 16);
    for (std::size_t round = 0; round < 2; ++round)
        for (std::size_t i = 0; i < homes.size(); ++i) {   // homes are in order of position: neighbours take turns
            if (homes[i].drivers <= 0) continue;
            const int goal = int((i + round) & 1);
            send(runs[3 + round], &search(homes[i], goal), goal, 1, homes[i].drivers, kTripsPerDriver);
        }

    const auto over = [&](int x, int z, const NetworkInfo& info, const std::array<float, 3>& a, const std::array<float, 3>& b) {
        if (const auto* levels = BridgeLevels(x, z))
            return (a[1] + b[1]) * (*levels)[0].inverseCapacity > 1 || (a[2] + b[2]) * (*levels)[1].inverseCapacity > 1;
        return (a[0] + b[0]) * info.inverseCapacity > 1;
    };
    struct Compare {
        std::uint64_t newOver = 0, busy = 0, within = 0, otherSide = 0, heavy = 0, heavyWithin = 0;   // heavy: 1,000 cars of all and up
        double busyCars = 0, withinCars = 0, heavyCars = 0, heavyWithinCars = 0;                      // of all, on those cells
        double worst = 0, all = 0, sample = 0;
        int x = -1, z = -1;
    };
    std::array<Compare, 6> compare;
    std::uint64_t roadCells = 0, commuterOver = 0;
    for (int x = 0; x < cellsX_; ++x)
        for (int z = 0; z < cellsZ_; ++z) {
            const NetworkInfo* info = GetNetworkInfo(1, x, z);
            if (!info || !(info->inverseCapacity > 0)) continue;
            ++roadCells;
            const std::size_t i = cell(x, z);
            const bool before = over(x, z, *info, commuters.cars[i], {});
            commuterOver += before;
            const double all = runs[0].load.cars[i][0];
            const bool allOver = over(x, z, *info, commuters.cars[i], runs[0].load.cars[i]);
            std::array<float, 3> mean{};
            for (std::size_t k = 0; k < mean.size(); ++k) mean[k] = (runs[3].load.cars[i][k] + runs[4].load.cars[i][k]) / 2;
            for (std::size_t s = 0; s < compare.size(); ++s) {
                Compare& c = compare[s];
                const std::array<float, 3>& load = s < runs.size() ? runs[s].load.cars[i] : mean;
                const double cars = load[0];
                const bool now = over(x, z, *info, commuters.cars[i], load);
                c.newOver += now && !before;
                c.otherSide += now != allOver;
                if (std::max(all, cars) >= 200) {
                    const bool near = std::fabs(cars - all) <= 0.25 * all;
                    ++c.busy, c.busyCars += all;
                    c.within += near, c.withinCars += near ? all : 0;
                    if (all >= 1000) {
                        ++c.heavy, c.heavyCars += all;
                        c.heavyWithin += near, c.heavyWithinCars += near ? all : 0;
                    }
                }
                if (std::fabs(cars - all) > c.worst) c.worst = std::fabs(cars - all), c.all = all, c.sample = cars, c.x = x, c.z = z;
            }
        }

    const auto percent = [](double part, double whole) { return whole > 0 ? 100.0 * part / whole : 0.0; };
    std::fprintf(out, "shopprobe %s city homes=%llu drivinghomes=%llu drivers=%.0f shoplots=%llu shopjobs=%llu blocks=%llu centres=%llu "
                      "centrepercent=%d centrejobs=%llu commutelimit=%g parking=%g roadcells=%llu commutercells=%.0f commuterover=%llu\n",
                 label, u(homes.size()), u(driving), drivers, u(graph.shops.size()), u(graph.shopJobs), u(graph.blocks), u(graph.centres),
                 centrePercent, u(graph.centreJobs), double(tunables_.tripScale), double(parkingMinutes_), u(roadCells), commuters.driven,
                 u(commuterOver));
    const auto compared = [&](std::size_t s, double driven) {
        const Compare& c = compare[s];
        std::fprintf(out, "shopprobe %s compare=%s total=%+.2f%% busycells=%llu within=%llu withinshare=%.1f%% otherside=%llu "
                          "othersideshare=%.3f%% worst=%.0f at=%d,%d all=%.0f sample=%.0f weightedshare=%.1f%% heavy=%llu heavywithin=%llu "
                          "heavyweightedshare=%.1f%%\n",
                     label, kNames[s], percent(driven - runs[0].load.driven, runs[0].load.driven), u(c.busy), u(c.within),
                     percent(double(c.within), double(c.busy)), u(c.otherSide), percent(double(c.otherSide), double(roadCells)),
                     c.worst, c.x, c.z, c.all, c.sample, percent(c.withinCars, c.busyCars), u(c.heavy), u(c.heavyWithin),
                     percent(c.heavyWithinCars, c.heavyCars));
    };
    for (std::size_t s = 0; s < runs.size(); ++s) {
        const Run& run = runs[s];
        const Compare& c = compare[s];
        const double n = double(std::max<std::uint64_t>(1, run.searches));
        std::fprintf(out, "shopprobe %s run=%s trips=%.0f cells=%.0f added=%.2f%% minutes=%.2f (way out only) cellsthere=%.1f cellsback=%.1f "
                          "noshophomes=%llu noshopdrivers=%.0f nocentrehomes=%llu nocentredrivers=%.0f newover=%llu newovershare=%.3f%%\n",
                     label, kNames[s], run.trips, run.load.driven, percent(run.load.driven, commuters.driven),
                     run.trips > 0 ? run.minutes / run.trips : 0.0, run.trips > 0 ? run.there / run.trips : 0.0,
                     run.trips > 0 ? run.back / run.trips : 0.0, u(run.missedHomes[0]), run.missedDrivers[0], u(run.missedHomes[1]),
                     run.missedDrivers[1], u(c.newOver), percent(double(c.newOver), double(roadCells)));
        std::fprintf(out, "shopprobe %s cost=%s searches=%llu places=%llu meanplaces=%.0f mostplaces=%llu meanmicros=%.1f "
                          "mostmicros=%.1f over500micros=%llu roundms=%.2f (searches only)",
                     label, kNames[s], u(run.searches), u(run.places), double(run.places) / n, u(run.mostPlaces), run.micros / n,
                     run.longest, u(run.slow), run.micros / 1000);
        if (s == 1) std::fprintf(out, " samplems=%.2f (8x8 alone: tiles, searches, load)", sampleMs);
        std::fputc('\n', out);
        if (s) compared(s, run.load.driven);
    }
    compared(5, (runs[3].load.driven + runs[4].load.driven) / 2);
}

CommuteNote cSC4TrafficSimulator::TallyCommuters(const std::list<cSC4TripData>& trips) const {
    CommuteNote out;
    out.made = true;
    for (const cSC4TripData& t : trips) {
        if ((t.flags & 2) || t.type > 2) continue;   // probes and freight
        // 3: a job; 1: a job, its route to be searched again; 5: none; 0 and 4: waiting for a search
        const bool inCity = unsigned(t.sourceX) < unsigned(cellsX_) && unsigned(t.sourceZ) < unsigned(cellsZ_);
        const int state = t.kind == 5 ? CommuteNote::kNoJob
                          : t.kind != 1 && t.kind != 3 ? CommuteNote::kNotSearched
                                                       : inCity ? CommuteNote::kJobInCity : CommuteNote::kJobOutside;
        out.workers[t.type][state] += t.count;
    }
    return out;
}

CommuteNote cSC4TrafficSimulator::LastCommute(ITrafficLot& lot, unsigned& wealths) const {
    const CommuteNote* note = lot.Commute(wealths);
    if (note && note->made) return *note;
    const std::list<cSC4TripData>* trips = lot.TripList(lot.TrafficSource());
    return trips ? TallyCommuters(*trips) : CommuteNote{};
}

void cSC4TrafficSimulator::NoteCommute(ITrafficLot& source, const std::list<cSC4TripData>& trips) {
    unsigned wealths = 0;
    CommuteNote* note = source.Commute(wealths);
    if (!note) return;
    const CommuteNote before = *note;
    *note = TallyCommuters(trips);
    note->round = round_;
    if (secondSearch_) {   // under 50 workers a home's trips are one group (cSC4Lot::UpdateTrafficVolume): failed whole or not
        std::uint32_t workers = 0, failed = 0;
        for (int w = 0; w < 3; ++w) {
            if (!(wealths >> w & 1)) continue;
            for (std::uint32_t count : note->workers[w]) workers += count;
            failed += note->workers[w][CommuteNote::kNoJob];
        }
        if (failed && failed == workers && workers < 50) {
            note->failedRound = before.failedRound && before.failedWealths == wealths ? before.failedRound : round_;
            note->failedWealths = wealths;
        }
    }
    if (countLower_) CountLower(source, trips, *note);
}

// realistic.countlower: after a failed search of a medium or high group of a home in the city, a second one for any lower level, there
// only. Every group is told the same places are free, as none is taken.
void cSC4TrafficSimulator::CountLower(ITrafficLot& source, const std::list<cSC4TripData>& trips, CommuteNote& note) {
    SC4RectInt32 home;
    source.OccupiedRect(home);
    if (!graph_->InCity(home.x0, home.z0)) return;
    for (const cSC4TripData& failed : trips) {
        if (failed.kind != 5 || (failed.flags & 2) || failed.type < 1 || failed.type > 2) continue;
        if (!lowerGraph_) lowerGraph_ = new LowerGraph(*this);
        cSC4PathFinder& finder = lowerGraph_->finder;
        cSC4TripData trip = failed;
        SetupTripFor(Finders{*lowerGraph_, finder, finder}, home, trip, false);
        finder.ClearAllDestinationFlags();
        finder.SetDestinationFlag(std::uint8_t((1u << trip.type) - 1u));
        if (finder.FindPath() != 1) continue;
        note.lower[trip.type] += trip.count;
        note.lowerFits[trip.type] += finder.GetTrafficArrived();
    }
}

namespace {
std::string HomeLine(std::uint32_t searched, std::uint32_t failed) {
    return searched ? "Out of work: " + std::to_string(failed) + " of " + std::to_string(searched) + " workers" : "Out of work: -";
}
}  // namespace

const cSC4TrafficSimulator::OutOfWork& cSC4TrafficSimulator::OutOfWorkShare(bool renew) {
    if (!realisticJunctions_ || (!renew && host_->SimDateNumber() / 30 == shareMonth_)) return outOfWork_;
    shareMonth_ = host_->SimDateNumber() / 30;
    outOfWork_ = {};
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    for (auto& lot : lots) {
        unsigned wealths = 0;
        const CommuteNote note = LastCommute(*lot, wealths);
        for (unsigned w = 0; w < 3; ++w) {
            std::uint32_t searched = 0, failed = 0;
            SearchedAndFailed(note, wealths & (1u << w), searched, failed);
            outOfWork_.searched[w] += searched;
            outOfWork_.failed[w] += failed;
        }
    }
    return outOfWork_;
}

bool cSC4TrafficSimulator::OutOfWorkCounts(int x, int z, std::uint32_t& searched, std::uint32_t& failed) {
    searched = failed = 0;
    ITrafficLot* lot = realisticJunctions_ ? host_->LotAt(x, z, 0) : nullptr;
    if (!lot) return false;
    unsigned wealths = 0;
    const CommuteNote note = LastCommute(*lot, wealths);
    SearchedAndFailed(note, wealths, searched, failed);
    return wealths != 0;
}

std::string cSC4TrafficSimulator::OutOfWorkLine(int x, int z) {
    std::uint32_t searched, failed;
    return OutOfWorkCounts(x, z, searched, failed) ? HomeLine(searched, failed) : std::string();
}

std::string cSC4TrafficSimulator::ParkingLine(int x, int z) {
    if (parkingMinutes_ <= 0.0f) return {};
    const float minutes = parking_.Minutes(x, z, parkingMinutes_);
    if (minutes <= 0.0f) return {};
    ITrafficLot* lot = host_->LotAt(x, z, 0);
    const cISCPropertyHolder* holder = lot ? lot->Properties() : nullptr;
    for (std::uint32_t wealth = 0; holder && wealth < 3; ++wealth)
        if (GetMaxTripCapacity(holder, wealth) > 0)
            return minutes >= parkingMinutes_ * 0.5f ? "Parking: very hard to find" : "Parking: hard to find";
    return {};
}

void cSC4TrafficSimulator::ReportOutOfWork(std::FILE* out, int year, const SC4RectInt32* homes) {
    if (!realisticJunctions_) {
        std::fprintf(out, "outofwork: off\n");
        return;
    }
    char at[64];
    std::snprintf(at, sizeof at, "year %d round %u", year, round_);
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    if (homes) {
        host_->AllLots(lots);
        for (auto& lot : lots) {
            SC4RectInt32 r;
            lot->OccupiedRect(r);
            if (r.x1 < homes->x0 || r.x0 > homes->x1 || r.z1 < homes->z0 || r.z0 > homes->z1) continue;
            unsigned wealths = 0;
            const CommuteNote note = LastCommute(*lot, wealths);
            if (!wealths) continue;
            std::uint32_t searched = 0, failed = 0;
            SearchedAndFailed(note, wealths, searched, failed);
            std::fprintf(out, "outofwork: home %s x0 %d z0 %d noted %u failed %u searched %u line %s\n", at, r.x0, r.z0, note.round, failed,
                         searched, HomeLine(searched, failed).c_str());
        }
        return;
    }

    // [0] the city's lots, [1] the neighbour connections; [..][0] the groups as they are, [..][1] the last finished searches
    std::uint64_t workers[2][2][3][CommuteNote::kStates] = {};
    std::uint64_t lower[3] = {}, lowerFits[3] = {}, places[3][2] = {}, filled[3][2] = {}, outside[3] = {};
    struct Limit { std::uint64_t failedHomes, failedWorkers, failedNoJob, spared, sparedWorkers, sparedNoJob; };
    constexpr int kPercent[3] = {10, 25, 50};
    Limit limits[3] = {};
    std::uint64_t apart = 0, apartWorkers = 0, apartNoJob = 0;
    host_->AllTrafficSources(lots);
    for (auto& lot : lots) {
        SC4RectInt32 r;
        lot->OccupiedRect(r);
        const bool city = graph_->InCity(r.x0, r.z0);
        const int zone = lot->ZoneType();
        if (city)
            if (cISCPropertyHolder* properties = lot->Properties())
                for (std::uint32_t w = 0; w < 3; ++w) places[w][zone == 0 || zone == 15] += GetMaxTripCapacitySlot(properties, w);
        const std::list<cSC4TripData>* trips = lot->TripList(lot->TrafficSource());
        if (!trips) continue;
        const CommuteNote live = TallyCommuters(*trips);
        unsigned wealths = 0;
        const CommuteNote last = LastCommute(*lot, wealths);
        for (std::size_t w = 0; w < 3; ++w)
            for (std::size_t s = 0; s < CommuteNote::kStates; ++s) {
                workers[!city][0][w][s] += live.workers[w][s];
                if (wealths >> w & 1) workers[!city][1][w][s] += last.workers[w][s];
            }
        for (const cSC4TripData& t : *trips) {   // the jobs the groups hold, by level of the job
            if ((t.flags & 2) || t.type > 2 || (t.kind != 1 && t.kind != 3)) continue;
            if (!graph_->InCity(t.sourceX, t.sourceZ)) outside[t.type] += t.count;
            else if (ITrafficLot* job = host_->LotAt(t.sourceX, t.sourceZ, 0))
                filled[t.type][job->ZoneType() == 0 || job->ZoneType() == 15] += t.count;
        }
        if (!city || !wealths) continue;
        for (std::size_t w = 0; w < 3; ++w)
            if (wealths >> w & 1) lower[w] += last.lower[w], lowerFits[w] += last.lowerFits[w];
        std::uint32_t searched = 0, failed = 0;
        SearchedAndFailed(last, wealths, searched, failed);
        // without road or job access, as the lot developer tests a home (TestTravel)
        const cISCPropertyHolder* properties = lot->Properties();
        if (!lot->HasRoadAccess() || (properties && !GetConnectedDestinationCount(properties, 0) && !GetConnectedDestinationCount(properties, 1))) {
            ++apart, apartWorkers += searched, apartNoJob += failed;
            continue;
        }
        if (!failed) continue;
        for (int k = 0; k < 3; ++k) {
            Limit& l = limits[k];
            ++l.failedHomes, l.failedWorkers += searched, l.failedNoJob += failed;
            if (std::uint64_t(failed) * 100 <= std::uint64_t(searched) * kPercent[k]) ++l.spared, l.sparedWorkers += searched, l.sparedNoJob += failed;
        }
    }
    using U = unsigned long long;
    static constexpr const char* kCounts[2][2] = {{"live", "last"}, {"commuters-live", "commuters-last"}};
    for (int from = 0; from < 2; ++from)
        for (int count = 0; count < 2; ++count)
            for (int w = 0; w < 3; ++w) {
                const std::uint64_t* n = workers[from][count][w];
                std::fprintf(out, "outofwork: %s %s wealth %d city %llu neighbour %llu nojob %llu unsearched %llu\n", kCounts[from][count], at, w + 1,
                             U(n[0]), U(n[1]), U(n[2]), U(n[3]));
            }
    const OutOfWork& share = OutOfWorkShare(true);   // the Figures panel reads these sums
    for (std::size_t w = 0; w < 3; ++w)
        std::fprintf(out, "outofwork: share %s wealth %zu searched %llu nojob %llu percent %.2f\n", at, w + 1, U(share.searched[w]),
                     U(share.failed[w]), share.searched[w] ? 100.0 * double(share.failed[w]) / double(share.searched[w]) : -1.0);
    for (int w = 0; w < 3; ++w)
        std::fprintf(out, "outofwork: places %s level %d zoned %llu filled %llu placed %llu placedfilled %llu outsidefilled %llu\n", at, w + 1,
                     U(places[w][0]), U(filled[w][0]), U(places[w][1]), U(filled[w][1]), U(outside[w]));
    for (int k = 0; k < 3; ++k)
        std::fprintf(out, "outofwork: limit %s percent %d failedhomes %llu workers %llu nojob %llu spared %llu sparedworkers %llu sparednojob %llu\n",
                     at, kPercent[k], U(limits[k].failedHomes), U(limits[k].failedWorkers), U(limits[k].failedNoJob), U(limits[k].spared),
                     U(limits[k].sparedWorkers), U(limits[k].sparedNoJob));
    std::fprintf(out, "outofwork: noaccess %s homes %llu workers %llu nojob %llu\n", at, U(apart), U(apartWorkers), U(apartNoJob));
    std::fprintf(out, "outofwork: roads %s capacity %u over2 %u percent %.2f\n", at, roadCapacity_, roadLoads_[3],
                 roadCapacity_ ? 100.0 * roadLoads_[3] / roadCapacity_ : 0.0);
    if (!countLower_) std::fprintf(out, "outofwork: lower %s off\n", at);
    else
        for (int w = 1; w < 3; ++w)
            std::fprintf(out, "outofwork: lower %s wealth %d reach %llu fits %llu\n", at, w + 1, U(lower[w]), U(lowerFits[w]));
    std::fprintf(out, "outofwork: end %s state %u\n", at, cycleState_);
}

cSC4TrafficSimulator::RouteParityResult cSC4TrafficSimulator::RouteParity(std::uint32_t limit) {
    RouteParityResult out;
    if (!host_ || !graph_) return out;
    std::vector<std::unique_ptr<ITrafficLot>> lots;
    host_->AllLots(lots);
    cSC4PathFinder finder(graph_);
    finder.AddRef();
    finder.Init();
    for (auto& lot : lots) {
        std::list<cSC4TripData>* trips = lot->TripList(lot->TrafficSource());
        if (!trips) continue;
        for (const cSC4TripData& trip : *trips) {
            if (out.compared >= limit) break;
            if (trip.type > 2 || (trip.flags & 2) || trip.kind != 3 || trip.route.empty()) continue;
            std::vector<RouteRecord> records;
            if (!ReadRoute(trip.route, records) || records.empty()) continue;
            std::uint32_t savedTypes = 0;
            for (const RouteRecord& r : records) savedTypes |= 1u << (r.type & 0x1f);
            // SetupTrip's commuter configuration, aimed at the trip's own destination (filter 3) so job capacities play no part
            SC4RectInt32 start, end{trip.sourceX, trip.sourceZ, trip.sourceX, trip.sourceZ};
            lot->OccupiedRect(start);
            if (unsigned(trip.sourceX) < unsigned(cellsX_) && unsigned(trip.sourceZ) < unsigned(cellsZ_))
                if (ITrafficLot* dest = host_->LotAt(trip.sourceX, trip.sourceZ, 0)) dest->OccupiedRect(end);
            finder.SetTripDestinationFilter(3);
            finder.SetStartRect(start);
            finder.SetEndRect(end);
            finder.ClearAllFlags();
            finder.ClearAllTravelTypeFlags();
            finder.SetStartingCostArray(nullptr);
            finder.SetMaxTripLength(tunables_.tripScale);
            finder.SetTrafficDensity(trip.count);
            finder.SetTravelTypeFlag(0x1cf, false);
            if (trip.flags & 4) {
                finder.SetTravelTypeFlag(std::uint16_t(1u << (trip.index & 0xf)), true);
            } else {
                finder.SetTravelTypeFlag(0x3, true);
                finder.SetStartingCostArray(trip.index == 0 ? tunables_.values_f04.data() : trip.index == 1 ? tunables_.values_f28.data() : tunables_.values_ee0.data());
            }
            ++out.compared;
            if (savedTypes == 1) ++out.savedWalkOnly;
            if (finder.FindPath() != 1) {
                ++out.notFound;
                continue;
            }
            std::vector<std::uint8_t> route;
            std::uint32_t types = 0;
            finder.GetCompressedRoute(route, types);
            if (types == 1) ++out.oursWalkOnly;
            if (types == savedTypes) ++out.sameTypes;
            else if (out.mismatches.size() < 40) {
                char line[256];
                std::snprintf(line, sizeof line, "lot %d,%d..%d,%d strategy %u flags %u count %u dest %d,%d: stored types %x length %.3f route %zu, ours types %x length %.3f route %zu", start.x0, start.z0, start.x1, start.z1, trip.index, trip.flags, trip.count, trip.sourceX, trip.sourceZ, savedTypes, trip.distance, trip.route.size(), types, finder.GetTripLength(), route.size());
                out.mismatches.emplace_back(line);
            }
            if (route == trip.route) ++out.sameRoute;
            out.lengthDiff += std::fabs(double(finder.GetTripLength()) - double(trip.distance));
            if (types == savedTypes) out.signedDiffSame += double(finder.GetTripLength()) - double(trip.distance);
        }
    }
    return out;
}

void cSC4TrafficSimulator::ReduceTransitSwitches() {
    for (auto& [id, sw] : transitSwitches_) sw.traffic = tunables_.value_bd4 * sw.traffic;
}

void cSC4TrafficSimulator::DumpEdgeDensities() {
    for (auto& [key, record] : edgeDensities_) {
        record.last = record.current;
        std::uint32_t sum = 0;
        for (std::uint16_t v : record.current) sum += v;
        record.density = std::uint16_t(std::min<std::uint32_t>(0xffff, sum));
    }
}

// State 6 (Windows 0x007110b0): the edge densities' working counts are cleared on every cell that holds a network piece
// or a transit switch, one cell per turn of the scanning iterator (the time is tested after a cell that had work), and at
// the walk's end on every ferry terminal's arrival cell.
bool cSC4TrafficSimulator::ReduceEdgeDensities(const cSC4LimitTimer& timer) {
    static LimitCheckSite site;
    cSC4LimitCheck check(timer, site);
    const auto clear = [this](int cx, int cz) {
        for (int t = 0; t < 9; ++t)
            for (bool evening : {false, true}) {
                const auto it = edgeDensities_.find(EdgeDensityKey(cx, cz, t, evening));
                if (it != edgeDensities_.end()) it->second.current.fill(0);
            }
    };
    int x = 0, z = 0;
    while (NextScanCell(x, z)) {
        if (grid_[std::size_t(x)][std::size_t(z)].empty() && SwitchIdAt(x, z) == 0) continue;
        clear(x, z);
        if (check.Expired()) return false;
    }
    for (const FerryTerminal& terminal : ferryTerminals_) clear(terminal.arrivalX, terminal.arrivalZ);
    return true;
}

// §4.12
void cSC4TrafficSimulator::FinalCalculations() {
    transitIncome_ = float(incomeAcc_);
    tollIncome_ = float(feeAcc_);
    avgCarCommute_ = carLenCount_ ? carLenSum_ / float(carLenCount_) : 0.0f;   // the original divides by zero (NaN)
    freightByte_ = freightCount_ ? FreightByte(freightLenSum_ / float(freightCount_), tunables_) : 0;
}

// §4.12: funding -> potholes, strikes, history.
void cSC4TrafficSimulator::DoMonthlySimulation() {
    if (!initialized_) return;
    SC4Percentage roads, transit;
    roads.value = host_->RoadFundingFraction();
    transit.value = host_->MassTransitFundingFraction();
    ApplyRoadFunding(roads);
    ApplyMassTransitFunding(transit);
    UpdateStrikes();
    CheckForAccident();
    statsRoadFunding_ = host_->RoadFundingFraction();          // the departments' funding again (i386 0x0005f5d2)
    statsMassTransitFunding_ = host_->MassTransitFundingFraction();
    host_->RecordHistory(0xea5ba01d, std::uint32_t(std::int64_t(statsPublished_[0].average * 100.0f)));
    host_->RecordHistory(0x8a5d4116, std::uint32_t(std::int64_t(avgCarCommute_ * 25.0f)));
    for (std::uint32_t i = 0; i < 9; ++i) host_->RecordHistory(0xabb8faac + i, typeCountsPublished_[i]);
    host_->RecordHistory(0xec0bdbf8, ferryRiderTotal_);   // Windows 0x00718ac0: +0x43c, the ferry riders of the last pass
}

// ---- routes (§4.3, §4.5) --------------------------------------------------------------------------------------------------

bool cSC4TrafficSimulator::ConfirmRoute(const std::vector<std::uint8_t>& route) const {
    std::vector<RouteRecord> records;
    if (!ReadRoute(route, records) || records.empty()) return false;
    const bool strike = strikeState_ == kStrikeOn;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const RouteRecord& r = records[i];
        if (!(unsigned(r.x) < unsigned(cellsX_) && unsigned(r.z) < unsigned(cellsZ_)) || r.exit < 0) continue;
        if (r.type > 8 || r.nextType > 8) return false;
        const TrafficCellConnections& cell = CellConnections(r.x, r.z);
        if (i == 0) {
            if (r.type == r.nextType) {
                bool any = false;
                for (int e = 0; e < 4; ++e) any = any || ((cell.masks[std::size_t(r.type)] >> (r.exit + 4 * e)) & 1);
                if (!any) return false;
            } else if (((cell.switches[std::size_t(r.type)] >> (4 * r.exit)) & 0xf) != std::uint16_t(r.nextType)) {
                return false;
            }
            continue;
        }
        if (r.type == r.nextType) {
            if (r.entry >= 0 && ((cell.masks[std::size_t(r.type)] >> (r.exit + 4 * r.entry)) & 1)) continue;
            if (cell.wormhole & 2) continue;
            if ((cell.wormhole & 4) && !strike) continue;
            return false;
        }
        if (strike) return false;
        if (((cell.switches[std::size_t(r.type)] >> (4 * r.exit)) & 0xf) != std::uint16_t(r.nextType)) return false;
    }
    return true;
}

void cSC4TrafficSimulator::ApplyRoute(const std::vector<std::uint8_t>& route, std::uint32_t count, const SC4RectInt32& sourceRect, int destX,
                                      int destZ, int mode, std::uint8_t type, HomeGraph* own) {
    std::vector<RouteRecord> records;
    if (!ReadRoute(route, records) || records.empty()) return;
    const float n = float(count);
    const float nCar = (own ? batchCarpool_ : host_->OrdinanceOn(kOrdinanceCarpool)) ? float(std::ceil(double(n * 0.8f))) : n;
    SC4RectInt32 r = sourceRect;
    if (mode == 1) {
        r = {destX, destZ, destX, destZ};
        cISCPropertyHolder* holder = nullptr;
        if (own) own->LotAtCell(destX, destZ, r, holder);
        else if (unsigned(destX) < unsigned(cellsX_) && unsigned(destZ) < unsigned(cellsZ_))
            if (ITrafficLot* lot = host_->LotAt(destX, destZ, 0)) lot->OccupiedRect(r);
    }
    float income = 0;
    float fees = 0;                 // what the switches on the route charge (toll booths)
    auto inCity = [&](int x, int z) { return unsigned(x) < unsigned(cellsX_) && unsigned(z) < unsigned(cellsZ_); };
    // the original compares the bytes; a city over 256 cells compares 16 bits
    auto sameCell = [](int linkX, int linkZ, int x, int z) {
        if (WideCells()) return std::uint16_t(linkX) == std::uint16_t(x) && std::uint16_t(linkZ) == std::uint16_t(z);
        return std::uint8_t(linkX) == std::uint8_t(x) && std::uint8_t(linkZ) == std::uint8_t(z);
    };
    auto countCrossing = [&](std::uint16_t& outbound, std::uint16_t& back, std::uint32_t qi) {   // u16 counters wrap
        if (mode != 1) outbound = std::uint16_t(outbound + qi);
        if (mode != 0) back = std::uint16_t(back + qi);
    };
    // TS16: a crossing from a neighbour city (the departure cell is not on the route): the first cell is beside the start rect along
    // exactly one axis, is a terminal's arrival cell, and the terminal has a neighbour link from the rect's corner
    if (!own) {
        const RouteRecord& first = records[0];
        const bool besideX = first.x == r.x0 - 1 || first.x == r.x1 + 1, besideZ = first.z == r.z0 - 1 || first.z == r.z1 + 1;
        if (besideX != besideZ && inCity(first.x, first.z) && first.type <= 8)
            if (FerryTerminal* t = FerryByArrival(first.x, first.z))
                for (FerryNeighborLink& link : t->neighborLinks)
                    if (sameCell(link.x, link.z, r.x0, r.z0) || sameCell(link.innerX, link.innerZ, r.x0, r.z0)) {
                        const float q = first.type == 1 ? nCar : n;
                        countCrossing(link.currentA, link.currentB, RoundHalfEven(q));
                        income = q * tunables_.value_f70;   // a store, as the original (income is still 0)
                        break;
                    }
    }
    std::uint32_t lastSwitch = 0;   // traffic-simulator.md §4.5 step 2: a switch counts once each time the route comes onto it
    int lastType = records.back().type;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const RouteRecord& rec = records[i];
        const int t = rec.type;
        if (t > 8) continue;
        const float q = t == 1 ? nCar : n;
        const std::uint32_t qi = RoundHalfEven(q);
        if (unsigned(rec.x) < unsigned(cellsX_) && unsigned(rec.z) < unsigned(cellsZ_)) {
            int e = rec.entry, o = rec.exit;
            if (i == 0) e = FirstEntry(rec, r);
            // 1. volume
            if (const NetworkInfo* info = GetNetworkInfo(kNetworkOfType[t], rec.x, rec.z); info && tunables_.travelTypeEnabled[std::size_t(t)]) {
                float& vol = own ? own->Cars(kNetworkOfType[t], rec.x, rec.z)
                                 : volume_[std::size_t(kNetworkOfType[t])]->GetGridData()[std::size_t(rec.x)][std::size_t(rec.z)];
                const float load = t == kTruckTravelType ? q * truckWeight_ : q;
                vol += load;
                if (mode == 2) vol += load;
                const auto bridge = info->highway == HighwayCell::Bridge ? bridges_.find(CellKey(rec.x, rec.z)) : bridges_.end();
                if (bridge != bridges_.end())   // port: its level too (a route with no known side here: both)
                    for (int a = 0; a < 2; ++a) {
                        if (e >= 0 && a != (e & 1)) continue;
                        float& level = own ? own->Cars(PathGraph::kLevelSums + a, rec.x, rec.z) : bridge->second[std::size_t(a)].volume;
                        level += mode == 2 ? load + load : load;
                    }
            }
            // 2. transit switch: its load and fee, unless the route passes under it by subway
            if (const std::uint32_t id = SwitchIdAt(rec.x, rec.z); id != lastSwitch) {
                const int nextType = i + 1 < records.size() ? records[i + 1].type : t;
                if (id != 0 && !(t == 6 && nextType == 6) && own) {
                    own->Load(id) += q;
                } else if (id != 0 && !(t == 6 && nextType == 6)) {
                    TransitSwitch& sw = transitSwitches_[id];
                    sw.traffic += q;
                    fees += q * sw.toll;
                }
                lastSwitch = id;
            }
            // 3. edge density
            const bool last = i + 1 == records.size();
            if (last) {
                if (mode == 1) {
                    const SC4RectInt32& s = sourceRect;
                    o = rec.x < s.x0 ? 2 : rec.x > s.x1 ? 0 : rec.z < s.z0 ? 3 : 1;
                } else {
                    const int dx = std::int16_t(destX - rec.x), dz = std::int16_t(destZ - rec.z);
                    o = -1;
                    if (std::abs(dx) + std::abs(dz) == 1) o = dx == -1 ? 0 : dz == -1 ? 1 : dx == 1 ? 2 : 3;
                }
            }
            if (e >= 0 && o >= 0 && !own) {
                auto add = [&](bool evening, int index) {
                    std::uint16_t& v = EdgeDensityEntry(rec.x, rec.z, t, evening).current[std::size_t(index)];
                    v = std::uint16_t(std::min<std::uint32_t>(0xffff, v + qi));
                };
                add(mode == 1, 4 * e + o);
                if (mode == 2) add(true, 4 * o + e);
            } else if (!last && (e < 0 || o < 0)) {
                return;   // quirk: an undefined side mid-route ends ApplyRoute (income lost)
            }
            // 4. ferry legs: a departure cell whose next record is a jump (TS16)
            if (!last && records[i + 1].jumped && !own)
                if (FerryTerminal* t = FerryByDeparture(rec.x, rec.z)) {
                    t->ridersCurrent = std::uint16_t(t->ridersCurrent + qi);
                    if (mode == 2) t->ridersCurrent = std::uint16_t(t->ridersCurrent + qi);
                    income = income + q * tunables_.value_f70;
                    const RouteRecord& next = records[i + 1];
                    if (FerryTerminal* t2 = inCity(next.x, next.z) ? FerryByArrival(next.x, next.z) : nullptr) {
                        auto findLink = [](FerryTerminal& from, std::uint32_t key) -> FerryTerminalLink* {
                            for (FerryTerminalLink& l : from.links) if (l.key == key) return &l;
                            return nullptr;
                        };
                        FerryTerminalLink* link = findLink(*t, t2->DepartureKey());
                        if (link && mode == 1) link->currentB = std::uint16_t(link->currentB + qi);
                        if (link && mode != 1) link->currentA = std::uint16_t(link->currentA + qi);
                        if (mode == 2)   // the reverse crossing, looked up even when the outbound link is missing
                            if (FerryTerminalLink* back = findLink(*t2, t->DepartureKey())) back->currentB = std::uint16_t(back->currentB + qi);
                    } else {
                        for (FerryNeighborLink& link : t->neighborLinks)
                            if (sameCell(link.x, link.z, next.x, next.z) || sameCell(link.innerX, link.innerZ, next.x, next.z)) {
                                countCrossing(link.currentA, link.currentB, qi);
                                break;
                            }
                    }
                }
        }
        // 5. income
        income += q * tunables_.values_dfc[std::size_t(t)];
    }
    if (own) {
        if (mode != 1) own->TakeJobs(count, destX, destZ, lastType, type);
        return;
    }
    if (mode != 1) ApplyTrafficToDestination(count, destX, destZ, std::uint8_t(lastType), type);
    incomeAcc_ = double(float(incomeAcc_ + double(income)));
    feeAcc_ = double(float(feeAcc_ + double(fees)));
}

}  // namespace sc4
