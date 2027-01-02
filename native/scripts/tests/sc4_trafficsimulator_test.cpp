#include <algorithm>
#include <set>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <tuple>
#include <unistd.h>
#include "app/BuiltinModList.h"
#include "gz/cIGZPersistDBSerialRecord.h"
#include "jobs/ParallelRunner.h"
#include "rz/cRZString.h"
#include "sc4/DBSegment.h"
#include "sc4/cSC4SimGrid.h"

#include "sc4/Lot.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/PathFinder.h"
#include "sc4/PathInfo.h"
#include "sc4/SCProperty.h"
#include "sc4/NetworkTool.h"
#include "sc4/ResourceAsFile.h"
#include "sc4/TrafficNetworkMap.h"
#include "sc4/TrafficSimulator.h"
#include "sc4/WaterPathFinder.h"
#include "LotHost.h"
#include "rz/cRZMessage2Standard.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

class cIGZPersistResourceManager;
namespace SL {
cIGZPersistResourceManager* spRM = nullptr;   // the road tool's: nothing is read here
}
namespace sc4 {
bool SC4GetResourceAsFile(const cGZPersistResourceKey&, cIGZFile**, bool) { return false; }
}

using namespace sc4;

namespace {

// One cISC4Lot as the traffic simulator sees it: the property holder that carries the trip capacities and the
// occupied rectangle.
struct FakeLot : ITrafficLot {
    cSCPropertyHolder props;
    SC4RectInt32 rect{};
    std::list<cSC4TripData> trips;
    int refreshes = 0;
    sc4::cISCPropertyHolder* Properties() override { return &props; }
    void OccupiedRect(SC4RectInt32& out) override { out = rect; }
    void* TrafficSource() override { return this; }
    cSC4Lot* real = nullptr;   // a real lot's trips, refresh and note instead of the ones here
    std::list<cSC4TripData>* TripList(void*) override { return real ? &real->GetTripDataList() : &trips; }
    void* building = nullptr;
    void* Building() override { return building; }
    void RefreshTrafficSource(void*) override { ++refreshes; if (real) real->UpdateTrafficVolume(); }
    bool road = false;
    bool HasRoadAccess() override { return road; }
    bool livable = true;
    bool Livable() override { return livable; }
    std::map<std::uint32_t, std::uint16_t> people;   // occupants by developer type
    void Populations(std::vector<std::map<std::uint32_t, std::uint16_t>>& out) override { out = {people}; }
    sc4::CommuteNote commute;
    unsigned wealths = 0;   // of its residents
    sc4::CommuteNote* Commute(unsigned& out) override { out = wealths; return real ? &real->Commute() : &commute; }
};

// One cISC4NeighborConnection.
struct FakeConnection {
    cSCPropertyHolder props;
    void* city = nullptr;
    int x = 0, z = 0;
};

// One cISC4RegionalCity.
struct FakeCity {
    bool established = true;
    int regionX = 0, regionZ = 0;
    std::map<std::uint32_t, int> populations;
};

// cISC4PathFinder: records what SetupTrip configures.
struct FakePathFinder : cISC4PathFinder {
    struct Call {
        std::string name;
        float f = 0.0f;
        std::uint32_t u = 0;
        const void* p = nullptr;
        SC4RectInt32 rect{};
        bool b = false;
    };
    std::vector<Call> calls;
    void Add(std::string name) { calls.push_back({std::move(name)}); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 0; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    void SetFlag(std::uint32_t flag) override { Call c; c.name = "SetFlag"; c.u = flag; calls.push_back(c); }
    void ClearFlag(std::uint32_t) override {}
    void ClearAllFlags() override { Add("ClearAllFlags"); }
    void SetRouteInfo(std::deque<RouteData>*) override {}
    void SetTripDestinationFilter(int filter) override {
        Call c; c.name = "SetTripDestinationFilter"; c.u = std::uint32_t(filter); calls.push_back(c);
    }
    void SetDestinationFlag(std::uint8_t flag) override { Call c; c.name = "SetDestinationFlag"; c.u = flag; calls.push_back(c); }
    void ClearDestinationFlag(std::uint8_t) override {}
    void ClearAllDestinationFlags() override { Add("ClearAllDestinationFlags"); }
    void SetTravelTypeFlag(std::uint16_t flag, bool alsoStart) override {
        Call c; c.name = "SetTravelTypeFlag"; c.u = flag; c.b = alsoStart; calls.push_back(c);
    }
    void ClearTravelTypeFlag(std::uint16_t) override {}
    void ClearAllTravelTypeFlags() override { Add("ClearAllTravelTypeFlags"); }
    void SetStartingCostArray(float* costs) override { Call c; c.name = "SetStartingCostArray"; c.p = costs; calls.push_back(c); }
    void SetMaxTripLength(float length) override { Call c; c.name = "SetMaxTripLength"; c.f = length; calls.push_back(c); }
    void SetTrafficDensity(std::uint32_t density) override { Call c; c.name = "SetTrafficDensity"; c.u = density; calls.push_back(c); }
    void SetStartRect(SC4RectInt32 rect) override { Call c; c.name = "SetStartRect"; c.rect = rect; calls.push_back(c); }
    void SetEndRect(SC4RectInt32 rect) override { Call c; c.name = "SetEndRect"; c.rect = rect; calls.push_back(c); }
    void SetMaxWorkTime(std::uint32_t milliseconds) override { Call c; c.name = "SetMaxWorkTime"; c.u = milliseconds; calls.push_back(c); }
    void Reset() override {}
    std::uint32_t GetTrafficArrived() override { return 0; }
    float GetTripLength() override { return 0.0f; }
    float GetTripLengthScaledForDisplay() override { return 0.0f; }
    void GetEndCell(int& x, int& z) const override { x = 0; z = 0; }
    std::uint8_t GetLastTravelType() const override { return 0; }
    int FindPath() override { return 0; }
    bool WasTripReversible() override { return true; }
    void GetCompressedRoute(std::vector<std::uint8_t>& out, std::uint32_t& types) override { out.clear(); types = 0; }
};

const FakePathFinder::Call* FindCall(const FakePathFinder& pf, const char* name) {
    for (const FakePathFinder::Call& c : pf.calls)
        if (c.name == name) return &c;
    return nullptr;
}

struct Host : ITrafficHost {
    // the station budget items a lot's building answers for (purpose -> cost) and what the simulator did with them
    std::map<std::uint32_t, std::int64_t> budgetItems;
    std::vector<std::pair<char, std::uint32_t>> budgetCalls;
    bool AddLotBudgetItem(ITrafficLot*, std::uint32_t purpose, bool& added, std::int64_t& cost) override {
        auto it = budgetItems.find(purpose);
        added = it != budgetItems.end();
        cost = added ? it->second : 0;
        if (added) budgetCalls.push_back({'+', purpose});
        return added;
    }
    bool RemoveLotBudgetItem(ITrafficLot*, std::uint32_t purpose, std::int64_t& cost) override {
        auto it = budgetItems.find(purpose);
        cost = it != budgetItems.end() ? it->second : 0;
        if (it != budgetItems.end()) budgetCalls.push_back({'-', purpose});
        return it != budgetItems.end();
    }
    // a lot state message: the lot it carries and the lot the city has there
    ITrafficLot* messageLot = nullptr;
    ITrafficLot* cityLot = nullptr;
    ITrafficLot* LotFromMessage(cIGZUnknown*, bool copy) override { return copy ? messageLot : cityLot; }
    std::map<std::uint32_t, std::uint32_t> history;
    void RecordHistory(std::uint32_t id, std::uint32_t value) override { history[id] = value; }
    int cellsX = 0, cellsZ = 0;
    void CityCellCount(int& x, int& z) override { x = cellsX; z = cellsZ; }
    std::uint32_t growthScale = 1;   // the hugegrowth mod's k
    std::uint32_t GrowthScale() override { return growthScale; }
    bool batches = false;   // the routebatches mod
    bool RouteBatches() override { return batches; }
    bool countLower = false;   // the setting realistic.countlower
    bool CountLowerJobs() override { return countLower; }
    bool secondSearch = false;   // the setting realistic.secondsearch
    bool SecondSearch() override { return secondSearch; }
    float parking = 0;   // the setting realistic.parking
    float ParkingMinutes() override { return parking; }
    float truckWeight = 2.0f;
    float TruckWeight() override { return truckWeight; }
    float shoppers = 0;   // the setting realistic.shoppers
    float Shoppers() override { return shoppers; }
    int shopGroups = 0;   // realistic.shopgroups
    int ShopGroups() override { return shopGroups; }
    bool carpool = false;
    bool OrdinanceOn(std::uint32_t id) override { return carpool && id == 0xa2bf1ddc; }
    int budgetDay = 0;
    int DayOfMonth() override { return budgetDay; }
    std::int64_t tollIncome = 0;
    void SetBudgetIncome(bool massTransit, int line, std::int64_t amount) override {
        if (!massTransit && line == 5) tollIncome = amount;
    }
    std::uint32_t simDate = 0;
    std::uint32_t SimDateNumber() override { return simDate; }
    std::map<std::uint32_t, int> messages;
    std::vector<std::array<int, 3>> potholes;
    std::map<int, int> road, transit;
    float funding = 1.0f;
    bool rightHand = true;
    std::map<std::uint32_t, short> grids;
    // CheckForAccident
    float visible[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    std::set<std::pair<int, int>> pieces;
    std::vector<std::array<std::uint32_t, 4>> accidents;   // x, z, type, ms
    std::vector<std::pair<int, int>> accidentMessages;
    bool VisibleTerrainRect(float out[4]) override { for (int i = 0; i < 4; ++i) out[i] = visible[i]; return true; }
    bool CreateAccidentAtCell(int x, int z, int type, std::uint32_t ms) override {
        if (!pieces.count({x, z})) return false;
        accidents.push_back({std::uint32_t(x), std::uint32_t(z), std::uint32_t(type), ms});
        return true;
    }
    void PostAccidentMessage(int x, int z) override { accidentMessages.emplace_back(x, z); }
    std::vector<std::vector<std::int32_t>> ordinances;
    bool realistic = false;   // the mod "realistic"
    bool RealisticJunctions() override { return realistic; }
    std::map<std::pair<int, int>, cSC4NetworkOccupant*> network;   // by cell
    void NetworkOccupantsInRect(int x0, int z0, int x1, int z1, std::vector<cSC4NetworkOccupant*>& out) override {
        for (const auto& [cell, piece] : network)
            if (cell.first >= x0 && cell.first <= x1 && cell.second >= z0 && cell.second <= z1) piece->AddRef(), out.push_back(piece);
    }

    // lots by cell, separately per lot-manager filter
    std::map<std::pair<int, int>, FakeLot*> lots[2];
    // neighbour connections: FindConnection keyed by (type, x, z)
    std::map<std::tuple<int, int, int>, FakeConnection*> connections;
    std::map<void*, FakeConnection*> otherSide;
    std::vector<void*> allConnections;
    std::vector<void*> connectedCities;
    std::map<void*, FakeCity*> cities;
    std::map<std::uint32_t, int> demandTotals;
    SC4RectInt32 sourceRect{};
    // GetTransitSwitchQueryData: the switch grid, the switch/lot property holders and the budget
    cSCPropertyHolder switchHolder, lotHolder;
    bool lotHasBuilding = true, itemOk = true, departmentOk = true;
    std::uint32_t itemDepartment = 4, lastPurpose = 0, lastDepartment = 0;
    std::int64_t itemCost = 0;
    float departmentFraction = 1.0f;
    const sc4::cISCPropertyHolder* lastHolder = nullptr;
    sc4::cISCPropertyHolder* TransitSwitchProperties(void*) override { return &switchHolder; }
    sc4::cISCPropertyHolder* LotBuildingProperties(ITrafficLot*) override { return lotHasBuilding ? &lotHolder : nullptr; }
    cIGZUnknown* BuildingObject(void* building) override { return static_cast<cIGZUnknown*>(building); }
    // a subway entrance occupant on the lot (FirstOccupantCellOfType)
    bool entrance = false;
    int entranceX = 0, entranceZ = 0;
    std::uint32_t entranceType = 0;
    bool FirstOccupantCellOfType(const SC4RectInt32&, std::uint32_t type, int& x, int& z) override {
        entranceType = type;
        if (!entrance) return false;
        x = entranceX;
        z = entranceZ;
        return true;
    }
    bool BudgetItemForPurpose(sc4::cISCPropertyHolder* holder, std::uint32_t purpose, std::uint32_t& department, std::int64_t& cost) override {
        lastHolder = holder; lastPurpose = purpose; department = itemDepartment; cost = itemCost; return itemOk;
    }
    bool DepartmentFundingFraction(std::uint32_t department, float& fraction) override { lastDepartment = department; fraction = departmentFraction; return departmentOk; }

    void PostMessage(std::uint32_t m) override { ++messages[m]; }
    void PostPotholeMessage(int x, int z, bool on) override { potholes.push_back({x, z, on}); }
    void SetRoadBudgetExpense(int line, int amount) override { road[line] = amount; }
    int departmentCalls = 0;
    float roadsCap = 0.0f, transitCap = 0.0f;
    void EnsureDepartments(float roads, float transit) override { ++departmentCalls; roadsCap = roads; transitCap = transit; }
    void SetMassTransitBudgetExpense(int line, int amount) override { transit[line] = amount; }
    float MassTransitFundingFraction() override { return funding; }
    float CityCellSize() override { return 16.0f; }
    bool IsRightHandTraffic() override { return rightHand; }
    short DemandGridValue(std::uint32_t id, int, int) override { auto it = grids.find(id); return it == grids.end() ? 0 : it->second; }
    void ActiveOrdinanceStrategyAdjustments(std::vector<std::vector<std::int32_t>>& out) override { out = ordinances; }
    ITrafficLot* LotAt(int x, int z, int filter) override {
        auto it = lots[filter != 0 ? 1 : 0].find({x, z});
        return it == lots[filter != 0 ? 1 : 0].end() ? nullptr : it->second;
    }
    void* NeighborFindConnection(int connectionType, int x, int z) override {
        auto it = connections.find({connectionType, x, z});
        return it == connections.end() ? nullptr : it->second;
    }
    void* NeighborFindConnectionOnOtherSide(void* connection) override {
        auto it = otherSide.find(connection);
        return it == otherSide.end() ? nullptr : it->second;
    }
    void NeighborGetAllConnections(std::vector<void*>& out) override { out = allConnections; }
    void NeighborGetConnectedCities(std::vector<void*>& out) override { out = connectedCities; }
    sc4::cISCPropertyHolder* NeighborConnectionProperties(void* connection) override {
        return connection ? &static_cast<FakeConnection*>(connection)->props : nullptr;
    }
    void NeighborConnectionCell(void* connection, int& x, int& z) override {
        x = static_cast<FakeConnection*>(connection)->x;
        z = static_cast<FakeConnection*>(connection)->z;
    }
    void* NeighborConnectionCity(void* connection) override { return static_cast<FakeConnection*>(connection)->city; }
    bool NeighborCityEstablished(void* city) override { return static_cast<FakeCity*>(city)->established; }
    void NeighborCityRegionCell(void* city, int& x, int& z) override {
        x = static_cast<FakeCity*>(city)->regionX;
        z = static_cast<FakeCity*>(city)->regionZ;
    }
    int NeighborCityExtrapolatedPopulation(void* city, std::uint32_t purpose) override {
        auto it = static_cast<FakeCity*>(city)->populations.find(purpose);
        return it == static_cast<FakeCity*>(city)->populations.end() ? 0 : it->second;
    }
    int RegionDemandTotal(std::uint32_t gridId) override {
        auto it = demandTotals.find(gridId);
        return it == demandTotals.end() ? 0 : it->second;
    }
    SC4RectInt32 TrafficSourceStartRect(void*) override { return sourceRect; }
    // AllLots: owned views of the lots in `listed` (the city's lot list)
    struct LotView : ITrafficLot {
        FakeLot* lot;
        explicit LotView(FakeLot* l) : lot(l) {}
        sc4::cISCPropertyHolder* Properties() override { return lot->Properties(); }
        void OccupiedRect(SC4RectInt32& out) override { lot->OccupiedRect(out); }
        void* TrafficSource() override { return lot->TrafficSource(); }
        void* Building() override { return lot->Building(); }
        std::list<cSC4TripData>* TripList(void* s) override { return lot->TripList(s); }
        void RefreshTrafficSource(void* s) override { lot->RefreshTrafficSource(s); }
        bool IsSameLot(ITrafficLot* other) override { return other == lot; }
        bool HasRoadAccess() override { return lot->road; }
        bool Livable() override { return lot->Livable(); }
        void Populations(std::vector<std::map<std::uint32_t, std::uint16_t>>& out) override { lot->Populations(out); }
        sc4::CommuteNote* Commute(unsigned& out) override { return lot->Commute(out); }
    };
    // ferries: marker props by cell, water cells, the type-9 neighbour connection cells, the water path finder's host
    std::vector<PropCell> props;
    std::set<std::pair<int, int>> water;
    std::vector<std::pair<int, int>> waterConnections;
    IWaterPathFinderHost* waterHost = nullptr;
    int ferryDone = 0;
    void PropsInRect(const SC4RectInt32& r, std::vector<PropCell>& out) override {
        out.clear();
        for (const PropCell& p : props) if (r.x0 <= p.x && p.x <= r.x1 && r.z0 <= p.z && p.z <= r.z1) out.push_back(p);
    }
    bool CellHasWater(int x, int z) override { return water.count({x, z}) != 0; }
    void NeighborConnectionCellsOfType(int type, std::vector<std::pair<int, int>>& out) override { out.clear(); if (type == 9) out = waterConnections; }
    IWaterPathFinderHost* WaterPathFinderHost() override { return waterHost; }
    void PostFerryRoutesDone() override { ++ferryDone; }
    std::vector<FakeLot*> listed;
    std::vector<FakeLot*> places;   // lots that are not homes: in AllLots, but no traffic source
    void AllLots(std::vector<std::unique_ptr<ITrafficLot>>& out) override {
        AllTrafficSources(out);
        for (FakeLot* l : places) out.push_back(std::make_unique<LotView>(l));
    }
    void AllTrafficSources(std::vector<std::unique_ptr<ITrafficLot>>& out) override {
        out.clear();
        for (FakeLot* l : listed) out.push_back(std::make_unique<LotView>(l));
    }
};

// The water of the ferry tests: an 8 x 8 city, land x 0..3, water x 4..7 (one body, 10 m deep).
struct FerryWater8 final : IWaterPathFinderHost {
    void CityCellCount(int& x, int& z) override { x = z = 8; }
    bool IsNavigable(int x, int) override { return x >= 4; }
    float WaterDepthForCell(int x, int) override { return x >= 4 ? 10.0f : 0.0f; }
    std::uint16_t BodyOfWater(int x, int) override { return x >= 4 ? 1 : 0; }
    bool CellHasWater(int x, int) override { return x >= 4; }
    bool OccupantCells(void*, int&, int&, int&, int&) override { return false; }
    void AddNotification(cIGZMessageTarget2*, std::uint32_t) override {}
    void RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override {}
};

// Two passenger terminals on the lake of FerryWater8 and a neighbour's water connection at (8, 3):
// A: lot (1,0)-(3,1), departure (1,0), arrival (2,0), water marker (3,0) -> water cell (4,0);
// B: lot (1,6)-(3,7), departure (1,7), arrival (2,7), water marker (3,7) -> water cell (4,7).
void SetUpFerries(Host& h, FerryWater8& water, cSC4TrafficSimulator& sim, FakeLot& lotA, FakeLot& lotB) {
    h.waterHost = &water;
    for (int x = 4; x < 8; ++x) for (int z = 0; z < 8; ++z) h.water.insert({x, z});
    h.waterConnections = {{8, 3}};
    cSCPropertyHelp::SetPropertyValue(&h.lotHolder, 0x0bd86fd3, std::uint8_t(0));
    h.props = {{0x2c520000, 1, 0}, {0x2c530000, 2, 0}, {0x2c540000, 3, 0}, {0x2c520000, 1, 7}, {0x2c530000, 2, 7}, {0x2c540000, 3, 7}};
    lotA.rect = {1, 0, 3, 1};
    lotB.rect = {1, 6, 3, 7};
}

// A traffic record written by `write` into a city file and read from it by `read`; the record's bytes
std::vector<std::uint8_t> ThroughFile(const std::function<bool(sc4::cISC4DBSegmentOStream&)>& write,
                                      const std::function<bool(sc4::cISC4DBSegmentIStream&)>& read = {}) {
    struct Factory final : sc4::ISerializableFactory {
        cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
            cIGZSerializable* out = nullptr;
            if (classId == 0x49b9e602) out = static_cast<cIGZSerializable*>(new sc4::cSC4SimGrid<std::uint8_t>());
            else if (classId == 0x49b9e60a) out = static_cast<cIGZSerializable*>(new sc4::cSC4SimGrid<float>());
            else if (classId == 0x49b9e606) out = static_cast<cIGZSerializable*>(new sc4::cSC4SimGrid<std::uint32_t>());
            if (out) out->AddRef();
            return out;
        }
    } factory;
    sc4::SetSerializableFactory(&factory);
    const cGZPersistResourceKey key{0x6990c1aa, 0x60606060, 1};
    const std::string path = "/tmp/sc4_traffic_" + std::to_string(getpid()) + ".sc4";
    std::vector<std::uint8_t> bytes;
    for (const bool writing : {true, false}) {
        auto* seg = new sc4::cSC4DBSegment();
        seg->AddRef();
        seg->Init();
        seg->SetPath(cRZString(path.c_str()));
        CHECK(writing ? seg->Open(false, true) : seg->Open(true, false));
        if (writing) {
            sc4::cISC4DBSegmentOStream* os = nullptr;
            CHECK(seg->OpenOStream(key, &os, true) && write(*os) && seg->CloseOStream(os));
            os->Release();
        } else seg->LoadClassObjects(0x41);   // false for a record without any
        for (int pass = writing ? 2 : 0; pass < (read ? 2 : 1); ++pass) {
            sc4::cISC4DBSegmentIStream* is = nullptr;
            CHECK(seg->OpenIStream(key, &is));
            bytes.resize(is->GetRecord()->GetSize());
            if (pass == 1) CHECK(read(*is));
            else for (std::uint8_t& b : bytes) is->GetUint8(b);
            CHECK(!is->GetError() && is->GetRecord()->GetPosition() == is->GetRecord()->GetSize());
            seg->CloseIStream(is);
            is->Release();
        }
        seg->Close();
        seg->Release();
    }
    unlink(path.c_str());
    sc4::SetSerializableFactory(nullptr);
    return bytes;
}

// A 40 x 40 city for the route searches: streets on every fourth row and column (every other row one way), a toll booth, a road to the
// neighbour, and homes with more commuters than there are jobs, so that a group is often split over several places of work.
struct RouteCity final : sc4::ISimGridCity {
    static constexpr int kSize = 40;
    int cells_ = kSize;
    std::int32_t CitySizeXInCells() const override { return cells_; }
    std::int32_t CitySizeZInCells() const override { return cells_; }
    float CellSizeXMeters() const override { return 16.0f; }
    float CellSizeZMeters() const override { return 16.0f; }

    Host host;
    cRZRandom random{1};
    std::list<FakeLot> lots;   // every lot; host.listed holds the homes
    cSC4TrafficSimulator sim{&host, &random};

    FakeLot& AddLot(int x, int z) {
        lots.emplace_back();
        lots.back().rect = {x, z, x, z};
        host.lots[0][{x, z}] = &lots.back();
        return lots.back();
    }
    FakeLot& AddHome(int x, int z, std::uint32_t people, std::uint8_t type = 0, std::uint8_t strategy = 1) {
        const auto at = host.lots[0].find({x, z});
        FakeLot& home = at != host.lots[0].end() ? *at->second : AddLot(x, z);
        if (at == host.lots[0].end()) host.listed.push_back(&home);
        cSC4TripData trip;
        trip.count = people;
        trip.type = type;
        trip.index = strategy;
        home.trips.push_back(trip);
        if (type < 3) home.wealths |= 1u << type;
        return home;
    }
    FakeLot& AddJobs(int x, int z, std::uint32_t jobs, std::uint8_t type = 0) {
        FakeLot& lot = AddLot(x, z);
        cSC4TrafficSimulator::SetTripCapacity(&lot.props, type, jobs);
        sim.CellTripFlags().Set(std::size_t(x + 1), std::size_t(z + 1), std::uint8_t(1u << type));
        ++sim.ConnectionCounts()[type];
        return lot;
    }
    static std::uint32_t Used(FakeLot& lot, std::uint32_t type = 0) { return cSC4TrafficSimulator::GetTripCapacity(&lot.props, type + 4); }
    // realistic.parking: the whole time to park is `minutes`, and the commuters come by car.
    void Parking(float minutes) {
        host.realistic = true;
        host.parking = minutes;
        if (minutes > 0) sim.MutableTunables().values_f28[0] = 1000.0f;   // they drive: the walk from home is out of the question
        sim.DoPostCityInit();
        Streets();
    }
    // A place of work that the parking table counts.
    FakeLot& AddPlace(int x, int z, std::uint32_t jobs) {
        host.places.push_back(&AddJobs(x, z, jobs));
        return *host.places.back();
    }
    // Job places nobody can go to: they only make the cells around them dense.
    void Tower(int x, int z) {
        FakeLot& lot = AddLot(x, z);
        cSC4TrafficSimulator::SetTripCapacity(&lot.props, 0, 3000);
        host.places.push_back(&lot);
    }

    // With `saved`: that city's record is read before Init, as the game does (then Load).
    // `cells`: the city's width (the streets and lots stay within kSize).
    explicit RouteCity(bool batches, RouteCity* saved = nullptr, int cells = kSize) {
        cells_ = cells;
        sc4::SetSimGridCity(this);
        host.batches = batches;
        host.cellsX = host.cellsZ = cells;
        sim.SetBatchHomesForTest(64);
        if (saved) ThroughFile([&](auto& os) { return saved->sim.Write(os); }, [&](auto& is) { return sim.Read(is); });
        CHECK(sim.Init());
        TrafficTunables& t = sim.MutableTunables();
        for (int type : {0, 1, 4}) {   // walkers, cars and trucks
            t.inverseMaximumSpeed[std::size_t(type)][0] = type == 0 ? 1.0f : 0.13f;
            t.travelTypeEnabled[std::size_t(type)] = t.travelTypeFlag_e95[std::size_t(type)] = true;
        }
        sim.CongestionToInverseSpeedCurve().SetResponseCurveData(std::vector<SC4Point>{{0.0f, 1.0f}, {1.0f, 1.7f}, {4.0f, 9.0f}});
        TrafficNeighborConnection& east = sim.NeighborConnections()[2][8];
        east.types = 0x4;
        east.pool = 7;
        east.cost = 3.0f;
        cSC4TrafficSimulator::SetTripCapacity(&sim.NeighborPools()[7], 0, 90);
        sim.CellTripFlags().Set(kSize + 1, 9, 1);
        ++sim.ConnectionCounts()[0];
        Streets();
    }
    ~RouteCity() override { sc4::SetSimGridCity(nullptr); }

    void Streets() {
        const auto street = [](int x, int z) { return x >= 0 && z >= 0 && x < kSize && z < kSize && (x % 4 == 0 || z % 4 == 0); };
        for (int x = 0; x < kSize; ++x)
            for (int z = 0; z < kSize; ++z) {
                if (!street(x, z)) continue;
                std::uint16_t walk = 0, drive = 0;
                for (int out = 0; out < 4; ++out) {
                    const int nx = x + kCellStepX[out], nz = z + kCellStepZ[out];
                    if (!street(nx, nz) && !(nx == kSize && nz == 8)) continue;
                    for (int in = 0; in < 4; ++in) {
                        if (in == out) continue;
                        walk = std::uint16_t(walk | 1u << (4 * in + out));
                        if (!(z % 8 == 4 && out == 0)) drive = std::uint16_t(drive | 1u << (4 * in + out));
                    }
                }
                TrafficCellConnections& cell = sim.CellConnections(x, z);
                cell.masks[0] = walk;
                cell.masks[1] = cell.masks[4] = drive;
                if (x == 20 && z == 10) {   // the toll booth
                    sim.SetSwitchIdAt(x, z, 5);
                    sim.TransitSwitchEntry(5).cost = 1.5f;
                    sim.TransitSwitchEntry(5).capacity = 30.0f;
                    continue;
                }
                sim.AddNetworkInfo(0, x, z)->inverseCapacity = 0.001f;
                sim.AddNetworkInfo(1, x, z)->inverseCapacity = 1.0f / 70.0f;
            }
    }

    // 200 homes and 25 places of work, drawn from a seed.
    void Fill(unsigned seed) {
        std::mt19937 draw(seed);
        for (int x = 2; x < kSize; x += 8)
            for (int z = 1; z < kSize; z += 8) AddJobs(x, z, 60 + draw() % 160, x == 18 ? 3 : 0);
        for (int x = 1; x < kSize; x += 2)
            for (int z = 1; z < kSize; z += 2) {
                if (x % 4 != z % 4) continue;
                for (int n = 1 + int(draw() % 3); n > 0; --n) {
                    const std::uint8_t type = draw() % 10 == 0 ? 3 : 0;
                    AddHome(x, z, 1 + draw() % 20, type, std::uint8_t(draw() % 3));
                }
            }
    }
    // One round, to the end of its searches (state 18); `perDay`: the searches of each of its days.
    void Round(std::vector<std::uint32_t>* perDay = nullptr) {
        for (int calls = 0; calls < 20000; ++calls) {
            const std::uint32_t was = sim.CycleState(), before = was == 18 ? sim.Processed() : 0;
            const bool dayDone = sim.DoDailySimulation();
            if (perDay && (was == 18 || sim.CycleState() == 18)) {
                if (perDay->empty() || dayDone || sim.CycleState() != 18) perDay->push_back(0);   // the last call can go on into state 15
                perDay->back() += sim.Processed() - before;
            }
            if (was == 18 && sim.CycleState() != 18) return;
        }
        CHECK(!"the round ends");
    }
    // On to state 18 with something searched, or only to state 18; a cycle that never gets there fails instead of hanging the test.
    void ToSearches(bool searched) {
        int calls = 0;
        while ((sim.CycleState() != 18 || (searched && sim.Processed() == 0)) && ++calls < 20000) sim.DoDailySimulation();
        CHECK(calls < 20000);
    }
    std::size_t Waiting() const {   // trips not searched yet
        std::size_t n = 0;
        for (FakeLot* home : host.listed) for (const cSC4TripData& t : home->trips) n += t.kind == 0;
        return n;
    }
    // Every home left counts once in the round's totals.
    void CheckTotals() {
        std::uint32_t trips = 0, commuters = 0, attempted = 0;
        for (FakeLot* home : host.listed)
            for (const cSC4TripData& t : home->trips) {
                ++trips;
                if (t.type < 3) commuters += t.count;
            }
        for (std::uint32_t v : sim.CommutersAttempted()) attempted += v;
        CHECK(sim.PassTotal() == trips && attempted == commuters);
    }
    void Bulldoze(int x, int z) {
        std::erase(host.listed, host.lots[0][{x, z}]);
        host.lots[0].erase({x, z});
    }
    // What the record of `from` does not hold; a loaded city lists its lots in another order.
    void Load(RouteCity& from) {
        std::reverse(host.listed.begin(), host.listed.end());
        sim.DoPostCityInit();   // clears the streets: the test's have no pieces
        Streets();
        sim.transitSwitchCostScale = from.sim.transitSwitchCostScale;   // read from a curve the test has not
        sim.CellTripFlags().Set(kSize + 1, 9, 1);   // cleared: the test's host lists no connections
        sim.TransitSwitchEntry(5).traffic = from.sim.TransitSwitchEntry(5).traffic;
        const auto copyUsed = [](cSCPropertyHolder& to, cSCPropertyHolder& used) {
            for (std::uint32_t type = 4; type < 8; ++type) cSC4TrafficSimulator::SetTripCapacity(&to, type, cSC4TrafficSimulator::GetTripCapacity(&used, type));
        };
        auto to = lots.begin();
        for (FakeLot& lot : from.lots) {
            to->trips = lot.trips;
            copyUsed((to++)->props, lot.props);
        }
    }
    // Everything the searches leave behind, as one number: the trips, the cars, the toll booth's load, the jobs taken, the job map and
    // the totals.
    std::uint64_t Fingerprint() {
        std::uint64_t h = 14695981039346656037ull;
        const auto add = [&h](const auto& value) {
            unsigned char bytes[sizeof value];
            std::memcpy(bytes, &value, sizeof value);
            for (unsigned char b : bytes) h = (h ^ b) * 1099511628211ull;
        };
        for (FakeLot& lot : lots) {
            for (const cSC4TripData& t : lot.trips) {
                for (std::uint8_t b : t.route) add(b);
                for (std::uint8_t b : t.routeReversed) add(b);
                add(t.count); add(t.kind); add(t.flags); add(t.sourceX); add(t.sourceZ); add(t.distance); add(t.extra);
            }
            for (std::uint32_t type = 0; type < 4; ++type) add(Used(lot, type));
        }
        for (std::uint32_t type = 0; type < 4; ++type) add(cSC4TrafficSimulator::GetTripCapacity(&sim.NeighborPools()[7], type + 4));
        for (int n = 0; n < 6; ++n)
            for (const auto& column : sim.GetVolumeMap(n)->GetGridData()) for (float v : column) add(v);
        for (const auto& column : sim.GetTripLengthMap()->GetGridData()) for (std::uint8_t v : column) add(v);
        add(sim.TransitSwitchEntry(5).traffic);
        for (int x = -1; x <= kSize; ++x) for (int z = -1; z <= kSize; ++z) add(sim.DestinationByte(x, z));
        for (int k = 0; k < 4; ++k) add(sim.FreeDestinations(k));
        for (std::uint32_t v : sim.CommutersAttempted()) add(v);
        for (std::uint32_t v : sim.CommutersRouted()) add(v);
        for (std::uint32_t v : sim.TravelTypeCounts()) add(v);
        add(sim.PassTotal());
        return h;
    }
};

// The counted clock from its first hour on, as it was again afterwards.
struct CountedClock {
    platform::FixedStepClock& clock = platform::FixedStepState();
    const bool wasOn = clock.on;
    const std::uint64_t wasNs = clock.ns, wasStep = clock.readStepNs;
    CountedClock() { clock.on = true; clock.owner = std::this_thread::get_id(); clock.ns = 3'600'000'000'000ull; }
    ~CountedClock() { clock.on = wasOn; clock.ns = wasNs; clock.readStepNs = wasStep; }
};

// Without the routebatches mod: the results, the days and the clock reads of the code before it (the numbers were taken from that code).
void TestRouteSearches() {
    const CountedClock counted;
    RouteCity city(false);
    city.Fill(1);
    city.sim.SetUnitsPerSlice(8);
    std::vector<std::uint32_t> perDay;
    city.Round(&perDay);
    CHECK(perDay.size() == 12 && city.Fingerprint() == 0xf876c3b77b9bdc30ull && counted.clock.ns == 3600012860000ull);
}

// The mod "realistic": who has no job is noted per home, and counting the lower-paid jobs they could take changes nothing.
void TestOutOfWork() {
    std::uint64_t print[2][2];
    for (const bool batches : {false, true})
        for (const bool lower : {false, true}) {
            RouteCity city(batches);
            city.host.realistic = true;
            city.host.countLower = lower;
            city.sim.DoPostCityInit();
            city.Streets();
            city.host.listed = {&city.AddJobs(6, 5, 10, 1), &city.AddJobs(14, 5, 50)};   // medium and low
            FakeLot& home = city.AddHome(3, 5, 30, 1);                                   // 30 medium, 10 places
            CHECK(city.sim.OutOfWorkLine(3, 5) == "Out of work: -" && city.sim.OutOfWorkLine(6, 5).empty());
            city.Round();
            const auto share = city.sim.OutOfWorkShare(true);
            CHECK(share.searched[1] == 30 && share.failed[1] == 20 && share.searched[0] == 0 && home.commute.made);
            CHECK(city.sim.OutOfWorkLine(3, 5) == "Out of work: 20 of 30 workers");
            print[batches][lower] = city.Fingerprint();
            home.road = true;   // and on a way to places of work, so that the report does not count it as cut off
            city.sim.Subnetworks().resize(2);
            city.sim.Subnetworks()[1].destinations = {1, 0, 0, 0};
            cSCPropertyHelp::SetPropertyValue(&home.props, kLotSubnetworksProperty, std::vector<std::uint32_t>{1});
            std::FILE* file = std::tmpfile();
            city.sim.ReportOutOfWork(file, 2000, nullptr);
            std::string report(std::size_t(std::ftell(file)), 0);
            std::rewind(file);
            CHECK(std::fread(report.data(), 1, report.size(), file) == report.size());
            std::fclose(file);
            for (const char* part : {"wealth 2 city 10 neighbour 0 nojob 20 unsearched 0", "level 2 zoned 0 filled 0 placed 10 placedfilled 10",
                                     "percent 50 failedhomes 1 workers 30 nojob 20 spared 0",
                                     lower ? "wealth 2 reach 20 fits 20" : "outofwork: lower year 2000 round 2 off"})
                CHECK(report.find(part) != std::string::npos);
            home.commute = {};   // as after loading: made from the groups, at the latest before the confirm resets the failed ones
            for (int days = 0; city.Waiting() == 0 && days < 2000; ++days) city.sim.DoDailySimulation();
            CHECK(city.sim.OutOfWorkLine(3, 5) == "Out of work: 20 of 30 workers");
        }
    CHECK(print[0][0] == print[0][1] && print[1][0] == print[1][1]);
    RouteCity off(false);
    FakeLot& home = off.AddHome(3, 5, 30, 1);
    off.Round();
    CHECK(!home.commute.made && off.sim.OutOfWorkLine(3, 5).empty() && off.sim.OutOfWorkShare(true).searched[1] == 0);
}

// As after loading, the note is gone and the home has grown since: the real lot's refresh puts those who moved in into its failed
// group, and the note must be made before that.
void TestOutOfWorkGrowth() {
    StubLotHost lots;
    lots.profile.capacities = {{{0x1020, 30}}};
    SetLotHost(&lots);
    cSC4Lot real(1, 0, 1, 1, 0);   // zone 1: residential
    real.Init();
    real.SetBuildingType(0x1234);
    real.SetState(kLotStateLivable, 0, 0);
    const auto residents = [&](std::uint16_t people) {
        CHECK(real.SetPopulation(0x1020, people));
        real.ResetTravelPopulation();
        real.AddTravelPopulation(real);
    };
    residents(30);
    {
        RouteCity city(false);
        city.host.realistic = true;
        city.sim.DoPostCityInit();
        city.Streets();
        city.AddJobs(14, 5, 10, 1);   // medium: the neighbour takes low-paid workers only
        FakeLot& home = city.AddHome(3, 5, 30, 1);
        real.UpdateTrafficVolume();   // its 30 residents, waiting
        home.real = &real;
        city.Round();
        CHECK(city.sim.OutOfWorkLine(3, 5) == "Out of work: 20 of 30 workers");
        real.Commute() = {};
        lots.profile.capacities = {{{0x1020, 42}}};
        residents(42);
        const auto waiting = [&] { return std::ranges::any_of(real.GetTripDataList(), [](const cSC4TripData& t) { return t.kind == 0; }); };
        for (int days = 0; !waiting() && days < 2000; ++days) city.sim.DoDailySimulation();
        CHECK(city.sim.OutOfWorkLine(3, 5) == "Out of work: 20 of 30 workers");
    }
    SetLotHost(nullptr);
}

// realistic.secondsearch: the note keeps the round in which a home of one group was first failed whole, until a search finds it
// work or another wealth moves in; a whole round without a search ends the wait.
void TestSecondSearch() {
    RouteCity city(false);
    city.host.realistic = city.host.secondSearch = true;
    city.sim.DoPostCityInit();
    city.Streets();
    FakeLot &small = city.AddHome(3, 5, 30, 1), &big = city.AddHome(5, 7, 60, 1);   // no medium places anywhere
    city.host.listed = {&small, &big};
    city.Round();
    const std::uint32_t first = small.commute.round;
    CHECK(small.commute.failedRound == first && first > 0 && big.commute.failedRound == 0);
    city.Round();
    CHECK(small.commute.failedRound == first && small.commute.round == first + 1);   // the second failure
    small.wealths = 4;                                                              // another wealth moves in
    small.trips.front().type = 2;
    city.Round();
    CHECK(small.commute.failedRound == first + 2 && small.commute.failedWealths == 4);
    // realistic.unnumbered: a lot beside a numbered street awaits its number until the next walk; one off the streets does not
    FakeLot &late = city.AddLot(3, 9), &off = city.AddLot(2, 10);
    city.sim.UpdateSubnetworks();
    CHECK(city.sim.AwaitsNumber(&late.props, {3, 9, 3, 9}) && !city.sim.AwaitsNumber(&off.props, {2, 10, 2, 10}));
    city.host.lots[1] = city.host.lots[0];
    city.sim.UpdateSubnetworkInfo();
    CHECK(!city.sim.AwaitsNumber(&late.props, {3, 9, 3, 9}) && !city.sim.AwaitsNumber(&off.props, {2, 10, 2, 10}));
    CHECK(late.props.HasProperty(kLotSubnetworksProperty));
    small.commute.failedRound = small.commute.round = 1;   // waiting since long ago, not searched since
    for (int days = 0; city.Waiting() == 0 && days < 2000; ++days) city.sim.DoDailySimulation();
    CHECK(small.commute.failedRound == 0);
}

void TestParking() {
    {
        RouteCity city(false);
        city.AddPlace(3, 3, 30 * 81);
        city.AddPlace(12, 3, 18 * 81);
        city.AddPlace(12, 12, 12 * 81);
        city.AddHome(3, 4, 30);
        city.Parking(sc4::ParkingTable::kDefaultMinutes);
        CHECK(city.sim.ParkingLine(3, 3) == "Parking: very hard to find");
        CHECK(city.sim.ParkingLine(12, 3) == "Parking: hard to find");
        CHECK(city.sim.ParkingLine(12, 12).empty());
        CHECK(city.sim.ParkingLine(3, 4).empty());
        city.Parking(0);
        CHECK(city.sim.ParkingLine(3, 3).empty());
    }
    {   // a split group: the rest goes on with the search, and still sees the dense place the first one passed over
        RouteCity city(false);
        city.Parking(20);
        FakeLot &dense = city.AddPlace(6, 5, 50), &cheap = city.AddPlace(14, 5, 12);
        city.Tower(2, 2);
        FakeLot& home = city.AddHome(3, 5, 30);
        city.Round();
        CHECK(home.trips.size() == 2 && home.trips.front().kind == 3 && home.trips.back().kind == 3);
        CHECK(home.trips.front().sourceX == 14 && home.trips.front().count == 12 && home.trips.front().distance < 20.0f);
        CHECK(home.trips.back().sourceX == 6 && home.trips.back().count == 18 && home.trips.back().distance > 20.0f);
        CHECK(RouteCity::Used(cheap) == 12 && RouteCity::Used(dense) == 18);
    }
    {   // the places an earlier home of a batch took: the next one pays for parking, as when the homes are searched one by one
        std::uint64_t print[2] = {};
        for (const bool batches : {false, true}) {
            RouteCity city(batches);
            city.Parking(20);
            FakeLot &dense = city.AddPlace(6, 5, 50), &cheap = city.AddPlace(14, 5, 10);
            city.Tower(2, 2);
            city.AddHome(3, 5, 8);
            city.AddHome(7, 7, 8);
            city.Round();
            CHECK(RouteCity::Used(cheap) == 10 && RouteCity::Used(dense) == 6);
            print[batches] = city.Fingerprint();
        }
        CHECK(print[0] == print[1]);
    }
    {   // parking turns a driver from their own job: a search for any job in the same round
        RouteCity city(false);
        city.host.listed = {&city.AddLot(1, 1)};   // the home second, so that it keeps its groups in the next round
        city.Parking(100);                         // over the limit,
        city.sim.MutableTunables().tripScale = 5;   // which is too short to walk to any of these jobs
        city.AddPlace(10, 5, 12);
        city.AddPlace(14, 5, 18);
        city.AddPlace(30, 5, 20);
        city.AddPlace(30, 9, 20);
        FakeLot& home = city.AddHome(3, 5, 30);
        city.host.listed = {&home, city.host.listed[0]};
        city.host.lots[1] = city.host.lots[0];   // a new round frees the places taken in the last one
        city.Round();
        CHECK(home.trips.size() == 2 && home.trips.front().sourceX == 10 && home.trips.back().sourceX == 14);
        city.Tower(6, 2);
        city.Tower(18, 2);
        for (cSC4TripData& trip : home.trips) trip.route.clear();   // no route to confirm: both go back to their jobs
        city.ToSearches(false);
        // two groups turned down and merged into one: one search to come
        CHECK(city.sim.Total() == 1 && home.trips.size() == 1 && home.trips.front().kind == 0 && home.trips.front().count == 30);
        city.Round();
        CHECK(city.sim.Total() == 2 && city.sim.Processed() == 2 && home.trips.size() == 2);   // and it was split
        CHECK(home.trips.front().kind == 3 && home.trips.front().sourceX == 30 && home.trips.back().kind == 3 && home.trips.back().sourceX == 30);
    }
    {   // only the group turned away searches again: the later one of its split keeps its job and is not counted twice
        RouteCity city(false);
        city.host.listed = {&city.AddLot(1, 1)};
        city.Parking(100);
        city.sim.MutableTunables().tripScale = 5;
        city.AddPlace(10, 5, 12);
        FakeLot &kept = city.AddPlace(14, 5, 18), &home = city.AddHome(3, 5, 30);
        city.host.listed = {&home, city.host.listed[0]};
        city.host.lots[1] = city.host.lots[0];   // a new round frees the places taken in the last one
        city.Round();
        city.Tower(6, 2);
        for (cSC4TripData& trip : home.trips) trip.route.clear();
        city.ToSearches(false);
        CHECK(city.sim.Total() == 1 && home.trips.size() == 2 && RouteCity::Used(kept) == 18);
        CHECK(home.trips.front().kind == 0 && home.trips.front().count == 12 && home.trips.back().kind == 3 && home.trips.back().count == 18);
    }
    {   // a garage, by the game's own rules: out by car, on foot from the garage, and back to the car; no time to park
        float length[2] = {};
        for (const float entry : {0.0f, 0.2f}) {
            RouteCity city(false);
            city.Parking(4);
            city.AddPlace(14, 5, 50);
            city.Tower(18, 2);
            city.sim.SetSwitchIdAt(15, 5, 9);
            auto& garage = city.sim.TransitSwitchEntry(9);
            garage.cost = entry;
            garage.capacity = 5000.0f;
            city.sim.transitSwitchCostScale = 1.0f;
            city.sim.CellConnections(15, 4).switches[1] = 0x0fff;   // southward a car becomes a walker
            city.sim.CellConnections(15, 5).switches[0] = 0xff1f;   // northward a walker takes the car again
            city.sim.CellConnections(15, 5).masks[0] = 0xffff;
            FakeLot& home = city.AddHome(3, 5, 8);
            city.Round();
            const cSC4TripData& trip = home.trips.front();
            CHECK(trip.kind == 3 && (trip.extra & 3) == 3 && trip.distance < 4.0f);
            length[entry > 0] = trip.distance;
        }
        CHECK(std::fabs(length[1] - length[0] - 0.2f) < 0.001f);
    }
    {   // Realistic City without the setting: the results and days of the code before it (the numbers were taken from that code)
        const CountedClock counted;
        RouteCity city(false);
        city.host.truckWeight = 1;   // preserve the freight load of the parking baseline
        city.Parking(0);
        city.Fill(1);
        city.Tower(2, 2);
        city.sim.SetUnitsPerSlice(8);
        std::vector<std::uint32_t> perDay;
        city.Round(&perDay);
        CHECK(perDay.size() == 12 && city.Fingerprint() == 0xc44c69912d0cd6ffull);
    }
}

void TestRouteBatches() {
    const CountedClock counted;
    // One home alone: its note stands for the city's roads, toll booth, jobs and border pool as its own earlier trips left them, so
    // the batch gives what the searches one after another give.
    for (unsigned seed = 0; seed < 5; ++seed) {
        std::uint64_t print[2] = {};
        for (const bool batches : {false, true}) {
            RouteCity city(batches);
            city.Fill(seed);
            for (auto& [cell, lot] : city.host.lots[0]) lot->trips.clear();
            city.host.listed.assign(1, city.host.lots[0][{int(seed % 5) * 4 + 9, 9}]);
            CHECK(city.host.listed[0] != nullptr);
            if (!city.host.listed[0]) return;
            for (std::uint8_t n = 0; n < 12; ++n) city.AddHome(int(seed % 5) * 4 + 9, 9, 25 + 9 * n, n == 5 ? 3 : 0, n % 3);
            city.Round();
            CHECK(city.host.listed[0]->trips.size() >= 8);   // the 12 groups are merged into 4, those split over several places
            print[batches] = city.Fingerprint();
        }
        CHECK(print[0] == print[1]);
    }
    {   // a group that finds only part of its jobs goes on to the next place
        RouteCity city(true);
        FakeLot& near = city.AddJobs(6, 5, 12);
        FakeLot& far = city.AddJobs(14, 5, 50);
        FakeLot& home = city.AddHome(3, 5, 30);
        city.Round();
        CHECK(home.trips.size() == 2 && home.trips.front().kind == 3 && home.trips.front().count == 12 && home.trips.back().kind == 3 && home.trips.back().count == 18);
        CHECK(RouteCity::Used(near) == 12 && RouteCity::Used(far) == 18 && city.sim.Processed() == 2 && city.sim.PassTotal() == 2);
        CHECK(city.sim.DestinationByte(6, 5) == 0 && city.sim.DestinationByte(14, 5) == 1 && city.sim.FreeDestinations(0) == 3);   // 4 before
    }
    {   // two homes of one batch want the same last jobs: the second is searched again and is as if it had come after the first
        std::uint64_t print[2][2] = {};
        for (const bool batches : {false, true})
            for (const bool swapped : {false, true}) {
                RouteCity city(batches);
                FakeLot& near = city.AddJobs(6, 5, 10);
                FakeLot& far = city.AddJobs(14, 5, 50);
                city.AddHome(3, 5, 8);
                city.AddHome(7, 7, 8);
                if (swapped) std::swap(city.host.listed[0], city.host.listed[1]);
                city.Round();
                CHECK(RouteCity::Used(near) == 10 && RouteCity::Used(far) == 6);
                print[batches][swapped] = city.Fingerprint();
            }
        CHECK(print[0][0] != print[0][1] && print[1][0] == print[1][1]);
        CHECK(print[1][0] == print[0][0] || print[1][0] == print[0][1]);
    }
    {   // eight homes want the same last jobs, place after place: more rounds of searches than a batch has, and one fixed result
        std::uint64_t print[2] = {};
        for (const bool swapped : {false, true}) {
            RouteCity city(true);
            std::vector<FakeLot*> places;
            for (int n = 0; n < 7; ++n) places.push_back(&city.AddJobs(6 + 4 * n, 5, 10));
            for (int n = 0; n < 8; ++n) city.AddHome(1 + n % 3, 5 + 4 * (n / 3), 8);
            if (swapped) std::reverse(city.host.listed.begin(), city.host.listed.end());
            city.Round();
            std::uint32_t used = 0, people = 0;
            for (FakeLot* place : places) {
                used += RouteCity::Used(*place);
                CHECK(RouteCity::Used(*place) <= 10);
            }
            for (FakeLot* home : city.host.listed)
                for (const cSC4TripData& t : home->trips) people += t.kind == 3 && t.sourceX < RouteCity::kSize ? t.count : 0;
            CHECK(used == people && used > 50 && city.Waiting() == 0);
            print[swapped] = city.Fingerprint();
        }
        CHECK(print[0] == print[1]);
    }
    for (const int units : {2, 8}) {   // days with too little work for their share of the round, and with more: half as many as without batches
        std::vector<std::uint32_t> perDay[2];
        for (const bool batches : {false, true}) {
            RouteCity city(batches);
            city.Fill(1);
            city.sim.SetUnitsPerSlice(units);
            city.Round(&perDay[batches]);
        }
        CHECK(perDay[0].size() == (units == 2 ? 18 : 12) && perDay[1].size() == (units == 2 ? 9 : 5));
    }
    {   // a place that is full but still marked free: two homes of a batch find that out, and it counts as one place less
        RouteCity city(true);
        cSC4TrafficSimulator::SetTripCapacity(&city.AddJobs(6, 5, 10).props, 4, 10);
        city.AddJobs(14, 5, 50);
        city.AddHome(3, 5, 8);
        city.AddHome(7, 7, 8);
        city.Round();
        CHECK(city.sim.DestinationByte(6, 5) == 0 && city.sim.FreeDestinations(0) == 3 && city.Waiting() == 0);
    }
    {   // a whole city: every home once, no place over its jobs, the days its work is worth, and a search reads no clock
        RouteCity city(true);
        city.Fill(1);
        city.sim.SetUnitsPerSlice(8);
        city.ToSearches(false);
        std::set<std::uint64_t> reads;
        std::uint32_t days = 0, most = 0;
        while (city.sim.CycleState() == 18 && days < 1000) {
            const std::uint64_t ns = counted.clock.ns;
            const std::uint32_t before = city.sim.Processed();
            city.sim.DoDailySimulation();
            ++days;
            if (city.sim.CycleState() != 18) break;
            reads.insert(counted.clock.ns - ns);
            most = std::max(most, city.sim.Processed() - before);
        }
        CHECK(reads.size() == 1 && days >= 4 && days <= 5 && most >= 64 && city.Waiting() == 0);
        std::map<std::pair<int, int>, std::uint32_t> workers;
        for (FakeLot* home : city.host.listed)
            for (const cSC4TripData& t : home->trips)
                if (t.kind == 3 && t.type == 0) workers[{t.sourceX, t.sourceZ}] += t.count;
        for (const auto& [cell, n] : workers) {
            cSCPropertyHolder* place = cell.first == RouteCity::kSize ? &city.sim.NeighborPools()[7] : &city.host.lots[0][cell]->props;
            CHECK(n == cSC4TrafficSimulator::GetTripCapacity(place, 4) && n <= cSC4TrafficSimulator::GetTripCapacity(place, 0));
        }
    }
    // Saved in mid-round and loaded: the round goes on at the same home, after the same days of rest, to the same end. Without the home
    // it stood at, or with the mod changed in between, every home still gets its turn, at the latest in the next round.
    for (const int change : {0, 1, 2, 3}) {   // nothing, the home gone, the mod turned off, the mod turned on
        std::vector<std::uint32_t> goingOn, loaded;
        const auto city = std::make_unique<RouteCity>(change != 3);
        city->Fill(2);
        city->sim.SetUnitsPerSlice(change == 3 ? 64 : 4);
        city->ToSearches(true);
        const std::size_t waiting = city->Waiting();
        CHECK(waiting > 20 && waiting < 380);
        int x = 0, z = 0;
        city->sim.PhaseCell(x, z);
        if (change == 1) city->Bulldoze(x, z);   // before the save
        RouteCity again(change != 2, city.get());
        again.Fill(2);
        if (change == 1) again.Bulldoze(x, z);
        again.sim.SetUnitsPerSlice(4);
        again.Load(*city);
        again.Round(&loaded);
        if (change < 2) {
            CHECK(again.Waiting() == 0);
            again.CheckTotals();
        }
        if (change == 1) {   // without the save: the home bulldozed between two batches is not searched
            sc4::SetSimGridCity(city.get());
            city->Round();
            CHECK(city->Waiting() == 0);
            city->CheckTotals();
            for (FakeLot& lot : city->lots) if (lot.rect.x0 == x && lot.rect.z0 == z) CHECK(!lot.trips.empty() && lot.trips.front().kind == 0);
        }
        if (change == 0) {
            city->Round(&goingOn);
            CHECK(goingOn == loaded && goingOn.size() > 3 && goingOn[1] == 0);
            const auto trips = [](RouteCity& c) {
                std::vector<std::tuple<std::uint8_t, std::uint32_t, std::int16_t, std::int16_t, float, std::vector<std::uint8_t>>> out;
                for (FakeLot& lot : c.lots) for (const cSC4TripData& t : lot.trips) out.emplace_back(t.kind, t.count, t.sourceX, t.sourceZ, t.distance, t.route);
                return out;
            };
            CHECK(trips(*city) == trips(again));
        }
        if (change > 1) {
            CHECK(loaded.size() < 80);
            again.Round();
            CHECK(again.Waiting() == 0);
        }
    }
    // Records in mid-round: days, searches, day, searches done, and the days and day after the load. Without the mod, far ahead of its
    // quota and on it: at this pace from here on. With the mod, 100 days of rest left: as it was.
    for (const auto& r : std::vector<std::array<std::uint32_t, 6>>{{1000, 1000, 1, 900, 27, 24}, {2000, 36000, 1024, 18432, 1000, 512}, {782, 36000, 300, 18432, 782, 300}}) {
        RouteCity city(true);
        city.sim.SetLoadedCycleForTest(18, r[0], r[1], r[2], r[3]);
        city.sim.DoPostCityInit();
        CHECK(city.sim.Days() == r[4] && city.sim.DayIndex() == r[5]);
    }
    {   // a round begun without the mod, loaded with it past its half: no day takes more than its share or its work and a batch
        RouteCity from(false), city(true);
        from.Fill(1);
        city.Fill(1);
        city.sim.SetUnitsPerSlice(2);
        city.sim.SetBatchHomesForTest(8);
        const std::uint32_t waiting = std::uint32_t(city.Waiting());
        city.sim.SetLoadedCycleForTest(18, waiting / 8, waiting * 9 / 4, waiting / 14, waiting * 5 / 4);
        city.Load(from);
        std::vector<std::uint32_t> perDay;
        city.Round(&perDay);
        CHECK(perDay.size() == 5 && *std::max_element(perDay.begin(), perDay.end()) < 60);   // else one day of 213
    }
    for (const bool realistic : {false, true}) {   // any number of threads: the same routes, jobs taken, cars, record and days, in mid-round and over the rounds after it
        std::vector<std::uint64_t> first;
        std::vector<std::uint8_t> firstRecord;
        for (const std::size_t threads : {0, 1, 4, 14}) {
            jobs::JobSystem pool(std::max<std::size_t>(threads, 1));
            jobs::SetParallelPool(threads == 0 ? nullptr : &pool);
            RouteCity city(true);
            if (realistic) city.Parking(0);
            city.Fill(3);
            FakeLot& freightYard = city.AddJobs(6, 5, 10000, 3);
            city.host.lots[1][{6, 5}] = &freightYard;   // the destination iterator renews its capacity each round
            FakeLot& shipper = city.AddHome(3, 5, 5, 3);
            city.sim.SetUnitsPerSlice(4);
            std::vector<std::uint64_t> all;
            std::vector<std::uint8_t> record;
            bool routedTruck = false;
            const auto note = [&] {
                routedTruck |= std::any_of(shipper.trips.begin(), shipper.trips.end(), [](const cSC4TripData& trip) {
                    return trip.type == 3 && trip.kind == 3 && (trip.extra & 0x10);
                });
                all.push_back(city.Fingerprint());
                const std::vector<std::uint8_t> bytes = ThroughFile([&](auto& os) { return city.sim.Write(os); });
                CHECK(!bytes.empty());
                record.insert(record.end(), bytes.begin(), bytes.end());
            };
            counted.clock.ns = 3'600'000'000'000ull;
            counted.clock.readStepNs = counted.wasStep;
            city.ToSearches(true);
            all.push_back(counted.clock.ns);
            // From here on the clock stands still. The maps' loops read it at a step of the whole process (LimitCheckSite) that every slice
            // before this one has taught, those on the machine's clock too: where a 4 ms slice of theirs ends, the record would show.
            counted.clock.readStepNs = 0;
            note();
            for (int round = 0; round < 3; ++round) {
                std::vector<std::uint32_t> perDay;
                city.Round(&perDay);
                all.insert(all.end(), perDay.begin(), perDay.end());
                note();
            }
            CHECK(routedTruck);
            jobs::SetParallelPool(nullptr);
            if (threads == 0) {
                first = all;
                firstRecord = record;
            }
            CHECK(all == first && record == firstRecord);
        }
    }
    {   // freight of 7 minutes: 297 runs over to 41 as in the game, unless a long trip has its own length
        TrafficTunables t;
        t.tripScale = t.longTrip = 6;
        CHECK(FreightByte(7, t) == 41 && FreightByte(3, t) == 127);
        t.tripScale = 15;
        CHECK(FreightByte(7, t) == 255 && FreightByte(3, t) == 127);
    }
    {   // a trip that counts as the longest at half the limit: the same routes, twice the figure on the map, 255 at most
        RouteCity city(true), half(true);
        half.sim.MutableTunables().longTrip = half.sim.MutableTunables().longTrip / 2;
        for (RouteCity* one : {&city, &half}) one->Fill(3), one->Round(nullptr);
        int seen = 0;
        const auto& figures = city.sim.GetTripLengthMap()->GetGridData();
        const auto& doubled = half.sim.GetTripLengthMap()->GetGridData();
        for (std::size_t x = 0; x < figures.size(); ++x)
            for (std::size_t z = 0; z < figures[x].size(); ++z) {
                const int once = figures[x][z], twice = doubled[x][z];
                CHECK((once == 0) == (twice == 0) && std::abs(twice - std::min(2 * once, 255)) <= 1);
                seen += once > 1;
            }
        CHECK(seen > 0);
    }
    // (after the thread test: the maps' timer checks adapt their step process-wide, and cities this large would shift its snapshots)
    // A load more than 512 cells wide (pace 1): days, searches, day, searches done, and the day of the first search after it. 17,810
    // of the searches are split trips: the round is (38,834 - 17,810) / 18 = 1,168 days. Left without the mod, with pace 2's count
    // of days, and with the mod off and on again, the next batch would be due hundreds of days on; the mod's own rest of 50 is kept.
    // The last row: 512 cells wide (pace 2) a rest of any length is kept.
    {
        RouteCity from(false);
        from.Fill(1);
        for (const auto& r : std::vector<std::array<std::uint32_t, 5>>{
                 {1168, 26, 24032, 1, 1024}, {584, 27, 24032, 1, 1024}, {1167, 27, 24033, 1, 1024}, {1132, 650, 24032, 51, 1024}, {584, 27, 24032, 335, 512}}) {
            RouteCity city(true, nullptr, int(r[4]));
            city.Fill(1);
            city.sim.SetLoadedCycleForTest(18, r[0], 38834, r[1], r[2], 17810);
            city.Load(from);
            std::uint32_t day = 1;
            for (; day < 1000; ++day) {
                city.sim.DoDailySimulation();
                if (city.sim.Processed() > r[2]) break;
            }
            CHECK(day == r[3]);
        }
    }
    sc4::SetSerializableFactory(nullptr);
}

}  // namespace

// A 16 x 16 city of network pieces with lanes: a two-way road along z 8 and a one-way road down x 8, which cross at (8, 8) on a bridge.
struct HighwayCity : sc4::ISimGridCity {
    std::int32_t CitySizeXInCells() const override { return 16; }
    std::int32_t CitySizeZInCells() const override { return 16; }
    float CellSizeXMeters() const override { return 16.0f; }
    float CellSizeZMeters() const override { return 16.0f; }
    struct Link { int entry, exit, lanes; float height; };
    struct Piece final : cSC4NetworkOccupant {
        cSC4PathInfo* lanes = new cSC4PathInfo;
        Piece() { lanes->AddRef(); }
        ~Piece() override { lanes->Release(); }
        cISC4PathInfo* GetPathInfo() override { return lanes; }
    };
    static constexpr std::uint32_t kIntersection = 0x100000;
    static constexpr std::uint32_t kWestEast = 0x00020002, kNorthSouth = 0x02000200;
    Host host;
    cRZRandom random{1};
    cSC4TrafficSimulator sim{&host, &random};
    std::list<FakeLot> lots;

    // `edges`: per road type its edges, as the network tool leaves them (0: none, as on an intersection's own ramps)
    void Put(int x, int z, std::map<int, std::uint32_t> edges, std::vector<Link> links, std::uint32_t flags = 0) {
        auto* piece = new Piece;
        piece->AddRef();
        const float x0 = x * 16.0f, z0 = z * 16.0f, corners[4][3] = {{x0, 0, z0}, {x0, 0, z0 + 16}, {x0 + 16, 0, z0 + 16}, {x0 + 16, 0, z0}};
        CHECK(piece->Init(corners));
        piece->SetNetworkFlag(flags);
        for (const auto& [type, config] : edges) {
            piece->SetNetworkFlag(cSC4NetworkOccupant::FlagForNetworkType(std::uint32_t(type)));
            piece->SetEdgeTypesFlag(std::uint8_t(type), config);
        }
        for (const Link& link : links) {
            piece->AddPathConnection(1, std::uint8_t(link.entry), std::uint8_t(link.exit));
            const auto side = [&](int s) { return cS3DVector3(x0 + 8 + 8 * kCellStepX[s], link.height, z0 + 8 + 8 * kCellStepZ[s]); };
            for (int lane = 0; lane < link.lanes; ++lane)
                piece->lanes->NewPath(1u << 24 | std::uint32_t(lane) << 16 | std::uint32_t(link.entry) << 8 | std::uint32_t(link.exit))->points =
                    {side(link.entry), side(link.exit)};
        }
        cSC4NetworkOccupant*& at = host.network[{x, z}];
        if (at) at->Release();
        at = piece;
    }
    explicit HighwayCity(bool on, std::map<int, std::uint32_t> bridge, bool batches = false) {
        sc4::SetCityCellCounts(16, 16);
        sc4::SetSimGridCity(this);
        host.cellsX = host.cellsZ = 16;
        host.realistic = on;
        host.batches = batches;
        for (int i = 4; i <= 12; ++i) {
            if (i == 8) continue;
            Put(i, 8, {{0, kWestEast}}, {{0, 2, 1, 0}, {2, 0, 1, 0}});
            Put(8, i, {{0, kNorthSouth}}, {{1, 3, 1, 0}});
        }
        Put(8, 8, bridge, {{0, 2, 1, 0}, {2, 0, 1, 0}, {1, 3, 3, 15.7f}, {3, 1, 3, 15.7f}});
        CHECK(sim.Init());
        Tune();
    }
    ~HighwayCity() override {
        for (auto& [cell, piece] : host.network) piece->Release();
        sc4::SetSimGridCity(nullptr);
        sc4::SetCityCellCounts(256, 256);
    }
    void Tune() {
        TrafficTunables& t = sim.MutableTunables();
        t.count_ec0 = 3;
        t.inverse_ec8 = {1 / 0.7f, 1 / 0.8f, 1 / 0.9f};
        t.inverse_e58.fill(1.0f / 1000);
        t.inverse_e58[2] = t.inverse_e58[12] = 1.0f / 4000;
        t.inverse_e58[6] = 1.0f / 2500;
        t.backgroundTrafficWeights[0] = 1;
        t.inverseMaximumSpeed[1].fill(1.0f / 31);
        t.inverseMaximumSpeed[1][2] = 1.0f / 82;
        t.travelTypeEnabled[1] = t.travelTypeFlag_e95[1] = true;
        t.travelTypeEnabled[4] = true;
        sim.CongestionToInverseSpeedCurve().SetResponseCurveData(std::vector<SC4Point>{{0.0f, 1.0f}, {10.0f, 11.0f}});
        sim.AccidentByCongestionCurve().SetResponseCurveData(std::vector<SC4Point>{{0.0f, 0.0f}, {1.0f, 1.0f}});
        sim.AccidentByCapacityCurve().SetResponseCurveData(std::vector<SC4Point>{{1000.0f, 1.0f}, {4000.0f, 0.0f}});
    }
    void Start(std::uint32_t state) {
        sim.SetLoadedCycleForTest(state, 0, 0, 0, 0);
        sim.DoPostCityInit();
    }
    void Road(std::uint32_t cars) { sim.ApplyRoute({1, 4, 8, 0x41, 8, 0xaa, 0xaa}, cars, SC4RectInt32{3, 8, 3, 8}, 13, 8, 0, 0); }
    void Highway(std::uint32_t cars) { sim.ApplyRoute({1, 8, 4, 0x41, 8, 0xff, 0xff}, cars, SC4RectInt32{8, 3, 8, 3}, 8, 13, 0, 0); }
    // The cars of each level of the bridge, west-east and north-south; -1 without levels
    std::array<float, 2> Levels() const {
        const auto* levels = sim.BridgeLevels(8, 8);
        return levels ? std::array<float, 2>{(*levels)[0].volume, (*levels)[1].volume} : std::array<float, 2>{-1, -1};
    }
    int Capacity(int x, int z) const { return int(std::lround(sim.GetCapacity(1, x, z))); }
    float TripAlongRoad() {
        cISC4PathFinder* finder = sim.CreatePathFinder();
        finder->SetTripDestinationFilter(3);
        finder->SetStartRect(SC4RectInt32{4, 8, 4, 8});
        finder->SetEndRect(SC4RectInt32{12, 8, 12, 8});
        finder->SetTravelTypeFlag(2, true);
        finder->SetMaxTripLength(100);
        CHECK(finder->FindPath() == 1);
        const float length = finder->GetTripLength();
        finder->Release();
        return length;
    }
    // This city's simulator saved, and read into `to`
    void SaveInto(HighwayCity& to) {
        CHECK(to.sim.Shutdown());
        ThroughFile([&](auto& os) { return sim.Write(os); }, [&](auto& is) { return to.sim.Read(is); });
        CHECK(to.sim.Init());
        to.Tune();
        to.sim.DoPostCityInit();
    }
};

// The mods "realistic" and "roadstyles".
struct RoadMods : INetworkOccupantHost {
    void PostMessage(std::uint32_t, cISC4Occupant*, std::uint32_t) override {}
    void RegisterWithNetworkManager(cISC4Occupant*) override {}
    bool IntersectionPieceId(std::uint32_t) override { return false; }
    void ReadPersistRef(cIGZIStream&, std::uint32_t, cIGZUnknown*&) override {}
    void WritePersistRef(cIGZOStream&, cIGZUnknown*) override {}
    bool TrafficCircles() override { return true; }
    bool RoadVariants() override { return true; }
};

namespace sc4 {
struct NetworkToolTestAccess {
    static void SetCity(cSC4NetworkTool& tool, int cells) { tool.cityWidth_ = tool.cityHeight_ = cells; }
};
}  // namespace sc4

// The city around a traffic circle's click: the road tool, the traffic simulator and the car map are the game's own. What the tool takes
// out of the city or puts in reaches both, as by the messages.
struct CircleCity final : HighwayCity, INetworkToolHost, RoadMods {
    struct MapPiece final : ITrafficNetworkMapOccupant, ITrafficNetworkMapPathInfo {   // a crossing with a stop point on every side
        cSC4NetworkOccupant* piece = nullptr;
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        bool HasNetworkFlag(std::uint32_t flags) const override { return piece->HasNetworkFlag(flags); }
        bool HasAnyNetworkFlag(std::uint32_t flags) const override { return piece->HasAnyNetworkFlag(flags); }
        void SetNetworkFlag(std::uint32_t flags) override { piece->SetNetworkFlag(flags); }
        void ClearNetworkFlag(std::uint32_t flags) override { piece->ClearNetworkFlag(flags); }
        bool ConnectsToNeighbor(int, std::uint32_t) const override { return true; }
        cISC4Occupant* AsOccupant() override { return piece; }
        ITrafficNetworkMapPathInfo* GetPathInfo() override { return this; }
        void ReleasePathInfo() override {}
        bool PathConnectionExists(std::uint32_t, std::uint8_t, std::uint8_t) const override { return true; }
        bool IsIntersection() const override { return false; }
        float GetAltitude(float, float) const override { return 0; }
        void GetOccupiedCell(std::uint32_t& x, std::uint32_t& z) const override { piece->GetOccupiedCell(x, z); }
        bool IsOfType(std::uint32_t type) const override { return piece->IsOfType(type); }
        bool IsUsable() const override { return piece->IsUsable(); }
        bool IsTrafficCircle() const override { return piece->IsTrafficCircle(); }
        bool IsIntersection(std::uint32_t type) override { return type == kPathTypeCar; }
        int SnapPointToAnyPath(cS3DVector3&, std::uint32_t, std::uint32_t*) override { return 0; }
        int GetStopPointCount(std::uint32_t, std::uint8_t, std::uint8_t, std::uint8_t) override { return 1; }
        bool GetJunctionKeys(std::uint32_t, std::uint8_t, std::vector<std::uint32_t>&) override { return false; }
        void MakeTunnelPaths(ITrafficNetworkMapOccupant*, ITrafficNetworkMapOccupant*) override {}
    } view;
    struct MapHost final : ITrafficNetworkMapHost {
        int CityCellsX() override { return 16; }
        int CityCellsZ() override { return 16; }
        void PositionToCell(float x, float z, int& cx, int& cz) override { cx = int(x / 16), cz = int(z / 16); }
        bool SimulationActive() override { return true; }
        ITrafficNetworkMapLot* LotAtCell(int, int) override { return nullptr; }
        ITrafficNetworkMapLot* LotOf(cISC4Occupant*) override { return nullptr; }
        std::vector<cISC4Occupant*> NetworkOccupantsInBox(const float*, const float*) override { return {}; }
        void ReleaseOccupants(const std::vector<cISC4Occupant*>&) override {}
        std::vector<ITrafficNetworkMapProp*> PropsAtCell(int, int) override { return {}; }
        bool HasTerrain() override { return false; }
        float TerrainHeightAt(float, float) override { return 0; }
        ITrafficNetworkMapBuilding* LotBuilding(ITrafficNetworkMapLot*) override { return nullptr; }
        int ActiveEdgesForBuilding(std::uint32_t, std::uint8_t) override { return 0; }
        void GetViewPosition(float& x, float& y, float& z) override { x = y = z = 0; }
        void GetViewTarget(float& x, float& y, float& z) override { x = y = z = 0; }
        void SubscribeMessage(std::uint32_t) override {}
        void UnsubscribeMessage(std::uint32_t) override {}
        void MakeTunnelPaths(ITrafficNetworkMapPathInfo*, ITrafficNetworkMapOccupant*, ITrafficNetworkMapOccupant*) override {}
    } mapHost;
    struct Car final : ITrafficNetworkMapAutomaton {
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        bool IsRemoved() override { return false; }
        std::uint32_t GetLane() override { return 1u << 24 | 2; }
        std::uint32_t PathTypeWord() const override { return 0; }
    } car;
    cSC4TrafficNetworkMap map{&mapHost};
    cSC4NetworkTool* tool = nullptr;
    int looks = 0;   // the messages by which the model maker draws a piece afresh

    CircleCity(std::map<int, std::uint32_t> edges, std::vector<Link> links) : HighwayCity(true, edges) {
        SetNetworkOccupantHost(this);
        SetNetworkToolHost(this);
        Put(8, 8, edges, links);
        for (auto& [cell, piece] : host.network) piece->SetUsable(true), piece->SetFlag(1);
        view.piece = Cross();
        CHECK(map.Init() && map.HandleNetworkOccupantUsable(&view, false) && map.EnterNetwork(&car, &view));
        tool = new cSC4NetworkTool(0);
        tool->AddRef();
        sc4::NetworkToolTestAccess::SetCity(*tool, 16);
    }
    ~CircleCity() override {
        tool->Release();
        map.Shutdown();
        SetNetworkToolHost(nullptr);
        SetNetworkOccupantHost(nullptr);
    }
    cSC4NetworkOccupant* Cross() { return host.network.at({8, 8}); }
    bool Click() { return tool->ToggleTrafficCircle(SC4PointU{8, 8}); }
    int Light(int side) { return map.GetIntersectionMap().at(&view).approaches[side].type; }
    std::vector<int> Whole() {   // every capacity, as the next traffic step leaves it
        sim.UpdateIntersectionData();
        std::vector<int> capacities;
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) capacities.push_back(Capacity(x, z));
        return capacities;
    }

    void PostMessage(std::uint32_t message, cISC4Occupant*, std::uint32_t) override { looks += message == kMessageOccupantChanged; }
    void TrafficCircleChanged(cSC4NetworkOccupant&) override { map.RefreshIntersection(&view); }

    cSC4NetworkOccupant* PlacedNetworkOccupantAt(std::uint32_t x, std::uint32_t z, std::uint32_t) override {
        const auto it = host.network.find({int(x), int(z)});
        if (it == host.network.end()) return nullptr;
        it->second->AddRef();
        return it->second;
    }
    bool OnRoundabout(std::uint32_t x, std::uint32_t z) override { return sim.Roundabout(int(x), int(z)); }
    void TrafficCircleToggled(std::uint32_t x, std::uint32_t z, bool circle) override { sim.SetTrafficCircle(int(x), int(z), circle); }
    bool RemoveNetworkOccupant(cSC4NetworkOccupant* piece) override {
        sim.DoNetworkOccupantChanged(piece, false);
        return map.HandleRemoveNetworkOccupant(&view);
    }
    int InsertNetworkOccupant(cSC4NetworkOccupant* piece, std::uint32_t) override {
        sim.DoNetworkOccupantChanged(piece, true);
        return map.HandleNetworkOccupantUsable(&view, false);
    }
    void RegisterShutdownCallback(bool (*)(void*), void*) override {}
    cIGZUnknown* AcquireTerrain() override { return nullptr; }
    float TerrainCellSize() override { return 16; }
    bool TerrainAllowsNetwork(std::uint32_t, std::uint32_t) override { return false; }
    int CityWidth() override { return 16; }
    int CityHeight() override { return 16; }
    cIGZUnknown* AcquireOccupantManager() override { return nullptr; }
    void AddRenderLayer(INetworkPreview*, std::uint32_t, std::int32_t) override {}
    void RemoveRenderLayer(INetworkPreview*) override {}
    std::uint32_t RendererZoom() override { return 0; }
    void RegisterMessage(cIGZMessageTarget2*, std::uint32_t) override {}
    void UnregisterMessage(cIGZMessageTarget2*, std::uint32_t) override {}
    INetworkPreview* CreatePreview() override { return nullptr; }
    INetworkWorldCache* CreateWorldCache() override { return nullptr; }
    INetworkConstraintSatisfier* CreateConstraintSatisfier() override { return nullptr; }
    const INetworkTypeInfo* NetworkTypeInfo(std::uint32_t) override { return nullptr; }
    cIGZUnknown* GetTuningProperty(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override { return nullptr; }
    bool LoadString(std::uint32_t, std::uint32_t, cIGZString&) override { return false; }
};

// A traffic circle (mod "realistic") counts as an intersection one cell further away than it is: 0.8 of the road on its cell, 0.9 beside
// it, where an intersection has 0.7, 0.8 and 0.9. From the click on a cell with a pothole and cars to the capacities and the lights.
void TestTrafficCircles() {
    using City = HighwayCity;
    const std::map<int, std::uint32_t> crossing{{0, City::kWestEast | City::kNorthSouth}};
    const std::vector<City::Link> everyWay{{0, 2, 1, 0}, {2, 0, 1, 0}, {1, 3, 1, 0}, {3, 1, 1, 0}};
    {
        CircleCity on(crossing, everyWay);
        on.Start(0);
        on.sim.DoNetworkOccupantChanged(on.Cross(), true);
        on.Road(100);
        CHECK(on.sim.HealthyRoadCells().Erase(CellKey(8, 8)));
        on.sim.DamagedRoadCells().Insert(CellKey(8, 8));
        // what the click leaves alone: the pothole, the traffic of the cell, the car on it and its lane's count
        const auto kept = [&] {
            const auto counts = on.map.GetCounts();
            return on.sim.IsRoadDamaged(8, 8) && on.sim.GetTrafficEdgeDensity(8, 8, 1, false).current[2] == 100 && counts.tiles == 1 &&
                   counts.tileAutomata == 1 && *on.map.GetAutomataCount(&on.view, kPathTypeCar) == 1;
        };
        const std::vector<int> crossed = on.Whole();
        CHECK(on.Capacity(8, 8) == 700 && on.Capacity(7, 8) == 800 && on.Capacity(6, 8) == 900 && on.Capacity(5, 8) == 1000);
        CHECK(kept() && on.Light(0) == 2 && on.looks == 0);
        CHECK(on.Click() && on.Cross()->IsTrafficCircle() && kept() && on.looks == 1);
        for (int side = 0; side < 4; ++side) CHECK(on.Light(side) == 0);
        CHECK(on.Capacity(8, 8) == 700 && on.Capacity(7, 8) == 800 && on.Capacity(6, 8) == 900);   // as they were, until the traffic step
        const std::vector<int> circled = on.Whole();
        CHECK(on.Capacity(8, 8) == 800 && on.Capacity(7, 8) == 900 && on.Capacity(6, 8) == 1000 && on.Capacity(8, 7) == 900 && on.Capacity(8, 6) == 1000);
        on.sim.DoConnectionsChanged(0, 0, 15, 15);   // the click's own update is the whole city's
        CHECK(on.Whole() == circled);
        CHECK(on.Click() && !on.Cross()->HasTrafficCircleMark() && kept() && on.looks == 2 && on.Light(0) == 2 && on.Whole() == crossed);
        // a road with a turning lane through it: the circle is the junction (its lights, name and dome), and the lane's quarter more counts too
        on.Cross()->SetRoadVariantMark(kRoadVariantTurningLane);
        on.sim.DoConnectionsChanged(8, 8, 8, 8);
        CHECK((on.Whole(), on.Capacity(8, 8)) == 875 && on.Click() && on.Cross()->IsTrafficCircle() && on.Cross()->IsRoadVariant() && on.Light(0) == 0);
        CHECK((on.Whole(), on.Capacity(8, 8)) == 1000 && on.Click() && on.Cross()->IsRoadVariant() && (on.Whole(), on.Capacity(8, 8)) == 875);
        on.Cross()->SetRoadVariantMark(0);
        on.sim.DoConnectionsChanged(8, 8, 8, 8);
        CHECK(on.Whole() == crossed && on.Click() && kept());
        // where intersections meet the nearest counts, the circle's distance plus one: a crossing beside it, and one a cell away
        on.Put(9, 8, crossing, everyWay);
        on.Put(6, 8, crossing, everyWay);
        on.sim.DoConnectionsChanged(6, 8, 9, 8);
        on.sim.UpdateIntersectionData();
        CHECK(on.Capacity(8, 8) == 800 && on.Capacity(9, 8) == 700 && on.Capacity(6, 8) == 700);
        CHECK(on.Capacity(7, 8) == 800 && on.Capacity(8, 7) == 900 && on.Capacity(8, 6) == 1000);   // (7, 8): from the crossing beside it
    }
    {   // a ring of one-way roads laid through the circle is the junction, for everyone, until it is broken: here (8, 8) to (9, 9)
        constexpr std::uint32_t kWest = 0x02, kNorth = 0x0200, kEast = 0x020000, kSouth = 0x02000000;
        const std::map<int, std::uint32_t> corner{{10, kWest | kEast | kSouth}};
        const std::vector<City::Link> ways{{3, 2, 1, 0}, {3, 0, 1, 0}, {0, 2, 1, 0}};
        const auto ring = [&](City& c) {
            c.Put(9, 8, {{10, kWest | kSouth}}, {{0, 3, 1, 0}});
            c.Put(9, 9, {{10, kNorth | kWest}}, {{1, 0, 1, 0}});
            c.Put(8, 9, {{10, kEast | kNorth}}, {{2, 1, 1, 0}});
        };
        CircleCity on(corner, ways);
        on.Start(0);
        CHECK(on.Click() && on.Cross()->IsTrafficCircle() && (on.Whole(), on.Capacity(8, 8)) == 800);
        ring(on);
        on.sim.DoConnectionsChanged(8, 8, 9, 9);
        CHECK(on.Cross()->IsTrafficCircle());   // until the traffic step, as its capacity
        const int looks = on.looks;
        on.sim.UpdateIntersectionData();
        CHECK(!on.Cross()->IsTrafficCircle() && on.Cross()->HasTrafficCircleMark() && on.Capacity(8, 8) == 1000 && on.looks == looks + 1);
        on.sim.DoConnectionsChanged(8, 8, 9, 9);
        on.sim.UpdateIntersectionData();
        CHECK(!on.Cross()->IsTrafficCircle() && on.looks == looks + 1);
        on.Put(9, 9, {{10, kNorth}}, {{1, 1, 1, 0}});   // the ring is broken: the circle is back
        on.sim.DoConnectionsChanged(9, 9, 9, 9);
        on.sim.UpdateIntersectionData();
        CHECK(on.Cross()->IsTrafficCircle() && on.Capacity(8, 8) == 800 && on.looks == looks + 2);

        CircleCity loaded(corner, ways);   // a save's marked piece on a ring
        ring(loaded);
        loaded.Cross()->SetTrafficCircleMark(true);
        loaded.Start(0);
        CHECK(!loaded.Cross()->IsTrafficCircle() && loaded.Capacity(8, 8) == 1000);
    }
}

// A road with a turning lane (mod "roadstyles") carries a quarter more, before the losses near a junction; the same after a change as after a load.
void TestTurningLanes() {
    using City = HighwayCity;
    RoadMods mod;
    SetNetworkOccupantHost(&mod);
    const std::map<int, std::uint32_t> crossing{{0, City::kWestEast | City::kNorthSouth}};
    const auto row = [](City& c) {
        c.sim.UpdateIntersectionData();
        std::vector<int> capacities;
        for (int x = 4; x <= 12; ++x) capacities.push_back(c.Capacity(x, 8));
        return capacities;
    };
    const auto change = [](City& c, int x, std::uint8_t mark) {   // as the tool's new piece in the old one's place
        cSC4NetworkOccupant* piece = c.host.network.at({x, 8});
        c.sim.DoNetworkOccupantChanged(piece, false);
        piece->SetRoadVariantMark(mark);
        c.sim.DoNetworkOccupantChanged(piece, true);
    };
    City city(false, crossing);
    city.host.network.at({12, 8})->SetNetworkFlag(0x40000);   // a bridge
    city.Start(0);
    const std::vector<int> ordinary = row(city), lane{1250, 1250, 1125, 1000, 875, 1000, 1125, 1250, 1000};
    CHECK((ordinary == std::vector<int>{1000, 1000, 900, 800, 700, 800, 900, 1000, 1000}));
    for (int x = 4; x <= 12; ++x) change(city, x, kRoadVariantTurningLane);
    CHECK(row(city) == lane);
    city.sim.DoConnectionsChanged(0, 0, 15, 15);   // what a load does
    CHECK(row(city) == lane);
    for (int x = 4; x <= 12; ++x) change(city, x, 0);
    CHECK(row(city) == ordinary);
    SetNetworkOccupantHost(nullptr);
}

// The mod "realistic": the traffic tuning as its rules leave it (`choices`, a mods.conf), read by the simulator. Speeds and
// capacities as shipped.
void TestRoadCurve() {
    using namespace native::mods;
    const auto tuned = [](const char* choices, cSCPropertyHolder& holder) {
        Record shipped;
        shipped.head.assign({'E', 'Q', 'Z', 'B', '1', '#', '#', '#', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
        const std::vector<double> kilometres = {31, 0, 82, 21, 0, 0, 40, 0, 0, 0, 31, 0, 82};
        shipped.properties = {{0x491332e8, kFloat, true, kilometres}, {0xa92356b9, kFloat, true, {0, 1, 1, 1, 2, 0.65, 3, 0.3}}, {0xa92356ba, kFloat, false, {6}},
                              {0xa92356b3, kFloat, true, {1000, 3000, 4000, 100, 0, 0, 2500, 3000, 3000, 3000, 2000, 0, 4000}}};
        const Key key{kExemplarType, 0xe7e2c2db, 0xc9133286};
        RecordSource source;
        source.load = [&](const Key& asked, std::vector<std::uint8_t>& bytes) { return asked == key && (bytes = Encode(shipped), true); };
        source.list = [](std::uint32_t, std::uint32_t) { return std::vector<std::uint32_t>{}; };
        std::map<Key, Record> records = BuildRecords(ParseChoices(choices), source);
        CHECK(records.count(key) == (std::strstr(choices, "realistic=1") ? 1u : 0u));   // the mod off: the file's own record
        for (const Property& p : (records.count(key) ? records[key] : shipped).properties) {
            const std::vector<float> values(p.values.begin(), p.values.end());
            if (p.list) cSCPropertyHelp::SetPropertyValue(&holder, p.id, values);
            else cSCPropertyHelp::SetPropertyValue(&holder, p.id, values[0]);
        }
    };
    const auto near = [](float a, double b) { return std::fabs(a / b - 1) < 1e-5; };
    const CountedClock counted;
    const struct { const char* choices; double slower[5]; float limit; } arms[] = {   // times slower at 0.5, 1, 1.5, 2 and 3 times capacity
        {"realistic=0\nrealistic.commute=8\n", {1, 1, (1 + 1 / 0.65) / 2, 1 / 0.65, 1 / 0.3}, 6},
        {"realistic=1\n", {1, 1 / 0.87, 1 / 0.57, 1 / 0.29, 1 / 0.12}, 15},
        {"realistic=1\nrealistic.commute=8\nrealistic.oldcurve=1\n", {1, 1, (1 + 1 / 0.65) / 2, 1 / 0.65, 1 / 0.3}, 8}};
    std::vector<std::vector<std::uint8_t>> maps[3];
    for (int arm = 0; arm < 3; ++arm) {
        cSCPropertyHolder holder;
        tuned(arms[arm].choices, holder);
        const auto open = [&](HighwayCity& city) {
            CHECK(city.sim.ReadSimulatorTunableValues(&holder) && city.sim.GetTripScale() == arms[arm].limit && city.sim.MutableTunables().longTrip == (arm == 0 ? 6.0f : 7.0f));
            city.sim.MutableTunables().travelTypeEnabled[1] = city.sim.MutableTunables().travelTypeFlag_e95[1] = true;
        };
        for (int load = 0; load < 5; ++load) {
            HighwayCity city(true, {{0, HighwayCity::kWestEast}, {2, HighwayCity::kNorthSouth}});
            open(city);
            city.Start(18);
            const float ratio = std::array{0.5f, 1.0f, 1.5f, 2.0f, 3.0f}[std::size_t(load)];
            city.Road(std::uint32_t(ratio * 1000));
            CHECK(near(city.TripAlongRoad(), 6 * arms[arm].slower[load] / (31 / 0.96)));   // six cells of 16 m at 31 km/h, the bridge's level among them
            auto& station = city.sim.TransitSwitchEntry(77);   // a station and a railway keep the game's curve
            station.traffic = ratio * 10, station.capacity = 10, station.cost = 1;
            city.sim.transitSwitchCostScale = 1;
            CHECK(near(city.sim.TransitSwitchEntryCost(77), arms[0].slower[load]));
            city.sim.AddNetworkInfo(2, 1, 1)->inverseCapacity = 1.0f / 1000;
            city.sim.EdgeDensityEntry(1, 1, 1, false).density = std::uint16_t(ratio * 1000);
            CHECK(near(city.sim.GetTravelTimeRatio(1, 1, 3), arms[0].slower[load]));
        }
        HighwayCity city(true, {{0, HighwayCity::kWestEast}, {2, HighwayCity::kNorthSouth}});   // the published pass: 2,500 on the road, 1,000 on the road across
        open(city);
        city.Start(15);
        city.Road(2500), city.Highway(1000);
        for (int slice = 0; slice < 500 && (slice == 0 || city.sim.CycleState() != 0); ++slice) city.sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
        maps[arm] = {};
        for (int x = 0; x < 16; ++x) {
            auto& column = maps[arm].emplace_back();
            for (int z = 0; z < 16; ++z) column.push_back(city.sim.GetCongestionMap()->GetTractValue(x, z));
        }
        CHECK(maps[arm][6][8] == 157 && maps[arm][8][6] == 1 && maps[arm] == maps[0]);   // heavy and light, in today's colours
        CHECK((city.sim.RoadLoads() == (arm == 0 ? std::array<std::uint32_t, 5>{} : std::array<std::uint32_t, 5>{17, 9, 9, 9, 0})));   // counted with the mod only
        // what the passing cars go by: the load of the walk (2.5 on the road), none on the bridge, and the trip search's road curve
        CHECK(near(city.sim.PeakLoad(6, 8), 2.5) && city.sim.PeakLoad(8, 8) == 0 && city.sim.PeakLoad(-1, 0) == 0);
        for (int load = 0; load < 5; ++load)
            CHECK(near(city.sim.RoadSpeedShare(std::array{0.5f, 1.0f, 1.5f, 2.0f, 3.0f}[std::size_t(load)], 0.15f),
                       std::max(0.15, 1 / arms[arm].slower[load])));
    }
}

// The mod "realistic" on highways: one-lane ramps carry 1,200, and the levels of a bridge have their own cars (T1_HIGHWAY_PLAN B1 - B7).
void TestHighways() {
    using City = HighwayCity;
    const std::map<int, std::uint32_t> overHighway{{2, City::kWestEast | City::kNorthSouth}}, overRoad{{0, City::kWestEast}, {2, City::kNorthSouth}};
    const auto cells = [&](City& c) {   // ramps and crossings away from the roads
        c.Put(1, 1, {{2, 0}}, {{0, 3, 1, 5}}, City::kIntersection);
        c.Put(1, 4, {{2, 0}, {6, 0}}, {{0, 3, 1, 5}}, City::kIntersection);                                   // to an avenue
        c.Put(1, 7, {{12, City::kNorthSouth}}, {{1, 3, 3, 0}, {0, 3, 1, 0}}, City::kIntersection);              // merge
        c.Put(1, 10, {{12, City::kNorthSouth}}, {{1, 3, 3, 0}, {1, 0, 1, 0}}, City::kIntersection);             // exit
        c.Put(1, 13, {{2, 0}}, {{0, 2, 1, 5}, {3, 1, 1, 6}}, City::kIntersection);                             // two ramps
        c.Put(4, 1, {{2, 0}}, {{1, 3, 1, 5}, {3, 1, 1, 5}}, City::kIntersection);                             // a lane each way
        c.Put(8, 1, {{2, 0}}, {{1, 3, 1, 5}, {1, 0, 1, 5}}, City::kIntersection);                             // one lane that parts
        c.Put(14, 1, {{12, City::kNorthSouth}}, {{1, 3, 3, 0}, {0, 2, 1, 6}}, City::kIntersection);             // a ramp over the highway
        c.Put(4, 4, overRoad, {{0, 0, 1, 7}, {0, 2, 1, 7}, {2, 0, 1, 7}, {1, 3, 3, 0}}, City::kIntersection);       // a road over it, with a turn back
        c.Put(14, 4, {{2, City::kWestEast | City::kNorthSouth}}, {{0, 2, 3, 0}, {1, 3, 3, 0}, {0, 3, 1, 0}}, City::kIntersection);     // on one level
        c.Put(14, 7, {{2, City::kWestEast | City::kNorthSouth}}, {{0, 2, 3, 0}, {1, 3, 3, 15}, {0, 3, 1, 15}}, City::kIntersection);   // a gap, a turn
        c.Put(14, 10, {{0, City::kWestEast}}, {{0, 2, 1, 0}, {2, 0, 1, 0}}, City::kIntersection);              // the road at a ramp's end
        c.Put(14, 13, {{2, City::kNorthSouth}}, {{1, 3, 1, 0}});                                              // no intersection's piece
    };
    {
        City on(true, overRoad), off(false, overRoad), other(true, overRoad), kept(true, overRoad);   // the last two: other traffic mods' tuning
        other.sim.MutableTunables().inverse_e58[12] = 1.0f / 3750, kept.sim.MutableTunables().value_bd4 = 0.5f;
        for (City* c : {&on, &off, &other, &kept}) cells(*c), c->Start(0);
        CHECK(1200.0f * on.sim.GetNetworkInfo(1, 1, 1)->inverseCapacity == 1.0f && 1200.0f * off.sim.GetNetworkInfo(1, 1, 1)->inverseCapacity == 0.3f);   // B1
        CHECK(on.sim.HighwayKind(1, 1) == "Highway ramp, 1 lane, 1,200");
        CHECK(on.Capacity(1, 4) == 1200 && off.Capacity(1, 4) == 2500);
        CHECK(on.Capacity(1, 7) == 4000 && on.sim.HighwayKind(1, 7) == "Highway merge" && on.sim.HighwayKind(1, 10) == "Highway exit");   // B4
        CHECK(on.Capacity(1, 13) == 2400 && on.sim.HighwayKind(1, 13) == "2 highway ramps, 1 lane each, 2,400" && on.Capacity(4, 1) == 2400 && on.Capacity(8, 1) == 1200);
        on.sim.GetNetworkInfo(1, 1, 1)->inverseCapacity = 1.0f / 960;   // as near an intersection
        CHECK(on.sim.HighwayKind(1, 1) == "Highway ramp, 1 lane, 960");
        const auto* levels = on.sim.BridgeLevels(14, 1);
        CHECK(on.sim.BridgeLevels(4, 4) && levels && std::lround(1 / (*levels)[0].inverseCapacity) == 1200 && std::lround(1 / (*levels)[1].inverseCapacity) == 4000);
        for (const auto [x, z] : {std::pair(14, 4), std::pair(14, 7), std::pair(14, 10), std::pair(14, 13)})   // B6
            CHECK(!on.sim.BridgeLevels(x, z) && on.sim.HighwayKind(x, z).empty() && on.Capacity(x, z) == off.Capacity(x, z));
        for (int x = 0; x < 16; ++x)
            for (City* c : {&off, &other, &kept})
                for (int z = 0; z < 16; ++z) CHECK(!c->sim.BridgeLevels(x, z) && c->sim.HighwayKind(x, z).empty());
        on.host.network.at({1, 1})->ClearNetworkFlag(City::kIntersection);   // an ordinary piece takes the ramp's place
        on.sim.DoConnectionsChanged(1, 1, 1, 1);
        CHECK(on.Capacity(1, 1) == 4000);
    }
    const CountedClock counted;
    {
        City both(true, overHighway), city(true, overRoad);
        both.Start(15), both.Highway(3000), both.Road(3000);
        CHECK((both.Levels() == std::array<float, 2>{3000, 3000} && both.sim.GetVolumeMap(1)->GetCellValue(8, 8) == 6000));   // B2
        sc4::SetSimGridCity(&city);
        city.host.grids[0x1010] = 40;   // background traffic
        city.Start(15);
        const float background = city.sim.GetBackgroundTraffic(8, 8);
        city.Highway(3000), city.Road(900);
        CHECK((background > 0 && city.Levels() == std::array<float, 2>{900, 3000} && city.sim.GetVolumeMap(1)->GetCellValue(8, 8) == 3900));   // B5
        // B7: a pass in short slices; in each state, before and after the cell's turn, a road edit near by and a reload find the same cars
        // (the third read of the clock ends a slice, so the pass stops often enough at any step the slices before it have taught the loops)
        counted.clock.readStepNs = 400'000;
        std::set<std::pair<std::uint32_t, bool>> seen;
        for (int slice = 0; slice < 2000 && (slice == 0 || city.sim.CycleState() != 0); ++slice, city.sim.WorkOnSimCycle(cSC4LimitTimer(1))) {
            const std::array<float, 2> was = city.Levels();
            if (!seen.emplace(city.sim.CycleState(), was[0] == background).second) continue;
            city.sim.DoConnectionsChanged(10, 8, 10, 8);
            CHECK(city.Levels() == was);
            City again(true, overRoad);
            city.SaveInto(again);
            CHECK(again.Levels() == was);
            sc4::SetCityCellCounts(16, 16);
            sc4::SetSimGridCity(&city);
        }
        counted.clock.readStepNs = counted.wasStep;
        CHECK(seen.count({2, false}) && seen.count({2, true}) && city.sim.CycleState() == 0);
        CHECK(std::fabs(city.sim.PublishedStats()[2].max - 0.9f) < 1e-6f);   // the statistics and accidents go by the fuller level, its capacity too
        CHECK(city.sim.AccidentProneIntersections().size() == 1 && city.sim.AccidentProneIntersections()[0].chance > 0.8f);
        city.Highway(4000);   // B3: the next pass
        CHECK((city.Levels() == std::array<float, 2>{background, 4000 + background}));
    }
    {   // the search pays for the level it is on; the mod off again is as never on
        City on(true, overRoad), never(false, overRoad);
        for (City* c : {&on, &never}) c->Start(18), c->Highway(3000), c->Road(500);
        const float level = on.TripAlongRoad(), one = never.TripAlongRoad();
        CHECK(std::fabs(level - 6 * 1.5f / 31) < 1e-5f);   // the six cells between the two next to the ends
        // without it the bridge is one road at 3,500 of 4,000, and an intersection to the two road cells on each side
        CHECK(std::fabs(one - (1.875f / 82 + (1.5f + 2 * (1 + 0.5f / 0.8f) + 2 * (1 + 0.5f / 0.9f)) / 31)) < 1e-5f);
        CHECK(on.Capacity(7, 8) == 1000 && never.Capacity(7, 8) == 800);
        City off(false, overRoad);
        on.SaveInto(off);
        CHECK(off.TripAlongRoad() == one && off.sim.GetVolumeMap(1)->GetGridData() == never.sim.GetVolumeMap(1)->GetGridData());
        for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) CHECK(off.sim.GetCapacity(1, x, z) == never.sim.GetCapacity(1, x, z));
    }
    std::vector<float> trips[2];   // later trips from a source see its own traffic on the level
    for (const bool batches : {false, true}) {
        City city(true, overRoad, batches);
        FakeLot& home = city.lots.emplace_back();
        home.rect = {4, 7, 4, 7};
        city.host.lots[0][{4, 7}] = &home;
        city.host.listed.push_back(&home);
        for (int n = 0; n < 3; ++n) {
            cSC4TripData& trip = home.trips.emplace_back();
            trip.count = 150;
            trip.index = std::uint8_t(n);
        }
        FakeLot& jobs = city.lots.emplace_back();
        jobs.rect = {12, 7, 12, 7};
        city.host.lots[0][{12, 7}] = &jobs;
        cSC4TrafficSimulator::SetTripCapacity(&jobs.props, 0, 5000);
        city.sim.DoPostCityInit();
        cSC4TrafficSimulator::SetTripCapacity(&jobs.props, 3, 5000);
        city.sim.MutableTunables().travelTypeFlag_e95[4] = true;
        city.sim.MutableTunables().inverseMaximumSpeed[4].fill(1.0f / 31);
        for (std::uint8_t index : {0, 1}) {
            cSC4TripData& truck = home.trips.emplace_front();
            truck.type = 3;
            truck.index = index;
            truck.count = 150;
        }
        city.sim.CellTripFlags().Set(13, 8, 9);
        ++city.sim.ConnectionCounts()[0];
        ++city.sim.ConnectionCounts()[3];
        std::uint32_t was = 0;
        for (int calls = 0; calls < 2000 && !(was == 18 && city.sim.CycleState() != 18); ++calls) was = city.sim.CycleState(), city.sim.DoDailySimulation();
        CHECK(was == 18);
        for (const cSC4TripData& trip : home.trips) {
            if (trip.type == 3) CHECK(trip.kind == 3 && (trip.extra & 0x10));
            trips[batches].push_back(trip.distance);
        }
        for (const float cars : city.Levels()) trips[batches].push_back(cars);
    }
    CHECK(trips[0] == trips[1] && trips[0].size() == 7 && trips[0][5] >= 600 && trips[0][6] == 0);
}

void TestTruckLoad() {
    const std::map<int, std::uint32_t> bridge{{0, HighwayCity::kWestEast}, {2, HighwayCity::kNorthSouth}};
    const std::vector<std::uint8_t> truck{4, 4, 8, 0x44, 8, 0xaa, 0xaa};
    const auto apply = [&](HighwayCity& city) {
        city.sim.ApplyRoute(truck, 1, SC4RectInt32{3, 8, 3, 8}, 13, 8, 0, 3);
    };
    const auto load = [](HighwayCity& city) { return city.sim.GetVolumeMap(1)->GetCellValue(8, 8); };
    const auto endRound = [](HighwayCity& city) {
        for (int slice = 0; slice < 500 && city.sim.CycleState() != 0; ++slice)
            city.sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
        CHECK(city.sim.CycleState() == 0);
    };
    for (bool realistic : {false, true}) {
        HighwayCity city(realistic, bridge);
        city.Start(15);
        city.sim.SetSwitchIdAt(6, 8, 21);
        city.sim.TransitSwitchEntry(21).toll = 1;
        apply(city);
        CHECK(load(city) == (realistic ? 2 : 1));
        CHECK(city.sim.GetTrafficEdgeDensity(8, 8, 4, false).current[2] == 1);
        CHECK(city.sim.TransitSwitchEntry(21).traffic == 1);
        if (realistic) {
            CHECK((city.Levels() == std::array<float, 2>{2, 0}));
            city.sim.DoConnectionsChanged(10, 8, 10, 8);
            CHECK((city.Levels() == std::array<float, 2>{2, 0}));
        }
        endRound(city);
        city.host.budgetDay = 1;
        city.sim.DoDailySimulation();
        CHECK(city.host.tollIncome == 1);
    }

    // A save made with either weight reloads during the same round with the other weight.
    for (const float before : {1.0f, 2.0f}) {
        HighwayCity city(true, bridge);
        city.host.truckWeight = before;
        city.Start(15);
        apply(city);
        HighwayCity changed(true, bridge);
        changed.host.truckWeight = 3 - before;
        city.SaveInto(changed);
        CHECK(load(changed) == before);
        CHECK((changed.Levels() == (before == 1 ? std::array<float, 2>{2, 0} : std::array<float, 2>{2, 1})));
        endRound(changed);
        CHECK(load(changed) == 0);
        CHECK((changed.Levels() == std::array<float, 2>{0, 0}));
        apply(changed);
        CHECK(load(changed) == 3 - before);
    }

    HighwayCity city(true, bridge);
    FakeLot& source = city.lots.emplace_back();
    city.host.listed.push_back(&source);
    auto& freight = source.trips.emplace_back();
    freight.kind = freight.type = 3;
    freight.count = 3;
    freight.distance = 2;
    freight.route = truck;   // nine road cells, one way, for each of three trucks
    auto& car = source.trips.emplace_back();
    car.kind = 3;
    car.count = 2;
    car.route = {1, 4, 8, 0x41, 2, 0x0a};   // three car cells out
    car.routeReversed = {1, 6, 8, 0x41, 1, 0x00};   // two car cells back
    auto& failed = source.trips.emplace_back();
    failed.kind = 5;
    failed.type = 3;
    failed.count = 1;
    city.Start(18);
    city.sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
    std::FILE* file = std::tmpfile();
    CHECK(file);
    if (!file) return;
    city.sim.ReportTruckLoad(file, "hand");
    std::rewind(file);
    char line[256]{};
    CHECK(std::fgets(line, sizeof line, file));
    std::fclose(file);
    CHECK(std::strstr(line, "truckload hand: car_cells=10 truck_cells=27 trucks=3"));
    CHECK(std::strstr(line, "freight_minutes=24.000 freight_trips=4"));   // (3 x 2 + 90) / 4
}

// Kit verb shopprobe: its report, and the value of `key=` on the first line that starts with `line`.
struct ShopReport {
    std::string text;
    ShopReport(cSC4TrafficSimulator& sim, bool check = false, bool kept = false) {
        std::FILE* file = std::tmpfile();
        sim.ReportShopProbe(file, "t", check, 10, kept);
        text.assign(std::size_t(std::ftell(file)), 0);
        std::rewind(file);
        CHECK(std::fread(text.data(), 1, text.size(), file) == text.size());
        std::fclose(file);
    }
    double At(const std::string& line, const std::string& key) const {
        const std::size_t from = text.find("shopprobe t " + line);
        const std::size_t at = from == std::string::npos ? from : text.find(" " + key + "=", from);
        if (at == std::string::npos || at > text.find('\n', from)) return -1e9;
        return std::atof(text.c_str() + at + key.size() + 2);
    }
};

// A home or a shop beside a hand-made road, in the city's lot list.
template <class City> FakeLot& ListedLot(City& city, int x, int z) {
    city.lots.emplace_back();
    FakeLot& lot = city.lots.back();
    lot.rect = {x, z, x, z};
    lot.road = true;
    city.host.lots[0][{x, z}] = &lot;
    city.host.listed.push_back(&lot);
    return lot;
}
template <class City> void Shop(City& city, int x, int z, std::uint16_t workers) { ListedLot(city, x, z).people = {{0x3110, workers}}; }
// `drivers` who drive to work, along `route` and back the same way.
template <class City> void Drivers(City& city, int x, int z, std::uint32_t drivers, std::vector<std::uint8_t> route) {
    cSC4TripData trip;
    trip.count = drivers;
    trip.kind = 3;
    trip.flags = 1;
    trip.extra = 2;
    trip.route = std::move(route);
    ListedLot(city, x, z).trips.push_back(trip);
}

// Car roads by hand on a RouteCity, in place of its streets.
struct Lanes {
    RouteCity& city;
    std::set<std::tuple<int, int, int>> in{}, out{};
    void Road(int x0, int z0, int x1, int z1, bool twoWay) {
        const int dx = (x1 > x0) - (x1 < x0), dz = (z1 > z0) - (z1 < z0);
        const int side = dx < 0 ? 0 : dz < 0 ? 1 : dx > 0 ? 2 : 3;
        for (int x = x0, z = z0; x != x1 || z != z1; x += dx, z += dz)
            for (int back = 0; back < (twoWay ? 2 : 1); ++back) {
                out.insert({back ? x + dx : x, back ? z + dz : z, back ? side ^ 2 : side});
                in.insert({back ? x : x + dx, back ? z : z + dz, back ? side : side ^ 2});
            }
    }
    void Build() {
        for (int x = 0; x < RouteCity::kSize; ++x)
            for (int z = 0; z < RouteCity::kSize; ++z) {
                unsigned mask = 0;
                for (int e = 0; e < 4; ++e)
                    for (int w = 0; w < 4; ++w)
                        if (e != w && in.count({x, z, e}) && out.count({x, z, w})) mask |= 1u << (w + 4 * e);
                city.sim.CellConnections(x, z).masks[1] = std::uint16_t(mask);
                if (mask) city.sim.AddNetworkInfo(1, x, z)->inverseCapacity = 0.001f;
            }
    }
};

void TestShopProbe() {
    {   // a one-way ring: a shop just behind the home is all the way round, and the way back from it is another, short one
        RouteCity city(false);
        Lanes lanes{city};
        lanes.Road(4, 4, 10, 4, false), lanes.Road(10, 4, 10, 10, false), lanes.Road(10, 10, 4, 10, false), lanes.Road(4, 10, 4, 4, false);
        lanes.Build();
        Shop(city, 6, 3, 10);
        Drivers(city, 8, 3, 100, {1, 8, 4, 0x41, 2, 0x0a});   // 3 cells to work
        const ShopReport report(city.sim);
        CHECK(report.At("city", "commutercells") == 600 && report.At("run=all", "trips") == 30);
        CHECK(report.At("run=all", "cellsthere") == 23 && report.At("run=all", "cellsback") == 3 && report.At("run=all", "added") == 130);
        const ShopReport check(city.sim, true);
        CHECK(check.At("check", "trips") == 1 && check.At("check", "legal") == 1 && check.At("check", "sameshop") == 1 &&
              check.At("check", "sameroad") == 0 && check.At("check", "tile") == 8);
    }
    {   // the nearest shop and the nearest centre (a block with many more shop workers), and a turn not allowed after the one before
        RouteCity city(false);
        Lanes lanes{city};
        lanes.Road(1, 8, 30, 8, true), lanes.Road(6, 8, 6, 10, true), lanes.Road(6, 10, 10, 10, true), lanes.Road(10, 10, 10, 8, true);
        lanes.Build();
        Shop(city, 12, 7, 10);
        Shop(city, 27, 7, 500);
        Drivers(city, 3, 7, 1000, {1, 3, 8, 0x41, 2, 0x0a});
        Drivers(city, 3, 20, 10, {1, 3, 8, 0x41, 2, 0x0a});   // no road at this home: nothing in reach
        Drivers(city, 19, 7, 0, {1, 19, 8, 0x41, 1, 0x02});   // nobody drives here: its tile uses no route, and the check takes none
        const ShopReport open(city.sim);
        CHECK(open.At("city", "centres") == 1 && open.At("city", "centrejobs") == 500);
        CHECK(open.At("run=all", "cellsthere") == 17.5 && open.At("run=all", "cellsback") == 17.5);   // 10 and 25 cells
        CHECK(open.At("run=all", "noshophomes") == 1 && open.At("run=all", "noshopdrivers") == 10 && open.At("run=all", "nocentrehomes") == 1);
        const std::vector<std::uint8_t> straight{1, 3, 8, 0x41, 9, 0xaa, 0xaa, 0x02};
        int x = 0, z = 0;
        CHECK(!city.sim.TurnsAgainstRule(straight, x, z));
        bool unchecked = false;   // a jump from (4,8) to (12,8): the side (12,8) was entered through is not known
        CHECK(!city.sim.TurnsAgainstRule({1, 3, 8, 0x41, 1, 0x02, 1, 12, 8, 0x41, 2, 0x0a}, x, z, &unchecked) && unchecked);
        city.sim.CellConnections(8, 8).priorCar[0] &= std::uint16_t(~(1u << (4 * 2 + 0)));   // no straight on after straight on
        CHECK(city.sim.ConfirmRoute(straight) && city.sim.TurnsAgainstRule(straight, x, z) && x == 8 && z == 8);
        const ShopReport turned(city.sim);
        CHECK(turned.At("run=all", "cellsthere") == 21.5);   // both round by the side road
        const ShopReport check(city.sim, true);
        CHECK(check.At("check", "trips") == 1 && check.At("check", "legal") == 1 && check.At("check", "turnfail") == 0 &&
              check.At("check", "sameroad") == 1);
        // the 8x8 tile's one home sends all of its shoppers to one goal, the shop: 14 cells as with every home, 15 empty ones miss
        CHECK(turned.At("run=8x8", "cellsthere") == 14 && turned.At("compare=8x8", "busycells") == 29 &&
              turned.At("compare=8x8", "within") == 14 && turned.At("compare=8x8", "worst") == 300 &&
              turned.At("compare=8x8", "at") == 13 && turned.At("compare=8x8", "sample") == 0);
        CHECK(turned.At("city", "commuterover") == 3 && turned.At("run=all", "newover") == 0);
        // by turns: this home takes the shop, the round after the centre (29 cells), and the mean of the two is every home's load
        CHECK(turned.At("run=turns0", "cellsthere") == 14 && turned.At("run=turns1", "cellsthere") == 29);
        CHECK(turned.At("compare=turnsmean", "worst") == 0 && turned.At("compare=turnsmean", "weightedshare") == 100);
        CHECK(turned.At("compare=8x8", "weightedshare") == 65.1 && turned.At("compare=8x8", "heavy") == 0);
    }
    {   // a bridge: the shoppers cross it on the road's level, the commuters on the highway's, and neither counts for the other
        HighwayCity city(true, {{0, HighwayCity::kWestEast}, {2, HighwayCity::kNorthSouth}});
        city.Start(0);
        Shop(city, 12, 7, 10);
        Drivers(city, 4, 7, 2000, {1, 1, 1, 0x41, 1, 0x02});   // their way to work is off the roads
        // 4,000 cars southward from a lot north of the bridge, on its cell first: the highway's level, which takes as many, then a road cell
        Drivers(city, 8, 2, 2000, {1, 8, 8, 0x41, 1, 0x03});
        const ShopReport report(city.sim);
        CHECK(report.At("run=all", "cellsthere") == 9 && report.At("city", "commuterover") == 1);
        CHECK(report.At("run=all", "newover") == 9);   // 1,200 shoppers on a road for 1,000
        CHECK(report.At("compare=turnsmean", "heavy") == 9 && report.At("compare=turnsmean", "heavywithin") == 9);
    }
    {   // in the middle of a round: what the city saves and what the search goes on with are as if the probe had not been called
        std::uint64_t print[2] = {};
        for (const bool probe : {false, true}) {
            RouteCity city(false);
            city.Fill(1);
            for (int x = 1; x < RouteCity::kSize; x += 6) Shop(city, x, 2, 20);
            for (FakeLot* home : city.host.listed) home->road = true;
            city.Round();
            city.sim.SetUnitsPerSlice(1);
            city.ToSearches(true);
            const std::uint64_t before = city.Fingerprint();
            const auto save = [&] { return ThroughFile([&](auto& os) { return city.sim.Write(os); }); };
            if (probe) {
                const std::vector<std::uint8_t> bytes = save();
                const ShopReport report(city.sim), check(city.sim, true);
                CHECK(report.At("city", "drivinghomes") > 20 && report.At("run=all", "trips") > 0 && check.At("check", "trips") > 10);   // one for each tile
                CHECK(check.At("check", "legal") == check.At("check", "trips") && check.At("check", "sameshop") == check.At("check", "trips"));
                CHECK(city.Fingerprint() == before && save() == bytes);
            }
            city.Round();
            print[probe] = city.Fingerprint();
        }
        CHECK(print[0] == print[1]);
    }
}

// ---- the shoppers of the mod "realistic" (T1_SHOP3_PLAN.md section 7) ----------------------------------------------------------

// Shoppers on a RouteCity, `perTen` trips for ten who drive to work, and the commuters by car. Before the lots are added.
void ShoppersOn(RouteCity& city, float perTen, int groups) {
    city.host.shoppers = perTen;
    city.host.shopGroups = groups;
    city.sim.MutableTunables().values_f28[0] = 1000.0f;
    city.Parking(0);
    city.sim.AddNetworkInfo(1, 20, 10)->inverseCapacity = 1.0f / 70.0f;   // the toll booth's road, as a city's has one
}
// The places of work as a city's are from one round to the next: in its lot list, and with their jobs freed each round.
void Places(RouteCity& city) {
    for (FakeLot& lot : city.lots)
        if (cSC4TrafficSimulator::GetTripCapacity(&lot.props, 0) > 0) city.host.lots[1][{lot.rect.x0, lot.rect.z0}] = &lot;
}
// The shops, and the places of work.
void Shops(RouteCity& city) {
    Places(city);
    for (int x = 1; x < RouteCity::kSize; x += 6) Shop(city, x, 2, std::uint16_t(x == 19 ? 500 : 20));
}
// From the end of a round's searches through the next step 0.
void Step0(cSC4TrafficSimulator& sim) {
    for (int i = 0; i < 2000 && sim.CycleState() != 0; ++i) sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
    CHECK(sim.CycleState() == 0);
    sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
}
float RoadCars(cSC4TrafficSimulator& sim) {
    float cars = 0;
    for (const auto& column : sim.GetVolumeMap(1)->GetGridData())
        for (float v : column) cars += v;
    return cars;
}

// Three rounds with changing jams: the table is the kept ways put on anew, and the roads carry each shopper once.
void TestShoppersRounds() {
    RouteCity city(false);
    ShoppersOn(city, 3, 2);
    city.Fill(1);
    Shops(city);
    double ways = 0;
    int changed = 0;
    for (int round = 0; round < 3; ++round) {
        city.Round();
        Step0(city.sim);
        const ShopReport report(city.sim, false, true);
        CHECK(report.At("kept", "differing") == 0 && report.At("kept", "cells") > 50 && report.At("kept", "trips") > 100);
        CHECK(report.At("kept", "carcells") == report.At("kept", "waycells") && double(RoadCars(city.sim)) == report.At("kept", "carcells"));
        changed += report.At("kept", "ways") != ways;
        ways = report.At("kept", "ways");
        int n = 0;
        for (FakeLot* home : city.host.listed)
            if (!home->trips.empty() && n++ % 3 == round) home->trips.front().count += 15;
    }
    CHECK(changed == 3);
}

// A road, a shop and a home torn down, and a home abandoned: their cars are gone at the next round, and road and shop are
// replaced by a new way. The lots leave without a lot message, as one under a new road does.
void TestShoppersTornDown() {
    RouteCity city(false);
    ShoppersOn(city, 100, 1000000);
    const auto roads = [&](bool whole) {
        Lanes lanes{city};
        if (whole) {
            lanes.Road(1, 8, 30, 8, true);
        } else {
            lanes.Road(1, 8, 9, 8, true);
            lanes.Road(11, 8, 30, 8, true);
        }
        lanes.Road(8, 8, 8, 10, true), lanes.Road(8, 10, 16, 10, true), lanes.Road(16, 10, 16, 8, true);
        lanes.Build();
    };
    roads(true);
    city.AddPlace(29, 7, 1000);
    Shop(city, 12, 7, 10);
    Shop(city, 27, 7, 500);
    city.AddHome(3, 7, 10).road = true;
    city.AddHome(19, 7, 10).road = true;
    const auto cars = [&](int x, int z) { return city.sim.GetVolumeMap(1)->GetCellValue(x, z); };
    const auto next = [&] { city.Round(); Step0(city.sim); };
    next();
    // 100 shoppers a home, half to each goal, there and back
    CHECK(cars(10, 8) == 200 && cars(24, 8) == 200 && cars(8, 9) == 0);
    city.sim.DoConnectionsChanged(10, 8, 10, 8);
    roads(false);
    next();
    CHECK(cars(5, 8) == 0 && cars(24, 8) == 100);   // the first home's ways led through the gap
    next();
    CHECK(cars(8, 9) == 200 && cars(24, 8) == 200);
    city.Bulldoze(12, 7);
    next();
    CHECK(cars(8, 9) == 100 && cars(14, 8) == 0);   // the ways that ended there
    next();
    CHECK(cars(8, 9) == 200 && cars(24, 8) == 400);   // the one shop left takes both halves, as a centre
    city.Bulldoze(3, 7);
    next();
    CHECK(cars(8, 9) == 0 && cars(24, 8) == 200);
    CHECK(ShopReport(city.sim, false, true).At("kept", "differing") == 0);
    CHECK(city.sim.ShopperLine(27, 7) == "Shoppers by car: about 100" && city.sim.ShopperLine(19, 7).empty());
    city.host.lots[0][{19, 7}]->livable = false;   // abandoned: it still stands
    next();
    CHECK(cars(24, 8) == 0 && city.sim.ShopperLine(27, 7).empty());
}

// A way over a bridge, one with no known side, one road both ways and two one-way routes: the same volume, level and directions
// as the same number of commuters on them. The shoppers pay no toll, take no job and are no commuters.
void TestShoppersRoads() {
    const std::map<int, std::uint32_t> bridge{{0, HighwayCity::kWestEast}, {2, HighwayCity::kNorthSouth}};
    const std::vector<std::uint8_t> road{1, 4, 8, 0x41, 8, 0xaa, 0xaa}, jump{1, 4, 8, 0x41, 1, 0x02, 1, 10, 8, 0x41, 2, 0x0a},
        turning{1, 6, 8, 0x41, 4, 0xfa}, south{1, 8, 4, 0x41, 8, 0xff, 0xff};
    struct Way { std::vector<std::uint8_t> there, back; SC4RectInt32 home, shop; std::uint32_t trips; };
    const std::vector<Way> ways{{road, {}, {3, 8, 3, 8}, {13, 8, 13, 8}, 40000},
                                {jump, {}, {3, 8, 3, 8}, {13, 8, 13, 8}, 40000},
                                {turning, south, {5, 8, 5, 8}, {8, 11, 8, 11}, 300},
                                {south, road, {8, 3, 8, 3}, {8, 13, 8, 13}, 70}};
    HighwayCity shoppers(true, bridge), commuters(true, bridge);
    shoppers.host.shoppers = 3;
    std::list<FakeLot> shops;
    for (const Way& way : ways) {
        FakeLot& shop = shops.emplace_back();
        shop.rect = way.shop;
        shop.people = {{0x3110, 10}};
        shoppers.host.places.push_back(&shop);
    }
    for (HighwayCity* city : {&shoppers, &commuters}) {
        city->Start(0);
        city->sim.SetSwitchIdAt(6, 8, 21);
        city->sim.TransitSwitchEntry(21).toll = 1;
    }
    std::uint32_t at = 0;
    for (const Way& way : ways) {
        FakeLot& home = shoppers.lots.emplace_back();
        home.rect = way.home;
        home.rect.x0 += int(at), home.rect.x1 += int(at);   // one entry for each way
        shoppers.host.places.push_back(&home);
        shoppers.sim.SetShopWayForTest(home.rect, way.shop, way.shop.x0, way.shop.z0, way.there, way.back, way.trips);
        ++at;
    }
    Step0(shoppers.sim);
    Step0(commuters.sim);
    at = 0;
    for (const Way& way : ways) {
        SC4RectInt32 home = way.home;
        home.x0 += int(at), home.x1 += int(at);
        commuters.sim.ApplyRoute(way.there, way.trips, home, way.shop.x0, way.shop.z0, way.back.empty() ? 2 : 0, 1);
        if (!way.back.empty()) commuters.sim.ApplyRoute(way.back, way.trips, home, way.shop.x0, way.shop.z0, 1, 1);
        ++at;
    }
    int differing = 0, stopped = 0;
    for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z) {
            differing += shoppers.sim.GetVolumeMap(1)->GetCellValue(x, z) != commuters.sim.GetVolumeMap(1)->GetCellValue(x, z);
            for (const bool evening : {false, true}) {
                const auto &a = shoppers.sim.GetTrafficEdgeDensity(x, z, 1, evening), &b = commuters.sim.GetTrafficEdgeDensity(x, z, 1, evening);
                for (int k = 0; k < 16; ++k) differing += a.current[k] != b.current[k], stopped += a.current[k] == 0xffff;
            }
        }
    CHECK(differing == 0 && stopped > 0 && RoadCars(shoppers.sim) > 400000);
    CHECK(shoppers.Levels() == commuters.Levels() && shoppers.Levels()[0] > 0 && shoppers.Levels()[1] > 0);
    // no toll, no job, no commuter: to the round's end and its bill
    CHECK(commuters.sim.TransitSwitchEntry(21).traffic > 0 && shoppers.sim.TransitSwitchEntry(21).traffic == 0);
    for (HighwayCity* city : {&shoppers, &commuters}) {
        for (int i = 0; i < 500 && city->sim.CycleState() != 0; ++i) city->sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
        city->host.budgetDay = 1;
        city->sim.DoDailySimulation();
    }
    CHECK(commuters.host.tollIncome > 0 && shoppers.host.tollIncome == 0);
    for (std::uint32_t n : shoppers.sim.CommutersAttempted()) CHECK(n == 0);
    for (FakeLot& shop : shops) CHECK(RouteCity::Used(shop) == 0);
}

// 100 homes of one to five drivers: 0.3 trips a driver in all. Car pools change the cars on the road and not the table.
void TestShoppersSmallHomes() {
    RouteCity city(false);
    ShoppersOn(city, 3, 1000000);
    for (int x = 2; x < RouteCity::kSize; x += 8)
        for (int z = 1; z < RouteCity::kSize; z += 8) city.AddPlace(x, z, 100);
    Places(city);
    for (int x = 1; x < RouteCity::kSize; x += 6) Shop(city, x, 2, 20);
    int homes = 0, drivers = 0;
    for (int x = 1; x < RouteCity::kSize; x += 2)
        for (int z = 1; z < RouteCity::kSize && homes < 100; z += 2) {
            if (x % 4 != z % 4) continue;
            drivers += 1 + homes % 5;
            city.AddHome(x, z, std::uint32_t(1 + homes++ % 5));
        }
    CHECK(homes == 100 && drivers == 300);
    city.Round();
    Step0(city.sim);
    const ShopReport open(city.sim, false, true);
    CHECK(std::fabs(open.At("kept", "trips") - 0.3 * drivers) <= 10 && open.At("kept", "noshop") == 0);
    CHECK(open.At("kept", "carcells") == open.At("kept", "waycells"));
    for (const bool carpool : {true, false}) {
        city.host.carpool = carpool;
        city.Round();
        Step0(city.sim);
        const ShopReport report(city.sim, false, true);
        CHECK(report.At("kept", "counts") == open.At("kept", "counts") && report.At("kept", "ways") == open.At("kept", "ways"));
        CHECK(report.At("kept", "differing") == 0 && double(RoadCars(city.sim)) == report.At("kept", "carcells"));
        CHECK(carpool ? report.At("kept", "carcells") < 0.95 * report.At("kept", "waycells")
                      : report.At("kept", "carcells") == open.At("kept", "carcells"));
    }
}

// Saved in the middle of the map pass, and in step 18: load and save at once writes what it writes without shoppers; loaded twice
// and played for two rounds, both are equal, and no way from the moment of loading is left.
void TestShoppersSaved() {
    CountedClock counted;
    for (const bool mapPass : {true, false}) {
        RouteCity from(false);
        ShoppersOn(from, 3, 1000);
        from.Fill(1);
        Shops(from);
        from.Round();
        Step0(from.sim);
        from.Round();
        if (mapPass) {
            for (int i = 0; i < 100 && from.sim.CycleState() != 2; ++i) from.sim.WorkOnSimCycle(cSC4LimitTimer::Unlimited());
            const float full = RoadCars(from.sim);
            counted.clock.readStepNs = 1'000'000;
            for (int i = 0; i < 5000 && from.sim.CycleState() == 2 && RoadCars(from.sim) == full; ++i)
                from.sim.WorkOnSimCycle(cSC4LimitTimer(0));
            counted.clock.readStepNs = counted.wasStep;
            CHECK(from.sim.CycleState() == 2 && RoadCars(from.sim) > 0 && RoadCars(from.sim) < full);
        } else {
            Step0(from.sim);
            from.sim.SetUnitsPerSlice(1);
            from.ToSearches(true);
        }
        std::vector<std::uint8_t> written[2];
        std::uint64_t print[2] = {};
        double ways[2] = {};
        for (const int copy : {0, 1, 2}) {   // 2: without shoppers
            RouteCity city(false, &from);
            ShoppersOn(city, copy == 2 ? 0.0f : 3.0f, 1000);
            city.Fill(1);
            Shops(city);
            city.Load(from);
            const auto bytes = ThroughFile([&](auto& os) { return city.sim.Write(os); });
            if (copy == 2) {
                CHECK(bytes == written[0]);
                continue;
            }
            written[copy] = bytes;
            counted.clock.readStepNs = 1'000'000;   // a day that ends at once: only the search after loading
            city.sim.DoDailySimulation();
            counted.clock.readStepNs = counted.wasStep;
            const ShopReport loaded(city.sim, false, true);
            CHECK(loaded.At("kept", "homes") > 50 && loaded.At("kept", "ways") > 0);
            city.Round();
            city.Round();
            const ShopReport report(city.sim, false, true);
            CHECK(report.At("kept", "differing") == 0 && report.At("kept", "oldest") > loaded.At("kept", "round") && report.At("kept", "homes") > 50);
            print[copy] = city.Fingerprint();
            ways[copy] = report.At("kept", "ways");
        }
        CHECK(written[0] == written[1] && print[0] == print[1] && ways[0] == ways[1]);
    }
}

// Traffic on Several Cores, one core and four: each table is its own ways put on anew; on the same frozen roads, the same ways.
void TestShoppersCores() {
    double ways[2] = {};
    int run = 0;
    for (const std::size_t threads : {1, 4}) {
        jobs::JobSystem pool(threads);
        jobs::SetParallelPool(&pool);
        RouteCity from(true), city(true);
        for (RouteCity* c : {&from, &city}) {
            ShoppersOn(*c, 3, 2);
            c->Fill(3);
            Shops(*c);
        }
        for (int round = 0; round < 3; ++round) {
            from.Round();
            Step0(from.sim);
            CHECK(ShopReport(from.sim, false, true).At("kept", "differing") == 0);
        }
        city.Load(from);
        city.sim.DoDailySimulation();   // every home searches on the roads as loaded
        const ShopReport report(city.sim, false, true);
        CHECK(report.At("kept", "differing") == 0 && report.At("kept", "homes") > 50);
        ways[run++] = report.At("kept", "ways");
        jobs::SetParallelPool(nullptr);
    }
    CHECK(ways[0] == ways[1]);
}

int main() {
    TestRouteSearches();
    TestParking();
    Host host;
    cRZRandom random(12345);
    cSC4TrafficSimulator sim(&host, &random);
    CHECK(sim.GetSimulatorType() == 0x88027f0d);
    CHECK(sim.GetGZCLSID() == 0x6990c1aa);

    // ---- cell set
    CellSet set;
    CHECK(set.Insert(5) && set.Insert(9) && set.Insert(7) && !set.Insert(5));
    CHECK(set.Erase(5) && !set.Erase(5) && set.Size() == 2 && set.Contains(9) && set.Contains(7));

    // ---- network info grid
    sim.InitGrid(8, 8);
    CHECK(sim.GetNetworkInfo(1, 2, 3) == nullptr);
    NetworkInfo* a = sim.AddNetworkInfo(1, 2, 3);
    a->inverseCapacity = 0.25f;
    a->connectionCount = 3;
    CHECK(sim.AddNetworkInfo(1, 2, 3) == a);
    CHECK(sim.GetCapacity(1, 2, 3) == 4.0f);
    CHECK(sim.GetConnectionCount(1, 2, 3) == 3);
    CHECK(sim.GetCapacity(2, 2, 3) == 0.0f && sim.GetConnectionCount(2, 2, 3) == 0);
    sim.AddNetworkInfo(2, 2, 3);
    sim.RemoveNetworkInfo(1, 2, 3);
    CHECK(sim.GetNetworkInfo(1, 2, 3) == nullptr && sim.GetNetworkInfo(2, 2, 3) != nullptr);
    CHECK(sim.GetNetworkInfo(1, -1, 0) == nullptr && sim.GetNetworkInfo(1, 99, 0) == nullptr);

    // ---- tunables from an exemplar
    cSCPropertyHolder exemplar;
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0x491332e6, 2.5f);
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0x491332e7, std::vector<float>{60.0f, 0.0f, 30.0f});   // travel type 0
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0x6a84493e, std::vector<float>{1.0f, 2.0f});
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0xa92356b9, std::vector<float>{0.0f, 1.0f, 2.0f, 4.0f});  // congestion curve points (0,1) (2,4)
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0xa92356be, std::vector<float>{2.0f, 3.0f});
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0x4953e8a3, std::vector<std::uint8_t>{10, 20, 70});
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0x4953e8a4, std::vector<std::uint8_t>{30, 30, 40});
    CHECK(!sim.ReadSimulatorTunableValues(nullptr));
    CHECK(sim.ReadSimulatorTunableValues(&exemplar));
    const TrafficTunables& t = sim.Tunables();
    CHECK(t.value_bcc == 2.5f);
    // 60 km/h at 16 m cells: 62.5 cells per minute, less one bit: the original multiplies by the float 1000 / 60
    // (Windows 0x00716bf9)
    const float perMinute = (60.0f * 16.666666f) / 16.0f;
    CHECK(perMinute < 62.5f && perMinute > 62.4999f);
    CHECK(t.cellsPerMinute[0][0] == perMinute && t.inverseMaximumSpeed[0][0] == 1.0f / perMinute);
    CHECK(t.cellsPerMinute[0][1] == 0.0f && t.inverseMaximumSpeed[0][1] == FLT_MAX);
    CHECK(t.inverseMaximumSpeed[0][2] == 1.0f / (30.0f * 1000.0f / 60.0f / 16.0f));
    CHECK(t.inverseMaximumSpeed[0][3] == FLT_MAX && t.inverseMaximumSpeed[4][0] == FLT_MAX);
    CHECK(t.budgetScale[0] == 1.0f && t.budgetScale[1] == 2.0f && t.budgetScale[2] == 0.0f);
    CHECK(t.backgroundTrafficWeights[0] == 2.0f && t.backgroundTrafficWeights[1] == 3.0f && t.backgroundTrafficWeights[2] == 1.0f);
    std::vector<SC4Point> pts;
    sim.CongestionToInverseSpeedCurve().GetResponseCurveData(pts);
    CHECK(pts.size() == 2 && pts[0].y == 1.0f && pts[1].y == 0.25f);   // y values are stored reciprocal
    CHECK(t.value_eb0 == 255.0f / (0.25f - 1.0f));
    std::vector<SC4Percentage> pct;
    sim.GetTravelStrategyPercentages(0, pct);
    CHECK(pct.size() == 3 && std::fabs(pct[0].value - 0.10f) < 1e-6f && std::fabs(pct[2].value - 0.70f) < 1e-6f);
    sim.GetTravelStrategyPercentages(1, pct);
    CHECK(std::fabs(pct[2].value - 0.40f) < 1e-6f);
    // default funding curve (0, 0.02) (100, -0.01) (120, -0.04) since the exemplar has none
    CHECK(std::fabs(sim.FundingCurve().GetOutputValue(100.0f) + 0.01f) < 1e-6f);
    CHECK(t.accidentDurationSeconds == 10.0f && t.accidentIntervalSeconds == 60.0f && t.railAccidentChance == 1.0f);
    // the commercial traffic map's scale: 0.128 unless the exemplar sets 0x0caaaeb8 (Windows 0x00716ae0)
    CHECK(t.commercialTrafficScale == 0.128f);
    cSCPropertyHelp::SetPropertyValue(&exemplar, 0x0caaaeb8, 0.25f);
    CHECK(sim.ReadSimulatorTunableValues(&exemplar) && sim.Tunables().commercialTrafficScale == 0.25f);

    // ordinances adjust wealth classes 1..3 (clamped to 0..100)
    host.ordinances = {{5, 5, 5, 0, 0, 0, 0, 0, 0}, {-100, 200, 0, 0, 0, 0, 0, 0, 0}};
    sim.UpdateTravelStrategies(&exemplar);
    sim.GetTravelStrategyPercentages(1, pct);
    CHECK(std::fabs(pct[0].value - 0.0f) < 1e-6f);        // 30 + 5 - 100 -> 0
    CHECK(std::fabs(pct[1].value - 1.0f) < 1e-6f);        // 30 + 5 + 200 -> 100
    CHECK(std::fabs(pct[2].value - 0.45f) < 1e-6f);
    host.ordinances.clear();

    // ---- travel time ratio and edge densities
    CHECK(sim.GetTravelTimeRatio(2, 3, 1) == 1.0f);   // travel type not affected by traffic -> 1
    sim.MutableTunables().travelTypeEnabled.fill(false);
    sim.MutableTunables().travelTypeEnabled[0] = true;
    sim.EdgeDensityEntry(2, 3, 0, false).density = 6;
    sim.EdgeDensityEntry(2, 3, 0, true).density = 2;
    CHECK(sim.GetTrafficEdgeDensity(2, 3, 0, false).density == 6 && sim.GetTrafficEdgeDensity(2, 3, 0, true).density == 2);
    CHECK(sim.GetTrafficEdgeDensity(2, 3, 1, false).density == 0);
    CHECK(cSC4TrafficSimulator::EdgeDensityKey(2, 3, 5, true) == (0x203u | 5u << 16 | 1u << 24));

    // ---- transit switch cost
    {
        auto& sw = sim.TransitSwitchEntry(77);
        sw.traffic = 0; sw.capacity = 10; sw.cost = 3;
        sim.transitSwitchCostScale = 2.0f;
        CHECK(sim.TransitSwitchEntryCost(77) == sim.CongestionToInverseSpeedCurve().GetOutputValue(0.0f) * 3.0f * 2.0f);
        sw.traffic = 50;
        CHECK(sim.TransitSwitchEntryCost(77) == 1.7014117e+38f);
        sw.traffic = 20;
        CHECK(sim.TransitSwitchEntryCost(77) == sim.CongestionToInverseSpeedCurve().GetOutputValue(2.0f) * 3.0f * 2.0f);
    }


    // ---- GetTransitSwitchQueryData (called with the strike state of the block above: none)
    {
        TransitSwitchQueryData data;
        // a station: found through the lot at the cell, its record's cell inside the lot's rectangle
        FakeLot lot;
        lot.rect = SC4RectInt32{10, 20, 12, 22};
        host.lots[0][{11, 21}] = &lot;
        sim.TransitStations().push_back({7, 3, 3});    // outside the rectangle
        CHECK(!sim.GetTransitSwitchQueryData(11, 21, data));   // no record inside it yet
        sim.TransitStations().push_back({150, 12, 22});   // on the rectangle's far corner
        host.itemCost = 1000;
        host.itemDepartment = 9;
        host.departmentFraction = 0.755f;
        CHECK(sim.GetTransitSwitchQueryData(11, 21, data));
        CHECK(data.served == 150 && data.capacity == 150 && data.usage == 150 && data.percent == 1.0f);
        CHECK(data.maintenance == 755 && host.lastPurpose == 0xca550301 && host.lastDepartment == 9 && host.lastHolder == &host.lotHolder);
        // a lot with no building keeps the figures and skips the budget
        host.lotHasBuilding = false;
        host.lastPurpose = 0;
        data = TransitSwitchQueryData{};
        CHECK(sim.GetTransitSwitchQueryData(11, 21, data) && data.served == 150 && data.maintenance == 0 && host.lastPurpose == 0);
        host.lotHasBuilding = true;
        // no budget item or no department: the maintenance stays 0 but the call succeeds
        host.itemOk = false;
        CHECK(sim.GetTransitSwitchQueryData(11, 21, data) && data.maintenance == 0);
        host.itemOk = true;
        host.departmentOk = false;
        CHECK(sim.GetTransitSwitchQueryData(11, 21, data) && data.maintenance == 0);
        host.departmentOk = true;
        // a transit switch wins over the lot: capacity, usage and percent come from its entry; the holder is its own
        auto& entry = sim.TransitSwitchEntry(5);
        entry.capacity = 80.9f; entry.usage = 33.7f; entry.percent = 0.4f;
        sim.SetSwitchIdAt(11, 21, 5);
        CHECK(sim.GetTransitSwitchQueryData(11, 21, data));
        CHECK(data.served == 80 && data.capacity == 80 && data.usage == 33 && data.percent == 0.4f);
        CHECK(host.lastHolder == &host.switchHolder && data.maintenance == 755);
        // an unknown cell without a lot answers false
        CHECK(!sim.GetTransitSwitchQueryData(0, 0, data));
    }

    // ---- background traffic
    host.grids[0x1010] = 3; host.grids[0x1030] = 4;       // group 0 = 7
    host.grids[0x3110] = 1; host.grids[0x3330] = 2;       // group 1 = 3
    host.grids[0x4400] = 10;                              // group 2 = 10 (weight 1)
    CHECK(sim.GetBackgroundTraffic(4, 4) == 7 * 2.0f + 3 * 3.0f + 10 * 1.0f);

    // ---- road funding, potholes
    sim.AddNetworkInfo(1, 1, 1);
    for (int i = 0; i < 6; ++i) sim.HealthyRoadCells().Insert(sc4::CellKey(i, i));
    sim.SetRoadPotholeCapacity(6);
    host.potholes.clear();
    // curve(0%) = 0.02: accumulator 0.02 -> 0 potholes; push the accumulator with repeated calls
    SC4Percentage zero{0.0f};
    for (int i = 0; i < 25; ++i) sim.ApplyRoadFunding(zero);     // 25 * 0.02 = 0.5 -> 3 of 6
    CHECK(sim.RoadPotholeCount() == 3 && sim.DamagedRoadCells().Size() == 3 && sim.HealthyRoadCells().Size() == 3);
    CHECK(sim.StatRoadPotholes() == 3);
    {
        int damaged = 0;
        for (int i = 0; i < 6; ++i) damaged += sim.IsRoadDamaged(i, i) ? 1 : 0;
        CHECK(damaged == 3);
    }
    SC4Percentage full{1.0f};
    for (int i = 0; i < 100; ++i) sim.ApplyRoadFunding(full);    // curve(100%) = -0.01 -> accumulator back to 0
    CHECK(sim.RoadPotholeCount() == 0 && sim.DamagedRoadCells().Size() == 0 && sim.HealthyRoadCells().Size() == 6);
    // a pothole on a cell that has road network info penalises it and posts a message
    {
        CellSet healthy, damaged;
        healthy.Insert(sc4::CellKey(1, 1));
        host.potholes.clear();
        sim.ApplyPotholeChanges(healthy, damaged, 1, 1);
        CHECK(damaged.Contains(sc4::CellKey(1, 1)) && healthy.Size() == 0);
        CHECK(sim.GetNetworkInfo(1, 1, 1)->potholePenalty == 32.0f);
        CHECK(host.potholes.size() == 1 && host.potholes[0][0] == 1 && host.potholes[0][1] == 1 && host.potholes[0][2] == 1);
        sim.ApplyPotholeChanges(healthy, damaged, -3, 1);
        CHECK(healthy.Contains(sc4::CellKey(1, 1)) && damaged.Size() == 0 && sim.GetNetworkInfo(1, 1, 1)->potholePenalty == 0.0f);
        CHECK(host.potholes.size() == 2 && host.potholes[1][2] == 0);
    }
    // rail
    sim.HealthyRailCells().Insert(sc4::CellKey(1, 2));
    sim.SetRailPotholeCapacity(1);
    for (int i = 0; i < 60; ++i) sim.ApplyMassTransitFunding(zero);   // 60 * 0.02 clamps to 1.0
    CHECK(sim.RailPotholeCount() == 1 && sim.DamagedRailCells().Contains(sc4::CellKey(1, 2)));
    CHECK(sim.CheckRailAccident(1, 2) && !sim.CheckRailAccident(0, 0));   // chance 1.0
    sim.MutableTunables().railAccidentChance = 0.0f;
    CHECK(!sim.CheckRailAccident(1, 2));

    // ---- strikes
    {
        sim.MutableTunables().strikeChanceScale = 100.0f;
        sim.SetStrikeEligible(5);
        host.funding = 0.9f;
        host.messages.clear();
        sim.UpdateStrikes();                                   // funding above the threat level: nothing
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeNone && host.messages.empty());
        host.funding = 0.5f;
        sim.UpdateStrikes();                                   // threatened
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeThreatened && host.messages[kTrafficMessageStrikeThreatened] == 1);
        CHECK(std::fabs(sim.StrikeChance() - 20.0f) < 1e-4f);
        sim.UpdateStrikes();                                   // funding still low -> strike begins
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeOn && sim.StrikeActiveFlag() && host.messages[kTrafficMessageStrikeBegan] == 1);
        for (int i = 0; i < 24; ++i) sim.UpdateStrikes();       // 24 days of strike
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeOn && sim.StrikeDays() == 24);
        {   // while the strike is on, a transit switch reports nothing served, no usage and a zero percent (its capacity stays)
            auto& entry = sim.TransitSwitchEntry(6);
            entry.capacity = 40.0f; entry.usage = 10.0f; entry.percent = 0.5f;
            sim.SetSwitchIdAt(30, 31, 6);
            TransitSwitchQueryData data;
            CHECK(sim.GetTransitSwitchQueryData(30, 31, data));
            CHECK(data.served == 0 && data.capacity == 40 && data.usage == 0 && data.percent == 0.0f);
            sim.SetSwitchIdAt(30, 31, 0);
        }
        sim.UpdateStrikes();                                   // day cap reached -> ends
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeNone && !sim.StrikeActiveFlag() && host.messages[kTrafficMessageStrikeEnded] == 1);
        // threat averted when funding recovers
        sim.UpdateStrikes();
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeThreatened);
        host.funding = 1.0f;
        sim.UpdateStrikes();
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeNone && host.messages[kTrafficMessageStrikeAverted] == 1);
        // no eligible service: no threat
        sim.SetStrikeEligible(0);
        host.funding = 0.0f;
        sim.UpdateStrikes();
        CHECK(sim.GetStrikeState() == cSC4TrafficSimulator::kStrikeNone);
    }

    // ---- budgets (round to nearest even)
    {
        auto& scale = sim.MutableTunables().budgetScale;
        scale.fill(0.0f);
        scale[0] = 0.5f; scale[10] = 1.0f; scale[3] = 1.0f; scale[12] = 1.0f; scale[2] = 0.5f; scale[6] = 0.5f;
        sim.Counters().c908 = 5;     // 2.5 -> 2
        sim.Counters().c930 = 3;
        sim.Counters().c914 = 7;
        sim.Counters().c938 = 1;
        sim.Counters().c910 = 3;     // 1.5 -> 2
        sim.Counters().c920 = 7;     // 3.5 -> 4
        sim.UpdateRoadsBudget();
        CHECK(host.road[2] == 3 + 2 && host.road[1] == 7 && host.road[3] == 1 + 2 && host.road[4] == 4);
        scale[1] = 0.5f; scale[7] = 2.0f; scale[8] = 0.25f; scale[9] = 1.0f;
        sim.Counters().c90c = 9;     // 4.5 -> 4
        sim.Counters().c924 = 2;
        sim.Counters().c928 = 10;    // 2.5 -> 2
        sim.Counters().c92c = 6;
        sim.UpdateMassTransitBudget();
        CHECK(host.transit[3] == 4 && host.transit[4] == 4 && host.transit[5] == 2 && host.transit[6] == 6);
    }

    // ---- trip capacity widening
    {
        cSCPropertyHolder lot;
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(&lot, 2) == 0);
        cSC4TrafficSimulator::SetMaxTripCapacity(&lot, 2, 40);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(&lot, 2) == 40);
        CHECK(lot.GetProperty(kTripCapacityProperty)->GetPropertyValue()->GetType() == 0x8004);
        cSC4TrafficSimulator::SetTripCapacity(&lot, 6, 7);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&lot, 2) == 7);
        cSC4TrafficSimulator::SetTripCapacity(&lot, 10, 9);
        CHECK(cSC4TrafficSimulator::GetTrafficArrived(&lot, 2) == 9);
        cSC4TrafficSimulator::SetMaxTripCapacity(&lot, 3, 70000);   // widens to 32 bit, keeping the rest
        CHECK(lot.GetProperty(kTripCapacityProperty)->GetPropertyValue()->GetType() == 0x8006);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(&lot, 3) == 70000 && cSC4TrafficSimulator::GetMaxTripCapacity(&lot, 2) == 40);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&lot, 2) == 7 && cSC4TrafficSimulator::GetTrafficArrived(&lot, 2) == 9);
    }

    // ---- neighbour connection geometry (grid is 8x8: valid indices 0..7)
    {
        int ix = -9, iz = -9;
        CHECK(sim.LastCellX() == 7 && sim.LastCellZ() == 7);
        CHECK(sim.GetNeighborConnectionInnerCell(-1, 4, ix, iz) == 0 && ix == 0 && iz == 4);
        CHECK(sim.GetNeighborConnectionInnerCell(8, 4, ix, iz) == 2 && ix == 7 && iz == 4);
        CHECK(sim.GetNeighborConnectionInnerCell(3, -1, ix, iz) == 1 && ix == 3 && iz == 0);
        CHECK(sim.GetNeighborConnectionInnerCell(3, 8, ix, iz) == 3 && ix == 3 && iz == 7);
        CHECK(sim.GetNeighborConnectionInnerCell(3, 3, ix, iz) == -1);            // interior cell
        CHECK(sim.GetNeighborConnectionInnerCell(-1, -1, ix, iz) == -1);          // corner
        CHECK(sim.GetNeighborConnectionInnerCell(-1, 9, ix, iz) == -1);
        int x = -1, z = 4;
        sim.FindHighwayReturnTile(x, z, true);  CHECK(x == -1 && z == 3);          // right-hand, flag equal: west side steps z-1
        x = 8; z = 4; sim.FindHighwayReturnTile(x, z, true);  CHECK(x == 8 && z == 5);
        x = 3; z = -1; sim.FindHighwayReturnTile(x, z, true); CHECK(x == 4 && z == -1);
        x = 3; z = 8; sim.FindHighwayReturnTile(x, z, true);  CHECK(x == 2 && z == 8);
        x = 3; z = 3; sim.FindHighwayReturnTile(x, z, true);  CHECK(x == 3 && z == 3);   // interior: unchanged
        x = -1; z = 4; sim.FindHighwayReturnTile(x, z, false); CHECK(x == -1 && z == 5);
        x = 8; z = 4; sim.FindHighwayReturnTile(x, z, false);  CHECK(x == 8 && z == 3);
        x = 3; z = -1; sim.FindHighwayReturnTile(x, z, false); CHECK(x == 2 && z == -1);
        x = 3; z = 8; sim.FindHighwayReturnTile(x, z, false);  CHECK(x == 4 && z == 8);
        host.rightHand = false;
        x = -1; z = 4; sim.FindHighwayReturnTile(x, z, true);  CHECK(x == -1 && z == 5);   // left-hand traffic mirrors
    }

    // ---- intersection invalidation
    sim.InvalidateIntersectionData(4, 5, 6, 7);
    sim.InvalidateIntersectionData(2, 6, 9, 3);
    int x0, z0, x1, z1;
    sim.GetIntersectionDirtyRect(x0, z0, x1, z1);
    CHECK(sim.IntersectionDirty() && x0 == 2 && z0 == 5 && x1 == 9 && z1 == 7);

    // ---- subnetworks
    {
        cSC4TrafficSimulator net(&host, &random);
        net.InitGrid(8, 8);
        net.AddNetworkInfo(1, 1, 1)->subnetwork = {1, 0, 2, 0};
        net.AddNetworkInfo(1, 2, 1)->subnetwork = {2, 3, 0, 0};
        net.AddNetworkInfo(2, 3, 1)->subnetwork = {9, 0, 0, 0};   // not a road: ignored
        std::vector<std::uint32_t> ids;
        net.GetSubnetworksInRectangle({0, 0, 3, 3}, ids);
        CHECK(ids == (std::vector<std::uint32_t>{1, 2, 3}));
        net.GetSubnetworksInRectangle({4, 4, 2, 2}, ids);
        CHECK(ids.empty());
        TrafficCellRegion region;
        region.bounds = {1, 1, 2, 1};
        region.mask = {{true}, {false}};
        net.GetSubnetworksInRegion(region, ids);
        CHECK(ids == (std::vector<std::uint32_t>{1, 2}));

        net.Subnetworks().resize(4);
        net.Subnetworks()[2].occupantsByType = {{0x10, 7}, {0x20, 3}};
        net.Subnetworks()[3].occupantsByType = {{0x10, 11}};
        net.Subnetworks()[2].destinations = {5, 6, 7, 8};
        net.Subnetworks()[3].destinations = {9, 1, 1, 1};
        cSCPropertyHolder lotA, lotB, lotC, lotNone;
        cSCPropertyHelp::SetPropertyValue(&lotA, kLotSubnetworksProperty, std::vector<std::uint32_t>{2, 3, 99});
        cSCPropertyHelp::SetPropertyValue(&lotB, kLotSubnetworksProperty, std::vector<std::uint32_t>{3});
        cSCPropertyHelp::SetPropertyValue(&lotC, kLotSubnetworksProperty, std::vector<std::uint32_t>{1});
        CHECK(net.AreLotsConnected(&lotA, &lotB) && !net.AreLotsConnected(&lotA, &lotC) && !net.AreLotsConnected(&lotA, &lotNone));
        CHECK(net.GetConnectedOccupantCount(&lotA, 0x10) == 11 && net.GetConnectedOccupantCount(&lotA, 0x20) == 3);
        CHECK(net.GetConnectedOccupantCount(&lotA, 0x30) == 0 && net.GetConnectedOccupantCount(&lotNone, 0x10) == 0);
        CHECK(net.GetConnectedDestinationCount(&lotA, 0) == 9 && net.GetConnectedDestinationCount(&lotA, 3) == 8);
        CHECK(net.GetConnectedDestinationCount(&lotA, 4) == 0);
        net.GetSubnetworksForLot(&lotA, ids);
        CHECK(ids == (std::vector<std::uint32_t>{2, 3, 99}));
        net.GetOccupantCountForAllSubnetworks(0x10, ids);
        CHECK(ids == (std::vector<std::uint32_t>{0, 0, 7, 11}));
        net.ClearSubnetworks();
        net.GetSubnetworksInRectangle({0, 0, 7, 7}, ids);
        CHECK(ids.empty() && net.NextSubnetworkId() == 1);
    }

    // ==== transit switches (traffic-network.md §2.4, §4.7) ====
    {
        using Switch = cSC4TrafficSimulator::TransitSwitch;
        // the spec's worked example, the shipped light-rail / subway station: 81 F0 07 07, 82 F0 07 06, 81 F0 06 07, 82 F0 07 07
        Switch example;
        cSC4TrafficSimulator::ReadTransitSwitchRules(
            example, {0x81, 0xf0, 0x07, 0x07, 0x82, 0xf0, 0x07, 0x06, 0x81, 0xf0, 0x06, 0x07, 0x82, 0xf0, 0x07, 0x07}, 0);
        CHECK(example.rules.size() == 4 && example.toMask == 0x0080 && example.flags == 0x4c);
        CHECK(example.rules[0].kind == 0 && example.rules[1].kind == 1 && example.rules[1].from == 7 && example.rules[1].to == 6);
        CHECK(example.rules[2].side[0] && example.rules[2].side[1] && example.rules[2].side[2] && example.rules[2].side[3]);
        // the side bits turn with the lot's facing: the first stored side is city side 2, 1, 0, 3 for facing 0, 1, 2, 3
        const int firstSide[4] = {2, 1, 0, 3}, secondSide[4] = {3, 2, 1, 0};
        for (int facing = 0; facing < 4; ++facing) {
            Switch turned;
            cSC4TrafficSimulator::ReadTransitSwitchRules(turned, {0x81, 0x80, 0x00, 0x03, 0x82, 0x40, 0x03, 0x02}, facing);
            CHECK(turned.rules.size() == 2);
            for (int side = 0; side < 4; ++side) {
                CHECK(turned.rules[0].side[side] == (side == firstSide[facing]));
                CHECK(turned.rules[1].side[side] == (side == secondSide[facing]));
            }
            CHECK(turned.toMask == 0x0008);     // only the kind-0 rule's "to"
            CHECK(turned.flags == 0x03);        // the "to" types of both kinds: train 2, bus 1
        }
        // re-reading replaces the rules; a tail of fewer than four bytes is no rule
        cSC4TrafficSimulator::ReadTransitSwitchRules(example, {0x81, 0xf0, 0x00, 0x08, 0x82, 0xf0}, 2);
        CHECK(example.rules.size() == 1 && example.flags == 0x10 && example.toMask == 0x0100);

        // A station on cell (4, 4) of an 8 x 8 city, facing 2 (sides as stored): a footpath on its west cell, rail on its east cell.
        //   in from the west, walk -> train;  out to the east, train -> train;
        //   in from the east, train -> walk;  out to the west, walk -> walk
        cSC4TrafficSimulator net(&host, &random);
        net.InitGrid(8, 8);
        const std::uint16_t through = std::uint16_t((1u << (2 + 4 * 0)) | (1u << (0 + 4 * 2)));   // west -> east and east -> west
        net.AddNetworkInfo(0, 3, 4);
        net.CellConnections(3, 4).masks[0] = through;
        net.AddNetworkInfo(2, 5, 4);
        net.CellConnections(5, 4).masks[3] = through;
        FakeLot station;
        station.rect = {4, 4, 4, 4};
        const bool hadBuilding = host.lotHasBuilding;
        host.lotHasBuilding = false;
        CHECK(!net.ActivateTransitSwitch(&station));                        // no building: no switch
        host.lotHasBuilding = true;
        CHECK(!net.ActivateTransitSwitch(&station));                        // a building without the rules property: no switch
        cSCPropertyHelp::SetPropertyValue(&host.lotHolder, 0xe90e25a1u,
                                          std::vector<std::uint8_t>{0x81, 0x80, 0x00, 0x03, 0x82, 0x20, 0x03, 0x03, 0x81, 0x20, 0x03, 0x00, 0x82, 0x80, 0x00, 0x00});
        cSCPropertyHelp::SetPropertyValue(&host.lotHolder, 0xe90e25a2u, 2.0f);
        cSCPropertyHelp::SetPropertyValue(&host.lotHolder, 0xe90e25a3u, 500.0f);
        CHECK(net.ActivateTransitSwitch(&station));
        const std::uint32_t id = net.SwitchIdAt(4, 4);
        CHECK(id == 1 && net.SwitchIdAt(3, 4) == 0 && net.SwitchIdAt(5, 4) == 0 && net.SwitchIdAt(-1, 4) == 0);
        CHECK(net.SwitchModeMaskAt(4, 4) == 0x09);                           // the kind-0 "from" types: walk and train
        CHECK(net.TransitSwitches().size() == 1);
        if (net.TransitSwitches().count(id)) {
            const Switch& made = net.TransitSwitches().at(id);
            CHECK(made.capacity == 500.0f && made.cost == 2.0f && made.flags == 0x02 && made.toMask == 0x0009 && !made.hasAccessPoint);
        }
        net.CellConnections(4, 4).masks[1] = 0xffff;                         // stale words on the station's own cell
        net.CellConnections(4, 4).masks[6] = 0x0021;                         // the subway's are left alone
        net.CellConnections(4, 4).switches[1] = 0x1234;
        net.ApplyTransitSwitches({3, 3, 5, 5});
        CHECK(net.CellConnections(4, 4).masks[1] == 0 && net.CellConnections(4, 4).switches[1] == 0xffff);
        CHECK(net.CellConnections(4, 4).masks[6] == 0x0021);
        // a walker leaving the footpath eastward (its side 2) becomes a train rider
        CHECK(net.CellConnections(3, 4).switches[0] == 0xf3ff);
        // on the station a train rider may leave eastward from every entry side; a walker westward
        CHECK(net.CellConnections(4, 4).masks[3] == 0x4444);
        CHECK(net.CellConnections(4, 4).masks[0] == 0x1111);
        // a train rider leaving the rail westward (its side 0) becomes a walker
        CHECK(net.CellConnections(5, 4).switches[3] == 0xfff0);
        // the rail and the footpath keep their own through connections (the ones the rules add are there already)
        CHECK(net.CellConnections(5, 4).masks[3] == through && net.CellConnections(3, 4).masks[0] == through);
        // nothing else changed type words
        CHECK(net.CellConnections(3, 4).switches[3] == 0xffff && net.CellConnections(5, 4).switches[0] == 0xffff);
        // the entry cost: the congestion curve at load / capacity, times the time factor and the simulator's scale; 5 times full is shut
        net.TransitSwitchEntry(id).traffic = 0.0f;
        CHECK(net.TransitSwitchEntryCost(id) == net.CongestionToInverseSpeedCurve().GetOutputValue(0.0f) * 2.0f * net.transitSwitchCostScale);
        net.TransitSwitchEntry(id).traffic = 2500.0f;
        CHECK(net.TransitSwitchEntryCost(id) == 1.7014117e+38f);
        // the lot goes: the switch and its cells of both grids go
        CHECK(net.DeactivateTransitSwitch({4, 4, 4, 4}));
        CHECK(net.SwitchIdAt(4, 4) == 0 && net.SwitchModeMaskAt(4, 4) == 0 && net.TransitSwitches().empty());
        CHECK(!net.DeactivateTransitSwitch({4, 4, 4, 4}));
        // a subway station (a rule to the subway, flag 4): the access point is the subway entrance's cell, or the lot's NW cell
        cSCPropertyHelp::SetPropertyValue(&host.lotHolder, 0xe90e25a1u, std::vector<std::uint8_t>{0x81, 0x80, 0x00, 0x06});
        FakeLot subway;
        subway.rect = {4, 4, 5, 5};
        host.entrance = true;
        host.entranceX = 5;
        host.entranceZ = 5;
        CHECK(net.ActivateTransitSwitch(&subway));
        if (net.TransitSwitches().count(net.SwitchIdAt(4, 4))) {
            const Switch& made = net.TransitSwitches().at(net.SwitchIdAt(4, 4));
            CHECK((made.flags & 0x04) && made.hasAccessPoint && made.accessX == 5 && made.accessZ == 5);
        }
        CHECK(host.entranceType == 0x8a13918au);
        CHECK(net.DeactivateTransitSwitch({4, 4, 5, 5}));
        host.entrance = false;
        CHECK(net.ActivateTransitSwitch(&subway));
        if (net.TransitSwitches().count(net.SwitchIdAt(4, 4))) {
            const Switch& made = net.TransitSwitches().at(net.SwitchIdAt(4, 4));
            CHECK(made.hasAccessPoint && made.accessX == 4 && made.accessZ == 4);
        }
        CHECK(net.DeactivateTransitSwitch({4, 4, 5, 5}));
        host.lotHolder.RemoveProperty(0xe90e25a1u, false);
        host.lotHolder.RemoveProperty(0xe90e25a2u, false);
        host.lotHolder.RemoveProperty(0xe90e25a3u, false);
        host.lotHasBuilding = hadBuilding;
    }

    // ==== a demolished station: the city has deleted its lot when the posted lot-state message arrives, and the switch, its
    //      cells and the upkeep still go (the simulator works on the lot the message carries, Windows 0x007245f5)
    {
        struct GridCity final : sc4::ISimGridCity {
            std::int32_t CitySizeXInCells() const override { return 8; }
            std::int32_t CitySizeZInCells() const override { return 8; }
            float CellSizeXMeters() const override { return 16.0f; }
            float CellSizeZMeters() const override { return 16.0f; }
        } gridCity;
        sc4::SetSimGridCity(&gridCity);
        Host town;
        town.cellsX = town.cellsZ = 8;
        cSC4TrafficSimulator net(&town, &random);
        CHECK(net.Init());
        FakeLot station;
        station.rect = {4, 4, 4, 4};
        cSCPropertyHelp::SetPropertyValue(&town.lotHolder, 0xe90e25a1u, std::vector<std::uint8_t>{0x81, 0x80, 0x00, 0x02});
        town.budgetItems[kBudgetPurposeTransitStation] = 40;
        town.messageLot = town.cityLot = &station;
        cRZMessage2Standard changed;
        changed.SetType(0xe8bda2e7);
        changed.SetData1(2);   // under construction -> livable
        changed.SetData2(3);
        net.DoMessage(&changed);
        CHECK(net.SwitchIdAt(4, 4) != 0 && net.TransitSwitches().size() == 1);
        town.cityLot = nullptr;
        changed.SetData1(3);   // livable -> reserved: the bulldozer
        changed.SetData2(5);
        town.budgetCalls.clear();
        net.DoMessage(&changed);
        CHECK(net.SwitchIdAt(4, 4) == 0 && net.TransitSwitches().empty());
        CHECK(!town.budgetCalls.empty() && town.budgetCalls.front().first == '-');
        CHECK(net.Shutdown());
        sc4::SetSimGridCity(nullptr);
    }

    // ==== neighbour connection tables (0x1000820ac, 0x100082358, 0x1000828a2, 0x100082ae2, 0x1000884e8,
    //      0x100089830, 0x10008a090) ====
    {
        cSC4TrafficSimulator net(&host, &random);
        net.InitGrid(8, 8);
        CHECK(net.NeighborConnections()[0].size() == 8 && net.NeighborConnections()[1].size() == 8);
        CHECK(net.CellTripFlags().size() == 10 && net.CellTripFlags()[0].size() == 10);
        CHECK(net.CellConnections(3, 3).masks[0] == 0);
        CHECK(net.DefaultNeighborPool() != nullptr);

        int side = -1, index = -1;
        CHECK(cSC4TrafficSimulator::NeighborSide(-1, 4, 7, 7, side, index) && side == 0 && index == 4);
        CHECK(cSC4TrafficSimulator::NeighborSide(8, 4, 7, 7, side, index) && side == 2 && index == 4);
        CHECK(cSC4TrafficSimulator::NeighborSide(4, -1, 7, 7, side, index) && side == 1 && index == 4);
        CHECK(cSC4TrafficSimulator::NeighborSide(4, 8, 7, 7, side, index) && side == 3 && index == 4);
        CHECK(!cSC4TrafficSimulator::NeighborSide(3, 3, 7, 7, side, index));
        CHECK(!cSC4TrafficSimulator::NeighborSide(-1, -1, 7, 7, side, index));
        CHECK(net.GetTrafficNeighborConnection(3, 3) == nullptr);
        CHECK(net.GetTrafficNeighborConnection(-1, 4) == &net.NeighborConnections()[0][4]);
        CHECK(net.GetTrafficNeighborConnection(4, 8) == &net.NeighborConnections()[3][4]);

        FakeCity cityA, cityB;
        cityA.regionX = 2; cityA.regionZ = 2;
        cityB.regionX = 3; cityB.regionZ = 3;
        FakeConnection roadWest, railWest, railWest2, east, farWest;
        roadWest.city = &cityA; roadWest.x = -1; roadWest.z = 4;
        railWest.city = &cityA; railWest.x = -1; railWest.z = 5;
        railWest2.city = &cityA; railWest2.x = -1; railWest2.z = 4;
        east.city = &cityB; east.x = 8; east.z = 3;
        // the cost is the far side's property 0xca947077 (connection type 2: valid for transit network 1)
        cSCPropertyHelp::SetPropertyValue(&farWest.props, 0xca947077, 55.0f);
        host.otherSide[&roadWest] = &farWest;
        host.connections[{2, -1, 4}] = &roadWest;
        host.connections[{2, -1, 5}] = &railWest;
        host.connections[{10, -1, 4}] = &railWest2;
        host.connections[{2, 8, 3}] = &east;

        net.AddNeighborConnection(2, -1, 4);
        TrafficNeighborConnection* entry = net.GetTrafficNeighborConnection(-1, 4);
        CHECK(entry != nullptr && entry->types == 4 && entry->cost == 55.0f && entry->pool != 0);
        sc4::cISCPropertyHolder* poolA = net.GetNeighborPoolPropertyHolder(1, -1, 4);
        CHECK(poolA != nullptr && poolA == &net.NeighborPools()[entry->pool]);
        std::int32_t px = 0, pz = 0;
        CHECK(cSCPropertyHelp::GetPropertyValue(poolA, 0x4a23576b, px) && px == 2);
        CHECK(cSCPropertyHelp::GetPropertyValue(poolA, 0x4a23576c, pz) && pz == 2);
        CHECK(net.GetNeighborPoolPropertyHolder(0, -1, 4) == nullptr);   // transit network 0 wants type 9
        CHECK(net.GetNeighborPoolPropertyHolder(-1, -1, 4) == poolA);    // -1 accepts any type
        CHECK(net.GetNeighborPoolPropertyHolder(1, 1, 1) == nullptr);    // inside the map: no pool

        net.AddNeighborConnection(2, -1, 5);                             // same city: same pool
        CHECK(net.GetTrafficNeighborConnection(-1, 5)->pool == entry->pool);
        net.AddNeighborConnection(2, 8, 3);                              // other city: new pool
        CHECK(net.GetTrafficNeighborConnection(8, 3)->pool != entry->pool && net.NeighborPools().size() == 2);
        net.AddNeighborConnection(2, 3, -1);                             // no such connection: ignored
        CHECK(net.GetTrafficNeighborConnection(3, -1)->types == 0);

        CHECK(net.GetNeighborConnection(1, -1, 4) == &roadWest);         // transit network 1 accepts type 2
        CHECK(net.GetNeighborConnection(0, -1, 4) == nullptr);           // transit network 0 wants type 9
        CHECK(net.GetNeighborConnection(1, 3, 3) == nullptr);            // inside the map
        CHECK(net.GetNeighborConnection(1, -1, 6) == nullptr);           // border cell without a record

        net.AddNeighborConnection(10, -1, 4);
        CHECK(net.GetTrafficNeighborConnection(-1, 4)->types == (4 | (1 << 10)));
        net.CellTripFlags().Set(0, 5, 0x0b);                                // border (-1, 4) is row 0, column 5
        net.ConnectionCounts() = {3, 3, 3, 3};
        net.RemoveNeighborConnection(2, -1, 4);                          // one type left: pool and flags stay
        CHECK(net.GetTrafficNeighborConnection(-1, 4)->types == (1 << 10));
        CHECK(net.GetTrafficNeighborConnection(-1, 4)->pool != 0);
        CHECK(net.CellTripFlags()[0][5] == 0x0b && net.ConnectionCounts()[0] == 3);
        net.RemoveNeighborConnection(10, -1, 4);
        CHECK(net.GetTrafficNeighborConnection(-1, 4)->types == 0);
        CHECK(net.GetTrafficNeighborConnection(-1, 4)->pool == 0);
        CHECK(net.CellTripFlags()[0][5] == 0);
        CHECK(net.ConnectionCounts() == (std::array<int, 4>{2, 2, 3, 2}));   // flags 0x0b: lanes 0, 1, 3
        net.RemoveNeighborConnection(10, -1, 4);                         // nothing left: no counter change
        CHECK(net.ConnectionCounts()[0] == 2);

        // RemoveUnusedPools: city A still has the (-1, 5) connection, city B's pool is still used
        net.RemoveUnusedPools();
        CHECK(net.NeighborPools().size() == 2);
        net.GetTrafficNeighborConnection(-1, 5)->pool = 0;
        net.RemoveUnusedPools();
        CHECK(net.NeighborPools().size() == 1);
        CHECK(net.NeighborPools().begin()->first == net.GetTrafficNeighborConnection(8, 3)->pool);

        // HasMapExit: the inner cell's connection masks first, then the border record's type 9 bit
        cSC4TrafficSimulator exits(&host, &random);
        exits.InitGrid(8, 8);
        CHECK(!exits.HasMapExit(-1, 4));
        exits.CellConnections(0, 4).masks[2] = std::uint16_t(1u << (0 + 4));   // west, lane 1, type 2
        CHECK(exits.HasMapExit(-1, 4));
        CHECK(!exits.HasMapExit(8, 4));
        exits.CellConnections(7, 4).masks[8] = std::uint16_t(1u << 2);          // east, lane 0, type 8
        CHECK(exits.HasMapExit(8, 4));
        CHECK(!exits.HasMapExit(4, -1));
        exits.GetTrafficNeighborConnection(4, -1)->types = 0x200;
        CHECK(exits.HasMapExit(4, -1));
        exits.GetTrafficNeighborConnection(4, -1)->types = 0x1;
        CHECK(!exits.HasMapExit(4, -1));
        CHECK(!exits.HasMapExit(4, 4));                                        // interior cell
    }

    // ==== congestion / commute accounting ====
    {
        cSC4TrafficSimulator dest(&host, &random);
        dest.InitGrid(8, 8);
        FakeLot lot;
        lot.rect = {2, 2, 2, 2};
        host.lots[0][{2, 2}] = &lot;
        cSC4TrafficSimulator::SetMaxTripCapacity(&lot.props, 1, 10);
        cSC4TrafficSimulator::SetTripCapacity(&lot.props, 5, 3);          // used trips of lane group 1
        dest.ApplyTrafficToDestination(4, 2, 2, 1, 1);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&lot.props, 1) == 7);
        CHECK(dest.ConnectionCounts()[1] == 0);
        CHECK(dest.CellTripFlags()[3][3] == 0);
        cSC4TrafficSimulator::SetMaxTripCapacity(&lot.props, 1, 8);       // now 12 of 8: the destination is full
        dest.CellTripFlags().Set(3, 3, 0xff);
        dest.ApplyTrafficToDestination(5, 2, 2, 1, 1);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&lot.props, 1) == 12);
        CHECK(dest.CellTripFlags()[3][3] == 0xfd);
        CHECK(dest.ConnectionCounts()[1] == -1);
        dest.ApplyTrafficToDestination(1, 6, 6, 1, 1);                    // no lot there: nothing happens
        CHECK(dest.ConnectionCounts()[1] == -1);

        // border destination: the pool holder, the connection's traffic volume and its used counter
        cSC4TrafficSimulator border(&host, &random);
        border.InitGrid(8, 8);
        FakeCity cityC;
        cityC.regionX = 5; cityC.regionZ = 6;
        FakeConnection highway;
        highway.city = &cityC; highway.x = -1; highway.z = 4;
        host.connections[{9, -1, 4}] = &highway;
        border.AddNeighborConnection(9, -1, 4);
        CHECK(border.GetTrafficNeighborConnection(-1, 4)->cost == border.GetTripScale());
        sc4::cISCPropertyHolder* poolC = border.GetNeighborPoolPropertyHolder(0, -1, 4);
        CHECK(poolC != nullptr);
        cSC4TrafficSimulator::SetMaxTripCapacity(poolC, 0, 2);
        border.CellTripFlags().Set(0, 5, 0x03);
        border.ConnectionCounts()[0] = 1;
        border.ApplyTrafficToDestination(3, -1, 4, 0, 0);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(poolC, 0) == 3);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&highway.props, 0) == 3);
        CHECK(border.CellTripFlags()[0][5] == 0x02);
        CHECK(border.ConnectionCounts()[0] == 0);
        std::vector<std::uint32_t> volumes;
        CHECK(cSCPropertyHelp::GetPropertyValue(&highway.props, 0xaa9ea81a, volumes));
        CHECK(volumes.size() == 9 && volumes[0] == 3);

        // WorkOnRefreshCommuteMap: flag bytes from the lots' maximum capacities
        cSC4TrafficSimulator commute(&host, &random);
        commute.InitGrid(8, 8);
        FakeLot lotA, lotB;
        lotA.rect = {2, 2, 2, 2};
        lotB.rect = {3, 3, 3, 3};
        host.lots[1][{2, 2}] = &lotA;
        host.lots[0][{3, 3}] = &lotB;                                     // only the filter-0 lookup sees it
        cSC4TrafficSimulator::SetMaxTripCapacity(&lotA.props, 0, 5);
        cSC4TrafficSimulator::SetMaxTripCapacity(&lotB.props, 2, 7);
        commute.CellTripFlags().Set(3, 3, 0xff);
        commute.WorkOnRefreshCommuteMap();
        CHECK(commute.CellTripFlags()[3][3] == 0xf9);      // 0xf8 mask keeps bit 3, lane 0 set
        CHECK(commute.CellTripFlags()[4][4] == 0x04);      // lane 2 from the filter-0 lot, no counter
        CHECK(commute.ConnectionCounts()[0] == 1 && commute.ConnectionCounts()[2] == 0);

        // WorkOnClearTripDestinations: used 4..7 -> arrived 8..11, then the totals per lane group
        for (std::uint32_t lane = 0; lane < 4; ++lane) {
            cSC4TrafficSimulator::SetMaxTripCapacity(&lotA.props, lane, 4 + lane);
            cSC4TrafficSimulator::SetTripCapacity(&lotA.props, lane + 4, 1 + lane);
        }
        commute.WorkOnClearTripDestinations();
        CHECK(cSC4TrafficSimulator::GetTrafficArrived(&lotA.props, 0) == 1);
        CHECK(cSC4TrafficSimulator::GetTrafficArrived(&lotA.props, 3) == 4);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&lotA.props, 0) == 0);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&lotA.props, 3) == 0);
        CHECK(commute.TripCapacityTotals() == (std::array<int, 4>{4, 5, 6, 0}));   // the three commuter groups (Windows 0x0070e6b2)
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(&lotB.props, 2) == 7);   // untouched: not filter 1

        {   // The sliced states. With the counted clock (20 microseconds per read) a 1 ms limit timer runs out at the 51st
            // read: the 64 cells of the grid take two slices, and the walk goes on where it stood, so each lot is
            // totalled once.
            platform::FixedStepClock& clock = platform::FixedStepState();
            const bool wasOn = clock.on;
            clock.on = true;
            clock.owner = std::this_thread::get_id();
            cSC4TrafficSimulator sliced(&host, &random);
            sliced.InitGrid(8, 8);
            FakeLot lotC, lotD;
            lotC.rect = {1, 0, 1, 0};
            lotD.rect = {6, 7, 6, 7};
            const auto savedLots = host.lots[1];
            host.lots[1].clear();
            host.lots[1][{1, 0}] = &lotC;
            host.lots[1][{6, 7}] = &lotD;
            for (std::uint32_t lane = 0; lane < 4; ++lane) {
                cSC4TrafficSimulator::SetMaxTripCapacity(&lotC.props, lane, 1 + lane);
                cSC4TrafficSimulator::SetMaxTripCapacity(&lotD.props, lane, 10 + lane);
                cSC4TrafficSimulator::SetTripCapacity(&lotD.props, lane + 4, 3);
            }
            int slices = 0;
            bool done = false;
            while (!done && slices < 100) {
                ++slices;
                done = sliced.WorkOnClearTripDestinations(cSC4LimitTimer(1));
            }
            CHECK(done && slices == 2);
            CHECK(sliced.TripCapacityTotals() == (std::array<int, 4>{11, 13, 15, 0}));
            CHECK(cSC4TrafficSimulator::GetTrafficArrived(&lotD.props, 2) == 3 && cSC4TrafficSimulator::GetUsedTripCapacity(&lotD.props, 2) == 0);
            CHECK(sliced.WorkOnClearTripDestinations(cSC4LimitTimer(1)));        // the walk is at its end: nothing more is added
            CHECK(sliced.TripCapacityTotals() == (std::array<int, 4>{11, 13, 15, 0}));
            host.lots[1] = savedLots;
            // The limit test's step: sixteen slices of more than 20 clock reads halve it (the clock is then read every second
            // turn), four slices of fewer than 5 reads double it again.
            LimitCheckSite site;
            for (int i = 0; i < 16; ++i) {
                const cSC4LimitTimer timer(1);
                cSC4LimitCheck check(timer, site);
                while (!check.Expired()) {}
            }
            CHECK(site.step == 0x200 && site.trend == 0);
            for (int i = 0; i < 4; ++i) {
                const cSC4LimitTimer timer(1);
                cSC4LimitCheck check(timer, site);
                for (int turn = 0; turn < 4; ++turn) check.Expired();          // two clock reads
            }
            CHECK(site.step == 0x400 && site.trend == 0);
            clock.on = wasOn;
        }

        // WorkOnUpdateNeighborConnections: volumes roll over, used capacities become arrived counters
        cSC4TrafficSimulator roll(&host, &random);
        FakeConnection rolled;
        host.allConnections = {&rolled};
        cSCPropertyHelp::SetPropertyValue(&rolled.props, 0xaa9ea81a,
                                           std::vector<std::uint32_t>{1, 2, 3, 4, 5, 6, 7, 8, 9});
        for (std::uint32_t lane = 0; lane < 4; ++lane)
            cSC4TrafficSimulator::SetTripCapacity(&rolled.props, lane + 4, 10 + lane);
        roll.WorkOnUpdateNeighborConnections();
        std::vector<std::uint32_t> rolledOver;
        CHECK(cSCPropertyHelp::GetPropertyValue(&rolled.props, 0xaa9ea81d, rolledOver));
        CHECK(rolledOver == (std::vector<std::uint32_t>{1, 2, 3, 4, 5, 6, 7, 8, 9}));
        CHECK(cSCPropertyHelp::GetPropertyValue(&rolled.props, 0xaa9ea81a, rolledOver));
        CHECK(rolledOver == std::vector<std::uint32_t>(9, 0));
        CHECK(cSC4TrafficSimulator::GetTrafficArrived(&rolled.props, 1) == 11);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(&rolled.props, 1) == 0);
        host.allConnections.clear();

        // CapacityStillAvailable (0x100087c06)
        cSC4TrafficSimulator cap(&host, &random);
        cap.InitGrid(8, 8);
        FakeLot capLot;
        capLot.rect = {2, 2, 2, 2};
        host.lots[0][{2, 2}] = &capLot;
        cSC4TrafficSimulator::SetMaxTripCapacity(&capLot.props, 0, 10);
        cSC4TrafficSimulator::SetTripCapacity(&capLot.props, 4, 3);
        cSC4TripData trip;
        trip.sourceX = 2; trip.sourceZ = 2; trip.type = 0; trip.count = 7;
        CHECK(cap.CapacityStillAvailable(trip));
        trip.count = 8;
        CHECK(!cap.CapacityStillAvailable(trip));
        trip.sourceX = 6; trip.sourceZ = 6;                              // no lot: only an empty trip fits
        trip.count = 0;
        CHECK(cap.CapacityStillAvailable(trip));
        trip.count = 1;
        CHECK(!cap.CapacityStillAvailable(trip));
        // border source with a connection record but no pool: the default pool's lane group 3 is unlimited
        trip.sourceX = -1; trip.sourceZ = 4; trip.type = 3; trip.count = 1000;
        cap.GetTrafficNeighborConnection(-1, 4)->types = 0x200;
        CHECK(cap.GetNeighborPoolPropertyHolder(-1, -1, 4) == cap.DefaultNeighborPool());
        CHECK(cap.CapacityStillAvailable(trip));
    }

    // ==== 0x100087336 RecalculateNeighborConnectionCapacities ====
    {
        cSC4TrafficSimulator rec(&host, &random);
        rec.InitGrid(8, 8);
        host.connections.clear();
        host.otherSide.clear();
        host.cities.clear();
        host.allConnections.clear();
        FakeCity a, b;
        a.regionX = 1; a.regionZ = 1;
        a.populations = {{0x2010, 30}, {0x2020, 60}, {0x2030, 90}};
        b.regionX = 2; b.regionZ = 2;
        b.populations = {{0x2010, 10}, {0x2020, 20}, {0x2030, 30}};
        FakeConnection ca, cb;
        ca.city = &a; ca.x = -1; ca.z = 1;
        cb.city = &b; cb.x = -1; cb.z = 2;
        host.connections[{2, -1, 1}] = &ca;
        host.connections[{2, -1, 2}] = &cb;
        rec.AddNeighborConnection(2, -1, 1);
        rec.AddNeighborConnection(2, -1, 2);
        rec.GetTrafficNeighborConnection(-1, 1)->types |= 0x200;   // HasMapExit's border-record fallback
        rec.GetTrafficNeighborConnection(-1, 2)->types |= 0x200;
        host.demandTotals[0x2010] = 100;
        host.demandTotals[0x2020] = 200;
        host.demandTotals[0x2030] = 300;
        host.connectedCities = {&a, &b};
        rec.RecalculateNeighborConnectionCapacities();
        sc4::cISCPropertyHolder* poolA =
            &rec.NeighborPools()[rec.GetTrafficNeighborConnection(-1, 1)->pool];
        sc4::cISCPropertyHolder* poolB =
            &rec.NeighborPools()[rec.GetTrafficNeighborConnection(-1, 2)->pool];
        // city A: 30/40 of 100, 60/80 of 200, 90/120 of 300; city B gets the rest
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolA, 0) == 75);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolA, 1) == 150);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolA, 2) == 225);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolA, 3) == 0xffffffffu);
        CHECK(cSC4TrafficSimulator::GetUsedTripCapacity(poolA, 3) == 0);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolB, 0) == 25);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolB, 1) == 50);
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolB, 2) == 75);
        CHECK(rec.CellTripFlags()[0][2] == 0x0f && rec.CellTripFlags()[0][3] == 0x0f);
        CHECK(rec.ConnectionCounts() == (std::array<int, 4>{2, 2, 2, 2}));
        // every connected city empty: the x86 conversion of NaN lands as 0
        a.populations.clear();
        b.populations.clear();
        rec.RecalculateNeighborConnectionCapacities();
        CHECK(cSC4TrafficSimulator::GetMaxTripCapacity(poolA, 0) == 0);
        host.connectedCities.clear();
    }

    // ==== 0x100087cc4 SetupTrip ====
    {
        cSC4TrafficSimulator sim2(&host, &random);
        sim2.InitGrid(8, 8);
        host.sourceRect = {1, 1, 4, 4};
        FakePathFinder primary, secondary;
        StandardTripParams params;
        params.primary = &primary;
        params.secondary = &secondary;
        params.source = &host;
        params.workTime = 123;
        params.flag51 = 1;
        cSC4TripData data;
        data.count = 50; data.type = 1; data.index = 2; data.flags = 0; data.kind = 0;
        data.sourceX = 3; data.sourceZ = 4;
        sim2.SetupTrip(params, data);
        const auto call = [](const FakePathFinder& pf, const char* name) -> const FakePathFinder::Call* {
            for (const FakePathFinder::Call& c : pf.calls)
                if (c.name == name) return &c;
            return nullptr;
        };
        const FakePathFinder::Call* density = call(primary, "SetTrafficDensity");
        CHECK(density != nullptr && density->u == 50);
        const FakePathFinder::Call* filter = call(primary, "SetTripDestinationFilter");
        CHECK(filter != nullptr && filter->u == 0);
        CHECK(call(primary, "ClearAllDestinationFlags") != nullptr);
        const FakePathFinder::Call* destinationFlag = call(primary, "SetDestinationFlag");
        CHECK(destinationFlag != nullptr && destinationFlag->u == 2);            // 1 << trip.type
        const FakePathFinder::Call* workTime = call(primary, "SetMaxWorkTime");
        const FakePathFinder::Call* workTime2 = call(secondary, "SetMaxWorkTime");
        CHECK(workTime != nullptr && workTime->u == 123 && workTime2 != nullptr && workTime2->u == 123);
        const FakePathFinder::Call* startRect = call(primary, "SetStartRect");
        CHECK(startRect != nullptr && startRect->rect.x0 == 1 && startRect->rect.z1 == 4);
        CHECK(call(primary, "ClearAllFlags") != nullptr && call(primary, "ClearAllTravelTypeFlags") != nullptr);
        const FakePathFinder::Call* costs = call(primary, "SetStartingCostArray");
        CHECK(costs != nullptr && costs->p == nullptr);                          // cleared before the trip type
        const FakePathFinder::Call* tripLength = call(primary, "SetMaxTripLength");
        CHECK(tripLength != nullptr && tripLength->f == 90.0f);
        const FakePathFinder::Call* flag = call(primary, "SetFlag");
        CHECK(flag != nullptr && flag->u == 4);                                  // params.flag51
        CHECK(params.useSecondary == 0 && params.secondPhase == 1);
        CHECK(params.primary == &primary && params.secondary == &secondary);
        // travel types: 0x1cf (cleared) then 3, then the index-2 starting cost array (values_ee0)
        std::vector<std::uint32_t> travelTypeFlags;
        for (const FakePathFinder::Call& c : primary.calls)
            if (c.name == "SetTravelTypeFlag") travelTypeFlags.push_back(c.u);
        CHECK(travelTypeFlags.size() == 2 && travelTypeFlags[0] == 0x1cf && travelTypeFlags[1] == 3);
        CHECK(primary.calls.back().name == "SetStartingCostArray");
        CHECK(primary.calls.back().p == sim2.MutableTunables().values_ee0.data());

        // kind 1: the destination is the lot at the source cell, and only the destination flag differs
        FakePathFinder primary2;
        StandardTripParams params2;
        params2.primary = &primary2;
        params2.source = &host;
        params2.workTime = 7;
        FakeLot tripLot;
        tripLot.rect = {2, 3, 5, 6};
        host.lots[0][{3, 4}] = &tripLot;
        cSC4TripData data2;
        data2.count = 7; data2.type = 0; data2.kind = 1; data2.flags = 2;
        data2.sourceX = 3; data2.sourceZ = 4;
        sim2.SetupTrip(params2, data2);
        const FakePathFinder::Call* filter2 = call(primary2, "SetTripDestinationFilter");
        CHECK(filter2 != nullptr && filter2->u == 3);
        const FakePathFinder::Call* endRect = call(primary2, "SetEndRect");
        CHECK(endRect != nullptr && endRect->rect.x0 == 2 && endRect->rect.z0 == 3 && endRect->rect.x1 == 5 &&
              endRect->rect.z1 == 6);
        CHECK(call(primary2, "SetDestinationFlag") == nullptr);
        // kind 1 without a lot: the source cell is the end rectangle
        host.lots[0].erase({3, 4});
        FakePathFinder primary3;
        StandardTripParams params3;
        params3.primary = &primary3;
        params3.source = &host;
        sim2.SetupTrip(params3, data2);
        const FakePathFinder::Call* endRect3 = call(primary3, "SetEndRect");
        CHECK(endRect3 != nullptr && endRect3->rect.x0 == 3 && endRect3->rect.x1 == 3 &&
              endRect3->rect.z0 == 4 && endRect3->rect.z1 == 4);
        // type 3 drives the secondary path finder with travel types 0x30 and flag 1
        FakePathFinder primary4;
        StandardTripParams params4;
        params4.primary = &primary4;
        params4.source = &host;
        cSC4TripData data4;
        data4.type = 3; data4.kind = 0; data4.sourceX = 0; data4.sourceZ = 0;
        sim2.SetupTrip(params4, data4);
        CHECK(params4.useSecondary == 1 && params4.secondPhase == 0);
        const FakePathFinder::Call* flag4 = call(primary4, "SetFlag");
        CHECK(flag4 != nullptr && flag4->u == 1);
        bool saw30 = false;
        for (const FakePathFinder::Call& c : primary4.calls)
            if (c.name == "SetTravelTypeFlag" && c.u == 0x30) saw30 = true;
        CHECK(saw30);
        CHECK(call(primary4, "SetStartingCostArray") != nullptr);   // the common clear still happens
    }


    // ==== 0x10008bf74 SetupPathFinderForLot ====
    {
        cSC4TrafficSimulator sim3(&host, &random);
        sim3.InitGrid(8, 8);
        host.sourceRect = {1, 2, 3, 4};
        FakePathFinder finder;
        FakeLot shopLot;
        CHECK(!sim3.SetupPathFinderForLot(nullptr, &shopLot));
        CHECK(!sim3.SetupPathFinderForLot(&finder, nullptr));
        CHECK(!sim3.SetupPathFinderForLot(&finder, &shopLot));   // no trips at all: the refresh is tried once
        CHECK(shopLot.refreshes == 1 && finder.calls.empty());
        cSC4TripData t1, t2, t3;
        t1.count = 10; t1.index = 0; t1.type = 1;
        t2.count = 4; t2.index = 2; t2.type = 1;
        t3.count = 9; t3.index = 2; t3.type = 1;
        shopLot.trips = {t1, t2, t3};
        CHECK(sim3.SetupPathFinderForLot(&finder, &shopLot));
        const FakePathFinder::Call* start = FindCall(finder, "SetStartRect");
        CHECK(start != nullptr && start->rect.x0 == 1 && start->rect.z0 == 2 && start->rect.z1 == 4);
        const FakePathFinder::Call* destinationFlag = FindCall(finder, "SetDestinationFlag");
        CHECK(destinationFlag != nullptr && destinationFlag->u == 2);         // the last trip's type 1
        CHECK(FindCall(finder, "SetMaxTripLength")->f == 90.0f);
        // index 2 is the heaviest (4 + 9 > 10): its cost array
        CHECK(finder.calls.back().name == "SetStartingCostArray");
        CHECK(finder.calls.back().p == sim3.MutableTunables().values_ee0.data());
        // a lot without trips after the refresh configures nothing
        FakeLot emptyLot;
        FakePathFinder finder2;
        CHECK(!sim3.SetupPathFinderForLot(&finder2, &emptyLot));
        CHECK(emptyLot.refreshes == 1 && finder2.calls.empty());
        // type 3 uses the secondary-path branch (flag 1, travel types 0x30)
        FakeLot busLot;
        cSC4TripData t4;
        t4.count = 3; t4.index = 1; t4.type = 3;
        busLot.trips = {t4};
        FakePathFinder finder3;
        CHECK(sim3.SetupPathFinderForLot(&finder3, &busLot));
        CHECK(FindCall(finder3, "SetFlag")->u == 1);
        bool saw30b = false;
        for (const FakePathFinder::Call& c : finder3.calls)
            if (c.name == "SetTravelTypeFlag" && c.u == 0x30) saw30b = true;
        CHECK(saw30b);
        CHECK(destinationFlag != nullptr && FindCall(finder3, "SetDestinationFlag")->u == 8);
        // a type that is neither a standard trip nor a bus/ferry one: the common setters run, the answer is false
        FakeLot oddLot;
        cSC4TripData t5;
        t5.count = 1; t5.index = 0; t5.type = 5;
        oddLot.trips = {t5};
        FakePathFinder finder4;
        CHECK(!sim3.SetupPathFinderForLot(&finder4, &oddLot));
        CHECK(FindCall(finder4, "SetFlag") == nullptr && FindCall(finder4, "SetStartingCostArray") != nullptr);
    }

    // ==== the city-file record of a city that did not come from a file (i386 0x00061498, version 41) ====
    {
        struct GridCity final : sc4::ISimGridCity {
            std::int32_t CitySizeXInCells() const override { return 8; }
            std::int32_t CitySizeZInCells() const override { return 8; }
            float CellSizeXMeters() const override { return 16.0f; }
            float CellSizeZMeters() const override { return 16.0f; }
        } gridCity;
        sc4::SetSimGridCity(&gridCity);
        const auto u32At = [](const std::vector<std::uint8_t>& b, std::size_t at) {
            std::uint32_t v = 0;
            for (int i = 3; i >= 0; --i) v = (v << 8) | (at + i < b.size() ? b[at + i] : 0);
            return v;
        };
        // the record with the serializer's object ids zeroed (it numbers the objects per save): the 6 + 8 + 2 grids around the
        // destination map, the edge densities and the job counters; no transit switches in this city
        const auto withoutIds = [&](std::vector<std::uint8_t> b) {
            const auto zero = [&](std::size_t at) { for (std::size_t i = at; i < at + 4 && i < b.size(); ++i) b[i] = 0; };   // 32-bit ids
            std::size_t at = 18;
            for (int i = 0; i < 6; ++i, at += 8) zero(at);
            at += 8 + std::size_t(u32At(b, at)) * u32At(b, at + 4);
            at += 4;
            for (int i = 0; i < 8; ++i, at += 8) zero(at);
            at += 4 + std::size_t(u32At(b, at)) * 70 + 36;
            for (int i = 0; i < 2; ++i, at += 8) zero(at);
            return b;
        };
        host.cellsX = host.cellsZ = 8;
        host.simDate = 731;
        cSC4TrafficSimulator fresh(&host, &random);
        const int departmentsBefore = host.departmentCalls;
        FerryWater8 recordWater;
        FakeLot ferryA, ferryB;
        SetUpFerries(host, recordWater, fresh, ferryA, ferryB);   // before Init: Init makes the water path finder
        CHECK(fresh.Init());
        // Init asks for the roads and mass transit departments with the tuned caps (default 1.2 each, TS29)
        CHECK(host.departmentCalls == departmentsBefore + 1 && host.roadsCap == 1.2f && host.transitCap == 1.2f);
        fresh.GetCongestionMap()->SetTractValue(3, 4, 77);
        // two linked ferry terminals with counters: the record keeps them (the fresh writer and the replayed record's live part)
        if (fresh.WaterPathFinder()) {
            cRZMessage2Standard init;
            init.SetType(kWaterPathMsgPostCityInit);
            fresh.WaterPathFinder()->DoMessage(&init);
        }
        fresh.DoLotActivated(&ferryA);
        fresh.DoLotActivated(&ferryB);
        CHECK(fresh.FerryTerminals().size() == 2);
        fresh.ApplyRoute(std::vector<std::uint8_t>{0x00, 1, 1, 0x80, 1, 0, 0x80, 2, 7}, 6, SC4RectInt32{1, 2, 1, 2}, 2, 6, 2, 0);
        fresh.SetLastMonthlyIncome(1234);
        fresh.UpdateIntersectionData();   // as the loaded copy's DoPostCityInit does: the dirty flag is clear in both saves
        for (int z : {2, 3, 4}) fresh.HealthyRoadCells().Insert(CellKey(1, z));
        fresh.DamagedRoadCells().Insert(CellKey(2, 3));
        fresh.DamagedRailCells().Insert(CellKey(3, 5));
        fresh.SetRoadPotholeCapacity(4);
        cSC4TrafficSimulator back(&host, &random);
        const std::vector<std::uint8_t> first = ThroughFile([&](auto& os) { return fresh.Write(os); }, [&](auto& is) { return back.Read(is); });
        CHECK(first.size() > 18 && first[0] == 41 && first[1] == 0 && u32At(first, 2) == 13 && u32At(first, 14) == 9);
        CHECK(u32At(first, 18 + 48) == 10 && u32At(first, 18 + 52) == 10);       // the destination map: (8 + 2) x (8 + 2)
        CHECK(back.GetLastMonthlyIncome() == 1234);
        // Init keeps the record's grids: the congestion value is back
        CHECK(back.Init() && back.GetCongestionMap() && back.GetCongestionMap()->GetTractValue(3, 4) == 77);
        CHECK(back.GetStrikeState() == cSC4TrafficSimulator::kStrikeNone);
        CHECK(back.FerryTerminals().size() == 2 && back.GetFerryTerminalCount(0) == 2);
        if (back.FerryTerminals().size() == 2 && fresh.FerryTerminals().size() == 2) {
            const auto& fa = fresh.FerryTerminals().front();
            const auto& ba = back.FerryTerminals().front();
            CHECK(ba.DepartureKey() == fa.DepartureKey() && ba.ArrivalKey() == fa.ArrivalKey() && ba.waterX == fa.waterX && ba.waterZ == fa.waterZ);
            CHECK(ba.type == fa.type && ba.travelTypes == fa.travelTypes && ba.lotX == fa.lotX && ba.lotZ == fa.lotZ);
            CHECK(ba.ridersCurrent == 12 && ba.links.size() == 1 && ba.neighborLinks.size() == 1);
            if (ba.links.size() == 1 && !fa.links.empty()) {
                CHECK(ba.links.front().route == fa.links.front().route && ba.links.front().cost == fa.links.front().cost);
                CHECK(ba.links.front().currentA == 6 && ba.links.front().key == fa.links.front().key);
            }
            if (ba.neighborLinks.size() == 1 && !fa.neighborLinks.empty())
                CHECK(ba.neighborLinks.front().fromEdge == fa.neighborLinks.front().fromEdge && ba.neighborLinks.front().innerX == 7);
            CHECK(back.FerryTerminals().back().links.front().currentB == 6);
            CHECK(back.FerryTerminalByDeparture(1, 7) == &back.FerryTerminals().back());
            CHECK(back.FerryTerminalByArrival(2, 7) == &back.FerryTerminals().back());
        }
        {   // the loaded record's cycle, densities and pools become live; the shared host's lots and connections of earlier blocks are gone
            const auto lots0 = host.lots[0], lots1 = host.lots[1];
            const auto listed = host.listed;
            const auto connections = host.allConnections;
            for (auto& m : host.lots) m.clear();
            host.listed.clear();
            host.allConnections.clear();
            back.DoPostCityInit();
            // the damaged and intact cells are the record's: nothing repairs a road because the city was loaded
            CHECK(back.HealthyRoadCells().Size() == 3 && back.DamagedRoadCells().Size() == 1 && back.IsRoadDamaged(2, 3));
            CHECK(back.DamagedRailCells().Size() == 1 && back.DamagedRailCells().Contains(CellKey(3, 5)));
            // its connections pass marked the whole city for the intersection data; the record keeps the last rectangle, so the
            // comparison below takes the fresh city's
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            fresh.GetIntersectionDirtyRect(x0, z0, x1, z1);
            back.InvalidateIntersectionData(x0, z0, x1, z1);
            back.UpdateIntersectionData();
            host.lots[0] = lots0;
            host.lots[1] = lots1;
            host.listed = listed;
            host.allConnections = connections;
        }
        CHECK(!first.empty() && withoutIds(ThroughFile([&](auto& os) { return back.Write(os); })) == withoutIds(first));
        {   // a city wider than 256 cells: the densities come back per travel type and direction, also past cell 255 (the keys need 41 bits)
            sc4::SetCityCellCounts(512, 512);
            Host wideHost;
            wideHost.cellsX = wideHost.cellsZ = 8;
            cSC4TrafficSimulator wideCity(&wideHost, &random), reloaded(&wideHost, &random);
            CHECK(wideCity.Init());
            for (int type = 0; type < 3; ++type)
                for (const bool evening : {false, true}) wideCity.EdgeDensityEntry(300, 310, type, evening).density = std::uint16_t(10 * type + evening + 1);
            TrafficEdgeDensity& edge = wideCity.EdgeDensityEntry(300, 310, 2, true);
            for (std::size_t i = 0; i < 16; ++i) {
                edge.last[i] = std::uint16_t(1000 + i);
                edge.current[i] = std::uint16_t(2000 + 300 * i);
            }
            const std::vector<std::uint8_t> rows = ThroughFile([&](auto& os) { return wideCity.Write(os); }, [&](auto& is) { return reloaded.Read(is); });
            g_saveNumberByNumber = true;   // an edge is written as it lies: the bytes are those of its numbers one by one
            CHECK(!rows.empty() && ThroughFile([&](auto& os) { return wideCity.Write(os); }) == rows);
            g_saveNumberByNumber = false;
            CHECK(reloaded.Init());
            CHECK(reloaded.LoadedDensityCapacityForTest() != 0);
            reloaded.DoPostCityInit();
            CHECK(reloaded.LoadedDensityCapacityForTest() == 0);   // the record's densities are not held a second time
            for (int type = 0; type < 3; ++type)
                for (const bool evening : {false, true})
                    CHECK(reloaded.GetTrafficEdgeDensity(300, 310, type, evening).density == 10 * type + evening + 1);
            sc4::SetCityCellCounts(256, 256);
        }
        // The statistics a record holds are read back (the advisor's congestion values exist before the first cycle after a load):
        // the record's published row 0, its pothole count and freight byte, patched in, are what the simulator publishes. The patched
        // copy holds null references (no class records needed in its file).
        {
            std::size_t at = 18;
            std::vector<std::size_t> refs;                           // the non-null references, 8 bytes each
            const auto ref = [&] { if (u32At(first, at)) { refs.push_back(at); at += 8; } else at += 4; };
            for (int i = 0; i < 6; ++i) ref();
            at += 8 + std::size_t(u32At(first, at)) * u32At(first, at + 4);
            const std::uint32_t volumes = u32At(first, at);
            at += 4;
            for (std::uint32_t i = 0; i < volumes + 2; ++i) ref();
            at += 4 + std::size_t(u32At(first, at)) * 70 + 36;
            ref(); ref();
            CHECK(u32At(first, at + 4) == 0);                        // no transit switches in this city
            at += 8;
            ref(); ref();                                            // the departments
            at += 36 + 9;
            for (int block = 0; block < 2; ++block) {
                at += 12;
                for (int set = 0; set < 2; ++set) at += 4 + 2 * std::size_t(u32At(first, at));
            }
            at += 255 + 80;                                          // the cycle position and the pacing counters
            const std::size_t records = at + 14 * 20;
            CHECK(u32At(first, records + 30) == 12);
            std::vector<std::uint8_t> patched;
            for (std::size_t i = 0; i < first.size();) {
                if (std::find(refs.begin(), refs.end(), i) != refs.end()) { patched.insert(patched.end(), 4, 0); i += 8; }
                else patched.push_back(first[i++]);
            }
            const std::size_t shift = 4 * refs.size(), stats = at - shift, rows = records - shift;
            const auto put32 = [&](std::size_t where, std::uint32_t v) { for (int i = 0; i < 4; ++i) patched[where + i] = std::uint8_t(v >> (8 * i)); };
            const auto putF = [&](std::size_t where, float f) { std::uint32_t v; std::memcpy(&v, &f, 4); put32(where, v); };
            putF(stats, 0.75f);                                      // row 0: average, congested, max cell, max
            put32(stats + 4, 3);
            put32(stats + 8, 2);
            put32(stats + 12, 5);
            putF(stats + 16, 1.5f);
            patched[rows] = 9;                                       // row 0's records
            patched[rows + 28] = 4;                                  // the pothole count
            patched[rows + 30 + 4 + 12 * 18 + 13] = 200;             // the freight byte
            cSC4TrafficSimulator loaded(&host, &random);
            ThroughFile([&](auto& os) { return os.SetVoid(patched.data(), std::uint32_t(patched.size())); }, [&](auto& is) { return loaded.Read(is); });
            const auto& row = loaded.PublishedStats()[0];
            CHECK(row.average == 0.75f && row.congested == 3 && row.maxX == 2 && row.maxZ == 5 && row.max == 1.5f && row.records == 9);
            CHECK(loaded.StatRoadPotholes() == 4 && loaded.StatsFreightTripLength() == 200);
        }
        {   // a saved transit switch comes back as it was saved, whatever its building's properties say now
            auto* building = new sc4::cSC4SimGrid<std::uint8_t>();   // any object a save can hold
            building->AddRef();
            building->Init();
            const auto lotsBefore = host.listed;
            const auto connections = host.allConnections;
            const auto lots0 = host.lots[0], lots1 = host.lots[1];
            for (auto& m : host.lots) m.clear();
            host.allConnections.clear();
            host.lotHasBuilding = true;
            cSCPropertyHelp::SetPropertyValue(&host.lotHolder, 0xe90e25a1u, std::vector<std::uint8_t>{0x81, 0x80, 0x00, 0x03, 0x82, 0x20, 0x03, 0x03});
            cSCPropertyHelp::SetPropertyValue(&host.lotHolder, 0xe90e25a3u, 500.0f);
            FakeLot station;
            station.rect = {4, 4, 5, 4};
            station.building = static_cast<cIGZUnknown*>(static_cast<sc4::cISC4SimGridBase*>(building));
            cSC4TrafficSimulator saver(&host, &random);
            CHECK(saver.Init());
            CHECK(saver.ActivateTransitSwitch(&station));
            CHECK(saver.DeactivateTransitSwitch(station.rect));
            CHECK(saver.ActivateTransitSwitch(&station));            // the second switch of this city: id 2
            CHECK(saver.SwitchIdAt(4, 4) == 2 && saver.SwitchIdAt(5, 4) == 2);
            auto& entry = saver.TransitSwitchEntry(2);
            entry.traffic = 80.0f; entry.capacity = 1234.0f; entry.cost = 3.0f; entry.toll = 0.5f; entry.usage = 121.0f; entry.percent = 0.25f;
            entry.accessX = 14; entry.accessZ = 1;
            cSC4TrafficSimulator loaded(&host, &random);
            ThroughFile([&](auto& os) { return saver.Write(os); }, [&](auto& is) {
                return loaded.Read(is) && !is.GetError() && is.GetRecord()->GetPosition() == is.GetRecord()->GetSize();
            });
            CHECK(loaded.LoadedSwitchCount() == 1);
            station.building = loaded.LoadedSwitchBuilding(0);       // the loaded city's own building object
            host.listed = {&station};
            CHECK(loaded.Init());
            loaded.DoPostCityInit();
            CHECK(loaded.TransitSwitches().size() == 1 && loaded.TransitSwitches().count(2) == 1);
            if (loaded.TransitSwitches().count(2)) {
                const auto& sw = loaded.TransitSwitches().at(2);
                CHECK(sw.traffic == 80.0f && sw.capacity == 1234.0f && sw.cost == 3.0f && sw.toll == 0.5f && sw.usage == 121.0f && sw.percent == 0.25f);
                CHECK(!sw.hasAccessPoint && sw.accessX == 14 && sw.accessZ == 1);
                CHECK(sw.rules.size() == 2 && sw.flags == 0x02 && sw.toMask == 0x0008);   // the building's two rules, not a second time
            }
            CHECK(loaded.SwitchIdAt(4, 4) == 2 && loaded.SwitchIdAt(5, 4) == 2 && loaded.SwitchIdAt(3, 4) == 0 && loaded.SwitchModeMaskAt(5, 4) == 0x01);
            FakeLot second;                                          // the next switch gets the next id, not a used one
            second.rect = {1, 1, 1, 1};
            CHECK(loaded.ActivateTransitSwitch(&second) && loaded.SwitchIdAt(1, 1) == 3);
            host.listed = lotsBefore;
            host.allConnections = connections;
            host.lots[0] = lots0;
            host.lots[1] = lots1;
            building->Release();
        }
        // DoMonthlySimulation (Windows 0x00718ac0) records the ferry riders of the last pass under 0xec0bdbf8
        back.SetFerryRiderTotal(37);
        host.history.clear();
        back.DoMonthlySimulation();
        CHECK(host.history.count(0xec0bdbf8) == 1 && host.history[0xec0bdbf8] == 37);
        fresh.Shutdown();
        back.Shutdown();
        host.cellsX = host.cellsZ = 0;
    }

    // ==== CommuteModeSplit: commuter trips with a route, by the travel types they used ====
    {
        cSC4TrafficSimulator split(&host, &random);
        FakeLot home, other;
        const auto trip = [](std::uint8_t type, std::uint8_t strategy, std::uint8_t kind, std::uint32_t count, std::uint32_t types, bool routed = true,
                             std::uint8_t flags = 9) {
            cSC4TripData t;
            t.type = type; t.index = strategy; t.kind = kind; t.count = count; t.extra = types; t.flags = flags;
            t.distance = float(count);
            if (routed) t.route = {0, 1, 1};
            return t;
        };
        home.trips = {trip(0, 0, 3, 10, 0x1),             // walked
                      trip(0, 0, 3, 5, 0x41),             // walked to the subway
                      trip(1, 1, 3, 7, 0x2),              // drove
                      trip(2, 2, 1, 4, 0x5),              // re-route pending, kept its walk + bus route
                      trip(0, 0, 0, 3, 0x2, false),       // still to search
                      trip(0, 0, 5, 2, 0x0, false),       // no route found
                      trip(0, 0, 3, 1, 0x12fc3c, true, 2)};   // a reachability probe: not commuters
        other.trips = {trip(3, 2, 3, 9, 0x10),            // freight
                       trip(1, 2, 3, 6, 0x8 | 0x1)};      // walked to the train
        host.listed = {&home, &other};
        const cSC4TrafficSimulator::ModeSplit s = split.CommuteModeSplit();
        CHECK(s.commuters == 10 + 5 + 7 + 4 + 3 + 2 + 6);
        CHECK(s.routed == 10 + 5 + 7 + 4 + 6 && s.unrouted == 5 && s.freight == 9);
        CHECK(s.minutes == 100 + 25 + 49 + 16 + 36);
        CHECK(s.byType[0] == 10 + 5 + 4 + 6 && s.byType[1] == 7 && s.byType[2] == 4 && s.byType[3] == 6 && s.byType[6] == 5);
        CHECK(s.walkOnly == 10 && s.transit == 5 + 4 + 6);
        CHECK(s.byStrategy[0][0] == 15 && s.byStrategy[0][1] == 5 && s.byStrategy[1][2] == 7 && s.byStrategy[2][0] == 10 && s.byStrategy[2][1] == 10);
        host.listed.clear();
    }

    {   // CheckForAccident (i386 0x00059a46): the published accident-prone intersections (FinishedAccidentProneList copies the
        // working list and clears it); an intersection outside the visible cells (min floored, max rounded up), one whose chance
        // the draw beats, or one without a network piece is passed over; the first that hits gets an accident of type 2 lasting
        // accidentDurationSeconds (10 s) and the 0x0c05e4c3 message, and the check stops there.
        cSC4TrafficSimulator acc(&host, &random);
        host.visible[0] = 160.0f; host.visible[1] = 160.0f; host.visible[2] = 330.0f; host.visible[3] = 330.0f;   // cells 10..21
        acc.AddIntersectionToAccidentProneList(5, 15, 1.0f);    // outside (x < 10)
        acc.AddIntersectionToAccidentProneList(15, 22, 1.0f);   // outside (z > 21)
        acc.AddIntersectionToAccidentProneList(12, 12, 0.0f);   // never hits
        acc.AddIntersectionToAccidentProneList(20, 20, 1.0f);   // no piece
        CHECK(acc.AccidentProneIntersections().empty());
        acc.FinishedAccidentProneList();
        CHECK(acc.AccidentProneIntersections().size() == 4);
        host.pieces = {{5, 15}, {15, 22}, {12, 12}};            // only the visible-cell test keeps the outside two out
        acc.ClearAccidentClock();
        acc.CheckForAccident();
        CHECK(host.accidents.empty() && host.accidentMessages.empty());
        host.pieces = {{20, 20}, {21, 21}};
        acc.AddIntersectionToAccidentProneList(21, 21, 1.0f);   // inside, on the rounded-up edge
        acc.FinishedAccidentProneList();
        CHECK(acc.AccidentProneIntersections().size() == 1);   // the new cycle's list replaced the old one
        acc.CheckForAccident();                                  // held back: the real-time spacing has not passed
        CHECK(host.accidents.empty());
        acc.ClearAccidentClock();
        acc.CheckForAccident();
        CHECK(host.accidents.size() == 1 && host.accidents[0] == (std::array<std::uint32_t, 4>{21, 21, 2, 10000}));
        CHECK(host.accidentMessages.size() == 1 && host.accidentMessages[0] == std::make_pair(21, 21));
    }

    // ==== ferries (traffic-network.md §4.9): two terminals on one lake and a neighbour's water connection ====
    {
        // 8 x 8 city: land x 0..3, water x 4..7 (one body, 10 m deep)
        struct GridCity final : sc4::ISimGridCity {
            std::int32_t CitySizeXInCells() const override { return 8; }
            std::int32_t CitySizeZInCells() const override { return 8; }
            float CellSizeXMeters() const override { return 16.0f; }
            float CellSizeZMeters() const override { return 16.0f; }
        } gridCity;
        sc4::SetSimGridCity(&gridCity);
        FerryWater8 water;
        Host fh;
        fh.cellsX = fh.cellsZ = 8;
        cSC4TrafficSimulator ferries(&fh, &random);
        FakeLot lotA, lotB, lotC;
        SetUpFerries(fh, water, ferries, lotA, lotB);   // the neighbour connection (8, 3) has the inner cell (7, 3)
        CHECK(ferries.Init());
        CHECK(ferries.WaterPathFinder() != nullptr);
        {   // the city's post-init message makes the whole depth map dirty (built at the first search)
            cRZMessage2Standard init;
            init.SetType(kWaterPathMsgPostCityInit);
            if (ferries.WaterPathFinder()) ferries.WaterPathFinder()->DoMessage(&init);
        }
        ferries.DoLotActivated(&lotA);
        CHECK(ferries.FerryTerminals().size() == 1 && ferries.GetFerryTerminalCount(0) == 1);
        ferries.DoLotActivated(&lotB);
        CHECK(ferries.FerryTerminals().size() == 2 && ferries.GetFerryTerminalCount(0) == 2 && ferries.GetFerryTerminalCount(1) == 0);
        const auto* a = ferries.FerryTerminalByDeparture(1, 0);
        const auto* b = ferries.FerryTerminalByDeparture(1, 7);
        CHECK(a && b && ferries.FerryTerminalByArrival(2, 7) == b);
        if (a && b) {
            CHECK(a->waterX == 4 && a->waterZ == 0 && b->waterX == 4 && b->waterZ == 7);
            CHECK(a->travelTypes == 1 && a->lotX == 1 && a->lotZ == 0);
            // linked both ways: 8 cells of water route = cost 0.08, keyed by the other's departure cell, landing on its arrival cell
            CHECK(a->links.size() == 1 && b->links.size() == 1);
            if (!a->links.empty() && !b->links.empty()) {
                const auto& ab = a->links.front();
                CHECK(ab.key == sc4::CellKey(1, 7) && ab.arrivalX == 2 && ab.arrivalZ == 7);
                CHECK(std::fabs(ab.cost - 0.08f) < 1e-6f);
                CHECK((ab.route == std::vector<std::uint8_t>{0x00, 4, 0, 0x40, 7, 0xff, 0x3f}));   // seven steps of z+1 (3)
                CHECK(b->links.front().key == sc4::CellKey(1, 0));
                CHECK((b->links.front().route == std::vector<std::uint8_t>{0x00, 4, 7, 0x40, 7, 0x55, 0x15}));   // z-1 (1)
                CHECK(ferries.GetFerryRouteBetweenTiles(1, 0, 2, 7) == &ab.route);
            }
            // the neighbour link: off-map (8, 3), edge (7, 3), 7 cells
            CHECK(a->neighborLinks.size() == 1 && b->neighborLinks.size() == 1);
            if (!a->neighborLinks.empty()) {
                const auto& n = a->neighborLinks.front();
                CHECK(n.x == 8 && n.z == 3 && n.innerX == 7 && n.innerZ == 3 && std::fabs(n.cost - 0.07f) < 1e-6f);
                CHECK(!n.toEdge.empty() && !n.fromEdge.empty());
                CHECK(ferries.GetFerryRouteBetweenTiles(1, 0, 8, 3) == &n.toEdge);
                CHECK(ferries.GetFerryRouteBetweenTiles(8, 3, 2, 0) == &n.fromEdge);
            }
            // the rebuild over the lot gave the departure cell the ferry wormhole bit and records for networks 0 and 1
            CHECK(ferries.CellConnections(1, 0).wormhole & 4);
            CHECK(ferries.GetNetworkInfo(0, 1, 0) && ferries.GetNetworkInfo(1, 1, 0));
            CHECK(!(ferries.CellConnections(2, 0).wormhole & 4));
            // the ferry phase at B's arrival cell (2, 7): the cell north of it carries a west-east walk and car connection.
            // Walkers (the passenger ferry's type) coming from the arrival side (entry 3) get every exit the other entries
            // have, and the arrival cell gets its exit north from every entry; cars lose their exits toward the terminal only.
            {
                auto& north = ferries.CellConnections(2, 6);
                const auto savedNorth = north;
                const auto savedArrival = ferries.CellConnections(2, 7);
                north.masks[0] = 0x0104;                    // walk: west -> east, east -> west
                north.masks[1] = 0x0104 | 0x0008 | 0x2000;  // car: the same, plus west -> south (the terminal) and south -> north
                ferries.CellConnections(2, 7).masks[0] = 0;
                ferries.FerryConnectionsChanged(SC4RectInt32{2, 7, 2, 7});
                CHECK(north.masks[0] == 0x5104);            // south -> east and south -> west added
                CHECK(ferries.CellConnections(2, 7).masks[0] == 0x2222);
                CHECK(north.masks[1] == 0x2104);            // the exit south is gone from every entry; entry south stays
                CHECK(ferries.CellConnections(2, 7).masks[1] == savedArrival.masks[1]);
                north = savedNorth;
                ferries.CellConnections(2, 7) = savedArrival;
            }
            // ApplyRoute: walk onto A's departure cell, jump (bit 7) to B's arrival cell: riders and the outbound link counter
            const std::vector<std::uint8_t> route{0x00, 1, 1, 0x80, 1, 0, 0x80, 2, 7};
            ferries.ApplyRoute(route, 5, SC4RectInt32{1, 2, 1, 2}, 2, 6, 0, 0);
            CHECK(a->ridersCurrent == 5);
            CHECK(a->links.front().currentA == 5 && a->links.front().currentB == 0);
            ferries.ApplyRoute(route, 3, SC4RectInt32{1, 2, 1, 2}, 2, 6, 2, 0);   // both ways: riders twice, B's link back counts too
            CHECK(a->ridersCurrent == 11);
            CHECK(a->links.front().currentA == 8 && b->links.front().currentB == 3);
            // a trip from the neighbour: off-map start (8, 3), first cell A's arrival cell beside it on one axis only -> no (8,3)
            // corner on z: (2,0) is not beside x 8; a start rect (3, 0) is beside along x: A's neighbour link counts
            const std::vector<std::uint8_t> inbound{0x00, 2, 0};
            ferries.ApplyRoute(inbound, 4, SC4RectInt32{3, 0, 3, 0}, 2, 0, 0, 0);
            CHECK(a->neighborLinks.front().currentA == 0);   // (3, 0) is neither the off-map cell nor the edge cell of the link
        }
        // removal: the lot goes, its terminal and the link back to it go
        ferries.DoLotDeactivated(&lotA);
        CHECK(ferries.FerryTerminals().size() == 1 && ferries.GetFerryTerminalCount(0) == 1);
        CHECK(ferries.FerryTerminalByDeparture(1, 0) == nullptr && ferries.FerryTerminalByArrival(2, 0) == nullptr);
        if (const auto* left = ferries.FerryTerminalByDeparture(1, 7)) CHECK(left->links.empty() && left->neighborLinks.size() == 1);
        // Windows 0x00723fe6 / 0x0071e4ac: a station item joins the budget when its lot is activated and its cost joins
        // the total the strike check reads; the other purpose is tried only when the lot has no station item, and adds
        // nothing to the total; deactivation removes both and takes the station's cost back out
        {
            const std::int64_t before = ferries.StrikeEligible();
            fh.budgetCalls.clear();
            fh.budgetItems = {{sc4::kBudgetPurposeTransitOther, 40}};
            ferries.DoLotActivated(&lotC);
            CHECK(ferries.StrikeEligible() == before);
            CHECK(fh.budgetCalls.size() == 1 && fh.budgetCalls[0] == std::make_pair('+', sc4::kBudgetPurposeTransitOther));
            fh.budgetItems = {{sc4::kBudgetPurposeTransitStation, 120}, {sc4::kBudgetPurposeTransitOther, 40}};
            fh.budgetCalls.clear();
            ferries.DoLotActivated(&lotC);
            CHECK(ferries.StrikeEligible() == before + 120);
            CHECK(fh.budgetCalls.size() == 1 && fh.budgetCalls[0] == std::make_pair('+', sc4::kBudgetPurposeTransitStation));
            fh.budgetCalls.clear();
            ferries.DoLotDeactivated(&lotC);
            CHECK(ferries.StrikeEligible() == before);
            CHECK(fh.budgetCalls.size() == 2 && fh.budgetCalls[0] == std::make_pair('-', sc4::kBudgetPurposeTransitStation) &&
                  fh.budgetCalls[1] == std::make_pair('-', sc4::kBudgetPurposeTransitOther));
            // the same through the lot state message, for a lot that is gone from the city when the message arrives
            fh.budgetCalls.clear();
            fh.messageLot = fh.cityLot = &lotC;
            cRZMessage2Standard state;
            state.SetType(0xe8bda2e7);
            state.SetData1(1);
            state.SetData2(3);
            ferries.DoMessage(&state);
            CHECK(ferries.StrikeEligible() == before + 120);
            fh.cityLot = nullptr;
            state.SetData1(3);
            state.SetData2(0);
            ferries.DoMessage(&state);
            CHECK(ferries.StrikeEligible() == before);
            CHECK(!fh.budgetCalls.empty() && fh.budgetCalls.back().first == '-');
            fh.messageLot = nullptr;
            fh.budgetItems.clear();
        }
        // a lot without all three markers is no terminal; a car ferry (type 1) carries Walk and Car
        lotC.rect = {0, 3, 1, 4};
        fh.props.push_back({0x2c520000, 0, 3});
        ferries.DoLotActivated(&lotC);
        CHECK(ferries.FerryTerminals().size() == 1);
        cSCPropertyHelp::SetPropertyValue(&fh.lotHolder, 0x0bd86fd3, std::uint8_t(2));   // type 2 never activates
        ferries.DoLotActivated(&lotA);
        CHECK(ferries.FerryTerminals().size() == 1);
        cSCPropertyHelp::SetPropertyValue(&fh.lotHolder, 0x0bd86fd3, std::uint8_t(1));
        ferries.DoLotActivated(&lotA);
        CHECK(ferries.FerryTerminals().size() == 2 && ferries.GetFerryTerminalCount(1) == 1);
        if (const auto* car = ferries.FerryTerminalByDeparture(1, 0)) CHECK(car->travelTypes == 3 && car->links.empty());   // other type: no link
        ferries.Shutdown();
        CHECK(ferries.WaterPathFinder() == nullptr);
        sc4::SetSimGridCity(nullptr);
    }

    {   // reload routing loss (DECISIONS 2026-12-21): DoPostCityInit recomputes days = lots/18 as the original does (Mac 0x100081f7f), which
        // in a city wider than 256 cells is ~6x the saved count, so each day ended after one slice and state 18 never finished. There a
        // saved state-18 cycle keeps its days and its place; a city of 256 cells or fewer still recomputes lots/18.
        struct GridCity final : sc4::ISimGridCity {
            std::int32_t CitySizeXInCells() const override { return 8; }
            std::int32_t CitySizeZInCells() const override { return 8; }
            float CellSizeXMeters() const override { return 16.0f; }
            float CellSizeZMeters() const override { return 16.0f; }
        } gridCity;
        sc4::SetSimGridCity(&gridCity);
        for (const bool wide : {true, false}) {
            Host lh;
            lh.cellsX = lh.cellsZ = 8;
            std::vector<FakeLot> lots(54);   // lots/18 = 3
            for (FakeLot& lot : lots) lh.listed.push_back(&lot);
            sc4::SetCityCellCounts(wide ? 512 : 256, wide ? 512 : 256);
            cSC4TrafficSimulator sim(&lh, &random);
            CHECK(sim.Init());
            sim.SetLoadedCycleForTest(18, 9, 500, 4, 230);   // state 18, saved days 9 (lots/18 = 3), day 4, 230 of 500 searched
            sim.DoPostCityInit();
            CHECK(sim.CycleState() == 18);
            CHECK(sim.Processed() == 230);
            CHECK(sim.Days() == (wide ? 9u : 3u));
            sc4::SetCityCellCounts(256, 256);
        }
        sc4::SetSimGridCity(nullptr);
    }

    {   // the confirm phase's pace (WorkOnConfirmTrips 0x1000866ba is timer-bound, no count): a slice is a fixed amount of work
        // (64 x 570 = 36,480), 4 a source and 2 a trip, so 6,000 unrouted two-trip sources (8 each) take 4,560 on day 1 and the rest
        // on day 2 (the 20-trip quota is met), where the old 256-trip slice took 128 a day for 47 days.
        // The counted clock makes the 4 ms day timer deterministic; only calls that finish a day (return true) count as days.
        platform::FixedStepClock& clock = platform::FixedStepState();
        const bool wasOn = clock.on;
        clock.on = true;
        clock.owner = std::this_thread::get_id();
        Host ch;
        ch.cellsX = ch.cellsZ = 8;
        cSC4TrafficSimulator confirm(&ch, &random);
        confirm.InitGrid(8, 8);
        std::vector<FakeLot> many(6000);
        for (FakeLot& lot : many) {
            cSC4TripData trip;
            trip.kind = 0;
            trip.count = 1;
            lot.trips.push_back(trip);
            lot.trips.push_back(trip);
            ch.listed.push_back(&lot);
        }
        confirm.SetPassTotal(2000);   // the last cycle's trips: 100 quota days of 20
        int days = 0, firstDay = 0;
        for (int calls = 0; confirm.CycleState() != 17 && calls < 2000; ++calls) {
            if (!confirm.DoDailySimulation()) continue;
            if (++days == 1) for (FakeLot& lot : many) firstDay += lot.refreshes;   // day 1: state 0, then the first confirm slice
        }
        bool once = true;   // no source skipped or done twice where a slice ends
        for (FakeLot& lot : many) once = once && lot.refreshes == 1;
        CHECK(confirm.CycleState() == 17 && once);
        CHECK(firstDay == 4560);   // 36,480 / 8
        CHECK(days == 2);
        clock.on = wasOn;
    }

    {   // a fresh small city's confirm pass leaves state 16 within one simulated day, as the original's does (OCB-D2 city A: ~3,560 sources, ~1,900
        // of them with one unrouted trip): 3,560 x 4 + 1,900 x 2 = 18,040 of a slice's 36,480.
        platform::FixedStepClock& clock = platform::FixedStepState();
        const bool wasOn = clock.on;
        clock.on = true;
        clock.owner = std::this_thread::get_id();
        Host sh;
        sh.cellsX = sh.cellsZ = 8;
        cSC4TrafficSimulator small(&sh, &random);
        small.InitGrid(8, 8);
        std::vector<FakeLot> many(3560);
        for (std::size_t i = 0; i < many.size(); ++i) {
            if (i < 1900) {
                cSC4TripData trip;
                trip.kind = 0;
                trip.count = 1;
                many[i].trips.push_back(trip);
            }
            sh.listed.push_back(&many[i]);
        }
        small.SetPassTotal(1900);
        int days = 0;
        for (int calls = 0; small.CycleState() != 17 && calls < 2000; ++calls) days += small.DoDailySimulation() ? 1 : 0;
        CHECK(small.CycleState() == 17 && days == 1);
        clock.on = wasOn;
    }

    {   // the same slice with real route bytes: a routed freight source also pays one per two route bytes each walk reads. Its 13-byte
        // route is read twice (ConfirmRoute, then ApplyRoute): 4 + 2 + 7 + 7 = 20 a source, and every fourth source (the first, here) is a
        // reroute pass that walks nothing (6), so 66 a group of 4: 552 groups spend 36,432 of 36,480, and the next four (6, 20, 20, 20) end
        // the slice at 2,212. Without the route charge a source costs 6, and the slice would confirm all 3,000.
        platform::FixedStepClock& clock = platform::FixedStepState();
        const bool wasOn = clock.on;
        clock.on = true;
        clock.owner = std::this_thread::get_id();
        Host rh;
        rh.cellsX = rh.cellsZ = 8;
        cSC4TrafficSimulator routed(&rh, &random);
        routed.InitGrid(8, 8);
        std::vector<FakeLot> many(3000);
        for (FakeLot& lot : many) {
            cSC4TripData trip;
            trip.kind = 3;
            trip.type = 3;
            trip.count = 0;   // no lot at the source cell and no trip count: capacity is still available
            trip.route = {0, 1, 1, 0x40, 32, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55};
            lot.trips.push_back(trip);
            rh.listed.push_back(&lot);
        }
        routed.SetPassTotal(2000);
        int days = 0, firstDay = 0;
        for (int calls = 0; routed.CycleState() != 17 && calls < 2000 && days < 1; ++calls) {
            if (!routed.DoDailySimulation()) continue;
            ++days;
            for (FakeLot& lot : many) firstDay += lot.refreshes;
        }
        CHECK(days == 1 && firstDay == 2212);
        clock.on = wasOn;
    }


    {   // the search phases' pace (WorkOnFullTrips 0x100086c64 is timer-bound): a slice is the work of about the original's 4 ms
        // deadline (64 x 570), in expanded path-finder nodes plus kSearchOverhead (55) a search, with no search floor. On the counted
        // clock (so the day timer is deterministic) only calls that finish a day count as days.
        platform::FixedStepClock& clock = platform::FixedStepState();
        const bool wasOn = clock.on;
        clock.on = true;
        clock.owner = std::this_thread::get_id();
        struct GridCity final : sc4::ISimGridCity {
            std::int32_t cells = 8;
            std::int32_t CitySizeXInCells() const override { return cells; }
            std::int32_t CitySizeZInCells() const override { return cells; }
            float CellSizeXMeters() const override { return 16.0f; }
            float CellSizeZMeters() const override { return 16.0f; }
        } gridCity;
        sc4::SetSimGridCity(&gridCity);
        // Runs one city's first cycle to the end of state 18; the days state 18 took and the most searches one call did.
        const auto searchDays = [](cSC4TrafficSimulator& sim, int& mostPerCall) {
            int days = 0;
            mostPerCall = 0;
            for (int calls = 0; calls < 20000; ++calls) {
                const std::uint32_t was = sim.CycleState();
                if (was != 18 && days > 0) break;
                const std::uint64_t before = sim.Processed();
                const bool dayDone = sim.DoDailySimulation();
                if (was == 18 || sim.CycleState() == 18) mostPerCall = std::max(mostPerCall, int(sim.Processed() - before));
                if (was == 18 && (dayDone || sim.CycleState() != 18)) ++days;   // the last day goes on to the next states
            }
            return days;
        };
        {   // a fresh city: 1,500 sources whose searches fail at once (no network), so each costs kSearchOverhead (55): a slice
            // (one a day, the quota is 18) ends at its 36,480 work after 664 searches, and state 18 takes 3 days (64 a day: 24)
            Host fh;
            fh.cellsX = fh.cellsZ = 8;
            cSC4TrafficSimulator fresh(&fh, &random);
            CHECK(fresh.Init());
            std::vector<FakeLot> lots(1500);
            for (FakeLot& lot : lots) {
                cSC4TripData trip;
                trip.kind = 0;
                trip.count = 1;
                lot.rect = {2, 2, 2, 2};
                lot.trips.push_back(trip);
                fh.listed.push_back(&lot);
            }
            int most = 0;
            const int days = searchDays(fresh, most);
            int failed = 0;
            for (FakeLot& lot : lots) failed += lot.trips.front().kind == 5;
            CHECK(failed == 1500);
            CHECK(most == 664);
            CHECK(days == 3);
        }
        // Runs `free` sources whose searches fail at once, then `costly` ones whose searches flood a width x depth road grid with no
        // destination and fail; the searches of each day of state 18 (at most 40), and the nodes a costly search expands.
        const auto floodDays = [&](int free, int costly, int width, int depth, std::uint64_t& nodes) {
            gridCity.cells = 40;
            Host rh;
            rh.cellsX = rh.cellsZ = 40;
            cSC4TrafficSimulator roads(&rh, &random);
            CHECK(roads.Init());
            roads.MutableTunables().inverseMaximumSpeed[1][0] = 0.0001f;   // cars on roads, slow enough to stay inside the trip cap
            for (int x = 2; x < 2 + width; ++x)   // the roads, beside the costly sources at (1, 20)
                for (int z = 20 - depth / 2; z < 20 - depth / 2 + depth; ++z) {
                    roads.CellConnections(x, z).masks[1] = 0xffff;
                    roads.AddNetworkInfo(1, x, z)->inverseCapacity = 0.001f;
                }
            FakeLot sink;   // the one destination, a lot at (0, 39) off the roads: every costly search floods the grid and fails
            sink.rect = {0, 39, 0, 39};
            rh.lots[0][{0, 39}] = &sink;
            roads.CellTripFlags().Set(1, 40, 1);
            roads.ConnectionCounts()[0] = 1;
            std::vector<FakeLot> lots(std::size_t(free + costly));
            for (std::size_t i = 0; i < lots.size(); ++i) {
                cSC4TripData trip;
                trip.kind = 0;
                trip.count = 1;
                trip.index = 1;
                lots[i].rect = int(i) < free ? SC4RectInt32{0, 0, 0, 0} : SC4RectInt32{1, 20, 1, 20};   // no road within reach / beside it
                lots[i].trips.push_back(trip);
                rh.listed.push_back(&lots[i]);
            }
            std::vector<std::uint32_t> perDay;
            for (int calls = 0; calls < 20000 && perDay.size() < 40; ++calls) {
                const std::uint32_t was = roads.CycleState(), before = roads.Processed();
                const bool dayDone = roads.DoDailySimulation();
                if (was != 18) continue;
                if (perDay.empty() || dayDone) perDay.push_back(0);
                perDay.back() += roads.Processed() - before;
                if (roads.CycleState() != 18) break;
            }
            nodes = roads.SearchNodes() / std::max<std::uint32_t>(1, roads.Processed() - std::uint32_t(free));
            std::printf("costly searches: %llu nodes each; per day:", (unsigned long long)nodes);
            for (std::uint32_t n : perDay) std::printf(" %u", n);
            std::printf("\n");
            return perDay;
        };
        std::uint64_t nodes = 0;
        {   // OCB-D2 city A's first cycle: 360 free searches, then failing freight trips of ~14,300 nodes (the original: 362 searches on
            // the first day, then 2 a day). While the count is ahead of the 18-a-day quota a day does only the 2-3 its work buys
            // (the 64-search floor made it 64), then the quota holds it at 18.
            const std::vector<std::uint32_t> perDay = floodDays(360, 200, 31, 31, nodes);
            CHECK(nodes > 13000 && nodes < 16000);
            CHECK(perDay.size() >= 30 && perDay[0] == 362);
            for (std::size_t d = 1; d < 15 && d < perDay.size(); ++d) CHECK(perDay[d] == 2 || perDay[d] == 3);
        }
        {   // OCB-D2 city B's first cycle: 2,031 searches of ~180 nodes. The original's search phase was over by its 13th day (1,711
            // done after 10); 12,160 work a day took 34.
            const std::vector<std::uint32_t> perDay = floodDays(0, 2031, 6, 3, nodes);
            CHECK(nodes > 150 && nodes < 210);
            CHECK(perDay.size() >= 10 && perDay.size() <= 13);
        }
        {   // native (hugegrowth mod): with k = 4 the search slice's work budget is x 4 (there is no 64-search floor now), so the
            // same cheap searches run 2,654 a call (k = 1: 664, above) and 3,000 sources take 2 days
            gridCity.cells = 8;
            Host kh;
            kh.cellsX = kh.cellsZ = 8;
            kh.growthScale = 4;
            cSC4TrafficSimulator scaled(&kh, &random);
            CHECK(scaled.Init());
            std::vector<FakeLot> lots(3000);
            for (FakeLot& lot : lots) {
                cSC4TripData trip;
                trip.kind = 0;
                trip.count = 1;
                lot.rect = {2, 2, 2, 2};
                lot.trips.push_back(trip);
                kh.listed.push_back(&lot);
            }
            int most = 0;
            const int days = searchDays(scaled, most);
            int failed = 0;
            for (FakeLot& lot : lots) failed += lot.trips.front().kind == 5;
            CHECK(failed == 3000);
            CHECK(most == 2654);
            CHECK(days == 2);
        }
        sc4::SetSimGridCity(nullptr);
        clock.on = wasOn;
    }

    // ==== the commercial traffic map (state 2): every block as with the original's 48 cells looked up around it ====
    struct SizedCity final : sc4::ISimGridCity {
        int size;
        explicit SizedCity(int cells) : size(cells) { sc4::SetCityCellCounts(cells, cells); sc4::SetSimGridCity(this); }
        ~SizedCity() override { sc4::SetSimGridCity(nullptr); sc4::SetCityCellCounts(256, 256); }
        std::int32_t CitySizeXInCells() const override { return size; }
        std::int32_t CitySizeZInCells() const override { return size; }
        float CellSizeXMeters() const override { return 16.0f; }
        float CellSizeZMeters() const override { return 16.0f; }
    };
    for (const int size : {64, 256, 512, 1024}) {
        const SizedCity grids(size);
        Host mapHost;
        mapHost.cellsX = mapHost.cellsZ = size;
        cSC4TrafficSimulator city(&mapHost, &random);
        CHECK(city.Init());
        const bool wide = size > 256;
        std::mt19937 draw(static_cast<unsigned>(size));
        // one cell in eight has every travel type, past the east edge too; every other 32-cell square has small values only
        for (int x = 0; x < (wide ? size + 2 : std::min(size + 2, 256)); ++x)
            for (int z = 0; z < size; ++z) {
                if (draw() % 8 != 0) continue;
                for (int type = 0; type < 9; ++type)
                    for (const bool evening : {false, true}) {
                        const unsigned shift = ((x ^ z) & 32) ? 8 : draw() % 16;
                        city.EdgeDensityEntry(x, z, type, evening).density = std::uint16_t((draw() & 0xffff) >> shift);
                    }
            }
        const auto density = [&](int x, int z, int type, bool evening) {
            return city.GetTrafficEdgeDensity(wide ? x : x & 0xff, wide ? z : z & 0xff, type, evening).density;
        };
        const auto value = [&](int x, int z, bool evening) {   // the pass as it was
            const std::uint16_t road = std::uint16_t(density(x, z, 1, evening) + density(x, z, 2, evening) + density(x, z, 4, evening));
            return std::max({road, density(x, z, 7, evening), density(x, z, 8, evening)});
        };
        for (const float scale : {1.0f / 256, 1.0f}) {   // large values, then small ones exactly
            city.MutableTunables().commercialTrafficScale = scale;
            city.SetLoadedCycleForTest(2, 0, 0, 0, 0);
            city.DoPostCityInit();
            auto began = std::chrono::steady_clock::now();
            // at 512 a 1 ms slice ends in the table read; more traffic then grows the hash table under it, so it starts over
            if (size == 512 && scale < 1) {
                CHECK(!city.WorkOnSimCycle(cSC4LimitTimer(1)));
                const TrafficEdgeDensity* none = &city.GetTrafficEdgeDensity(0, 0, 100, false);
                for (int x = 0; x < size; ++x)
                    for (int z = 0; z < size; ++z) {
                        if (&city.GetTrafficEdgeDensity(x, z, 1, false) != none) continue;   // empty cells: nothing read changes
                        for (const int type : {1, 7})
                            for (const bool evening : {false, true})
                                city.EdgeDensityEntry(x, z, type, evening).density = std::uint16_t((draw() & 0xffff) >> (draw() % 16));
                    }
            }
            CHECK(city.WorkOnSimCycle(cSC4LimitTimer::Unlimited()) && city.CycleState() == 4);
            const double passMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
            int differ = 0;
            began = std::chrono::steady_clock::now();
            for (int x0 = 0; x0 < size; x0 += 4)
                for (int z0 = 0; z0 < size; z0 += 4) {
                    std::uint16_t maxM = 0, maxE = 0;
                    for (int wz = std::max(0, z0 - 2); wz < std::min(size, z0 + 6); ++wz) {
                        const bool blockRow = z0 <= wz && wz < z0 + 4;
                        for (int wx = blockRow ? std::max(0, x0 - 2) : x0; wx <= (blockRow ? x0 + 5 : x0 + 3); ++wx) {
                            maxM = std::max(maxM, value(wx, wz, false));
                            maxE = std::max(maxE, value(wx, wz, true));
                        }
                    }
                    const float v = std::nearbyint(float(std::uint16_t(maxM + maxE)) * scale);
                    differ += city.GetCommercialTrafficMap()->GetTractValue(x0 / 4, z0 / 4) != std::uint8_t(std::min(v, 255.0f));
                }
            const double oldMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
            CHECK(differ == 0);
            if (size == 1024) std::printf("state 2 at 1024: whole pass %.0f ms; the old look-ups alone %.0f ms\n", passMs, oldMs);
        }
    }
    {   // a road bulldozed between two slices of the pass: the blocks still to come no longer count its traffic
        const SizedCity grids(256);
        Host mapHost;
        mapHost.cellsX = mapHost.cellsZ = 256;
        cSC4TrafficSimulator city(&mapHost, &random);
        CHECK(city.Init());
        city.EdgeDensityEntry(1, 1, 1, false).density = 500;
        city.EdgeDensityEntry(253, 253, 1, false).density = 500;
        city.SetLoadedCycleForTest(2, 0, 0, 0, 0);
        city.DoPostCityInit();
        platform::FixedStepClock& clock = platform::FixedStepState();
        const bool wasOn = clock.on;
        clock.on = true;
        clock.owner = std::this_thread::get_id();
        CHECK(!city.WorkOnSimCycle(cSC4LimitTimer(1)));   // a slice: the first cells only
        clock.on = wasOn;
        const float corners[4][3] = {{4048, 0, 4048}, {4064, 0, 4048}, {4064, 0, 4064}, {4048, 0, 4064}};   // cell 253, 253
        auto* road = new cSC4NetworkOccupant;
        road->AddRef();
        CHECK(road->Init(corners));
        road->SetNetworkFlag(cSC4NetworkOccupant::FlagForNetworkType(0));
        city.DoNetworkOccupantChanged(road, false);
        road->Release();
        CHECK(city.WorkOnSimCycle(cSC4LimitTimer::Unlimited()));
        CHECK(city.GetCommercialTrafficMap()->GetTractValue(0, 0) == 64 && city.GetCommercialTrafficMap()->GetTractValue(63, 63) == 0);
    }

    struct Roads {   // roads laid as steps from cell to cell; each cell's car movements are every way in to every other way out
        Host host;
        cSC4TrafficSimulator sim;
        std::set<std::tuple<int, int, int>> in, out;   // cell, side
        std::map<std::pair<int, int>, int> types;
        int size;
        Roads(cRZRandom& random, bool on, int cells = 16) : sim(&host, &random), size(cells) {
            host.cellsX = host.cellsZ = cells;
            host.realistic = on;
            CHECK(sim.Init());
            sim.DoPostCityInit();
            TrafficTunables& t = sim.MutableTunables();
            t.count_ec0 = 3;
            t.inverse_ec8 = {1 / 0.7f, 1 / 0.8f, 1 / 0.9f};
            t.inverse_e58.fill(1.0f / 1000);
            t.inverse_e58[10] = 1.0f / 2000;   // one-way
        }
        void Road(int x0, int z0, int x1, int z1, int type, bool twoWay) {
            const int dx = (x1 > x0) - (x1 < x0), dz = (z1 > z0) - (z1 < z0);
            const int side = dx < 0 ? 0 : dz < 0 ? 1 : dx > 0 ? 2 : 3;
            for (int x = x0, z = z0; x != x1 || z != z1; x += dx, z += dz)
                for (int back = 0; back < (twoWay ? 2 : 1); ++back) {
                    const int fx = back ? x + dx : x, fz = back ? z + dz : z, tx = back ? x : x + dx, tz = back ? z : z + dz;
                    out.insert({fx, fz, back ? side ^ 2 : side});
                    in.insert({tx, tz, back ? side : side ^ 2});
                    types.try_emplace({fx, fz}, type);
                    types.try_emplace({tx, tz}, type);
                }
        }
        void Ring(int x, int z, int span, int type = 10) {   // clockwise
            Road(x, z, x + span, z, type, false);
            Road(x + span, z, x + span, z + span, type, false);
            Road(x + span, z + span, x, z + span, type, false);
            Road(x, z + span, x, z, type, false);
        }
        void Cut(int x, int z, int side) {   // the step out of a cell through `side`
            out.erase({x, z, side});
            in.erase({x + (side == 2) - (side == 0), z + (side == 3) - (side == 1), side ^ 2});
        }
        // As a road change does: the cells of the rectangle afresh, then the intersection pass over it
        void Update(int x0, int z0, int x1, int z1) {
            for (const auto& [cell, type] : types) {
                const auto [x, z] = cell;
                if (x < x0 || x > x1 || z < z0 || z > z1) continue;
                unsigned mask = 0, count = 0;
                for (int e = 0; e < 4; ++e)
                    for (int w = 0; w < 4; ++w)
                        if (e != w && in.count({x, z, e}) && out.count({x, z, w})) mask |= 1u << (w + 4 * e), ++count;
                sim.CellConnections(x, z).masks[1] = std::uint16_t(mask);
                NetworkInfo* info = sim.AddNetworkInfo(1, x, z);
                info->pieceType = std::uint8_t(type);
                info->connectionCount = std::uint8_t(count);
                info->inverseCapacity = sim.MutableTunables().inverse_e58[std::size_t(type)];
            }
            sim.InvalidateIntersectionData(x0, z0, x1, z1);
            sim.UpdateIntersectionData();
        }
        void Update() { Update(0, 0, size - 1, size - 1); }
        int Capacity(int x, int z) const { return int(std::lround(sim.GetCapacity(1, x, z))); }
    };
    {   // the mod "realistic": small one-way rings are roundabouts and lose no junction capacity; off, the game's rule as it was
        const SizedCity grids(16);
        // a 3x3 ring at (5,5)-(7,7), two-way roads to the middle of each side
        const auto arms = [](Roads& r) {
            r.Ring(5, 5, 2);
            r.Road(1, 6, 5, 6, 0, true);
            r.Road(11, 6, 7, 6, 0, true);
            r.Road(6, 1, 6, 5, 0, true);
            r.Road(6, 11, 6, 7, 0, true);
        };
        Roads on(random, true), off(random, false);
        for (Roads* r : {&on, &off}) arms(*r), r->Update();
        CHECK(on.sim.Roundabout(5, 5) && on.sim.Roundabout(6, 5) && on.sim.Roundabout(5, 6) && !on.sim.Roundabout(6, 6) && !on.sim.Roundabout(4, 6));
        CHECK(!off.sim.Roundabout(5, 6));
        CHECK(on.Capacity(5, 6) == 2000 && on.Capacity(5, 5) == 2000 && on.Capacity(4, 6) == 1000 && on.Capacity(3, 6) == 1000);
        CHECK(off.Capacity(5, 6) == 1400 && off.Capacity(5, 5) == 1600 && off.Capacity(4, 6) == 800 && off.Capacity(3, 6) == 900);
        // broken far from the west and south joins, then closed again: each time as a road change's rectangle (2 cells) says
        const auto whole = [&](Roads& r) {
            std::vector<int> capacities;
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z) capacities.push_back(r.Capacity(x, z));
            return capacities;
        };
        const std::vector<int> closed = whole(on);
        on.Cut(6, 5, 2);
        on.Update(4, 3, 9, 7);
        CHECK(!on.sim.Roundabout(5, 6) && on.Capacity(5, 6) == 1400 && on.Capacity(6, 7) == 1400 && on.Capacity(6, 9) == 900);
        const std::vector<int> broken = whole(on);
        on.Update();
        CHECK(whole(on) == broken);
        on.Road(6, 5, 7, 5, 10, false);
        on.Update(4, 3, 9, 7);
        CHECK(on.sim.Roundabout(5, 6) && whole(on) == closed);

        // unrelated junctions near the ring keep their own penalty, on the ring too: two crossings on the west road
        Roads near(random, true);
        arms(near);
        near.Road(3, 4, 3, 8, 0, true);
        near.Road(2, 4, 2, 8, 0, true);
        near.Update();
        CHECK(near.sim.Roundabout(5, 6) && !near.sim.Roundabout(3, 6));
        CHECK(near.Capacity(3, 6) == 700 && near.Capacity(2, 6) == 700 && near.Capacity(4, 6) == 800 && near.Capacity(5, 6) == 1800);

        // a 2x2 ring in the map's corner
        Roads corner(random, true);
        corner.Ring(0, 0, 1);
        corner.Road(5, 0, 1, 0, 0, true);
        corner.Road(0, 5, 0, 1, 0, true);
        corner.Update();
        for (int x = 0; x < 2; ++x) CHECK(corner.sim.Roundabout(x, 0) && corner.sim.Roundabout(x, 1));
        CHECK(corner.Capacity(1, 0) == 2000 && corner.Capacity(2, 0) == 1000);
        corner.in.insert({0, 0, 0});   // a link off the map
        corner.Update();
        CHECK(!corner.sim.Roundabout(1, 1));

        // not roundabouts: a two-way loop, an avenue's, a highway's, an ordinary crossing, a ring a road goes through
        const auto plain = [&](auto lay) {
            Roads r(random, true);
            lay(r);
            r.Update();
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z)
                    if (r.sim.Roundabout(x, z)) return false;
            return true;
        };
        CHECK(plain([](Roads& r) {
            r.Road(5, 5, 7, 5, 0, true), r.Road(7, 5, 7, 7, 0, true), r.Road(7, 7, 5, 7, 0, true), r.Road(5, 7, 5, 5, 0, true);
        }));
        CHECK(plain([](Roads& r) { r.Ring(5, 5, 2, 6); }));
        CHECK(plain([](Roads& r) { r.Ring(5, 5, 1, 12); }));
        CHECK(plain([](Roads& r) { r.Road(1, 6, 11, 6, 0, true), r.Road(6, 1, 6, 11, 0, true); }));
        CHECK(plain([](Roads& r) { r.Ring(5, 5, 1), r.Road(1, 5, 5, 5, 0, true), r.Road(5, 1, 5, 5, 0, true); }));
        CHECK(plain([](Roads& r) { r.Ring(5, 5, 5); }));   // 6x6: too large

        // 4x4 and 5x5 count with an empty middle
        for (int span : {3, 4}) {
            Roads big(random, true);
            big.Ring(4, 4, span);
            big.Road(1, 6, 4, 6, 0, true);
            big.Update();
            CHECK(big.sim.Roundabout(4, 6) && big.sim.Roundabout(4 + span, 4 + span) && big.Capacity(4, 6) == 2000);
        }
        // not with anything built inside: a 5x5 whose middle is (5,5)-(7,7)
        Roads big(random, true);
        big.Ring(4, 4, 4);
        big.Road(1, 6, 4, 6, 0, true);
        big.Update();
        const std::vector<int> empty = whole(big);
        FakeLot house;
        // over the ring's east side and one cell inside; as the zone developer reports a new lot, then a deleted one
        big.host.lots[0][{7, 7}] = big.host.lots[0][{8, 7}] = &house;
        big.sim.InsideRingChanged(7, 7, 8, 7);
        big.sim.UpdateIntersectionData();
        const std::vector<int> built = whole(big);
        CHECK(!big.sim.Roundabout(4, 6) && built != empty);
        big.Update();
        CHECK(whole(big) == built);
        big.host.lots[0].clear();
        big.sim.InsideRingChanged(7, 7, 8, 7);
        big.sim.UpdateIntersectionData();
        CHECK(whole(big) == empty);
        const auto piece = [&](int type) {   // on the cell (5,7)
            auto* p = new cSC4NetworkOccupant;
            p->AddRef();
            const float corners[4][3] = {{80, 0, 112}, {80, 0, 128}, {96, 0, 128}, {96, 0, 112}};
            CHECK(p->Init(corners));
            p->SetNetworkFlag(cSC4NetworkOccupant::FlagForNetworkType(std::uint32_t(type)));
            big.host.network[{5, 7}] = p;
            return p;
        };
        cSC4NetworkOccupant* road = piece(0);
        CHECK(!big.sim.Roundabout(4, 6));
        cSC4NetworkOccupant* pipe = piece(4);
        CHECK(big.sim.Roundabout(4, 6));
        big.host.network.clear();
        for (cSC4NetworkOccupant* p : {road, pipe}) p->Release();
        // the far side broken: a road change's rectangle gives the same as everything afresh
        big.Cut(8, 6, 3);
        big.Update(6, 4, 10, 9);
        const std::vector<int> far = whole(big);
        big.Update();
        CHECK(!big.sim.Roundabout(4, 6) && whole(big) == far);

    }
    {   // a large road edit: the whole of a 256 city of streets four apart
        const SizedCity grids(256);
        double ms[2];
        for (const bool mod : {false, true}) {
            Roads big(random, mod, 256);
            for (int i = 0; i < 256; i += 4) big.Road(0, i, 255, i, 0, true), big.Road(i, 0, i, 255, 0, true);
            big.Update();
            big.sim.InvalidateIntersectionData(0, 0, 255, 255);
            const auto began = std::chrono::steady_clock::now();
            big.sim.UpdateIntersectionData();
            ms[mod] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        }
        std::printf("junctions at 256, the whole city: %.1f ms off, %.1f ms with the mod\n", ms[0], ms[1]);
    }

    TestRouteBatches();
    TestOutOfWork();
    TestOutOfWorkGrowth();
    TestHighways();
    TestTruckLoad();
    TestTrafficCircles();
    TestTurningLanes();
    TestRoadCurve();
    TestSecondSearch();   // last: its city teaches the sim's clock-check sites (static), which the slicing tests depend on
    TestShopProbe();
    TestShoppersRounds();
    TestShoppersTornDown();
    TestShoppersRoads();
    TestShoppersSmallHomes();
    TestShoppersSaved();
    TestShoppersCores();

    if (failures) return 1;
    std::printf("sc4_trafficsimulator: all passed\n");
    return 0;
}
