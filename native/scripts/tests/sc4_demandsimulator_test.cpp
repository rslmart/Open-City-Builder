// cSC4DemandSimulator — behavioural test: the demand channels are built from exemplars, linked through the
// economy-index table, refreshed from the lot census and the tax/economy modifiers, exported to the region,
// and serialized. The fake host gives every seam a deterministic answer.
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "rz/PortMemoryStreams.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/DemandSimulator.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
#define CHECK_NEAR(a, b) do { const double va = (a), vb = (b); if (!(std::fabs(va - vb) <= 1e-3)) { \
    std::printf("FAIL line %d: %s = %.6f, expected %.6f\n", __LINE__, #a, va, vb); ++failures; } } while (0)

namespace {

cGZPersistResourceKey Key(std::uint32_t type, std::uint32_t group, std::uint32_t instance) {
    return cGZPersistResourceKey{type, group, instance};
}

struct Exemplar {
    cSCPropertyHolder holder;
};

struct FakeLotState;

struct FakeOccupant final : IDemandOccupant {
    cISCPropertyHolder* holder = nullptr;
    cISCPropertyHolder* AsPropertyHolder() override { return holder; }
};

struct FakeLot : IDemandLot {
    bool hasCapacity = true;
    std::uint32_t buildingType = 0x42;
    std::int32_t wealth = 1;
    std::uint16_t capacity = 100;
    bool HasCapacity() const override { return hasCapacity; }
    std::uint32_t GetBuildingType(bool) const override { return buildingType; }
    std::int32_t GetOccupantWealth() const override { return wealth; }
    std::uint16_t GetCapacity(std::uint32_t, bool) const override { return capacity; }
};

struct FakeLotState final : IDemandLotState {
    std::uint32_t buildingType = 0x42;
    FakeOccupant occupant;
    std::uint32_t refs = 1;
    bool QueryInterface(std::uint32_t, void** out) override { *out = this; return true; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    std::uint32_t GetBuildingType(bool) override { return buildingType; }
    IDemandOccupant* GetBuilding() const override { return const_cast<FakeOccupant*>(&occupant); }
};

struct FakeCity final : IDemandRegionCity {
    int x = 0, z = 0, width = 10, height = 10;
    float workforce = 0.5f;
    float tax = 7.0f;
    std::map<std::uint32_t, int> population;
    std::map<std::uint32_t, int> extrapolated;
    std::map<std::uint32_t, int> allowable;
    std::vector<std::pair<std::uint32_t, float>> growth;
    void GetPosition(int& ox, int& oz) const override { ox = x; oz = z; }
    void GetCitySize(int& w, int& h) const override { w = width; h = height; }
    float WorkforcePercentage() const override { return workforce; }
    float GetTaxRate(std::uint32_t) const override { return tax; }
    int GetPopulation(std::uint32_t purpose) const override {
        auto it = population.find(purpose);
        return it == population.end() ? 0 : it->second;
    }
    int GetExtrapolatedPopulation(std::uint32_t purpose) const override {
        auto it = extrapolated.find(purpose);
        return it == extrapolated.end() ? 0 : it->second;
    }
    int GetAllowableExtrapolation(std::uint32_t purpose) const override {
        auto it = allowable.find(purpose);
        return it == allowable.end() ? 0 : it->second;
    }
    void ExtrapolateGrowth(std::uint32_t purpose, float amount) override { growth.emplace_back(purpose, amount); }
};

struct FakeConnection final : IDemandConnection {
    std::uint32_t type = 0;
    const void* city = nullptr;
    cISCPropertyHolder* holder = nullptr;
    cISCPropertyHolder* PropertyHolder() override { return holder; }
    std::uint32_t GetType() const override { return type; }
    const void* CityOnOtherSide() const override { return city; }
};

struct FakeDeveloper final : IDemandDeveloper {
    std::uint32_t type = 1;
    std::uint32_t developerType = 0x1010;
    cSC4Demand* source = nullptr;
    std::int16_t desirability = 100;
    std::uint32_t GetType() const override { return type; }
    std::uint32_t GetDeveloperType() const override { return developerType; }
    cSC4Demand* GetSourceDemand() const override { return source; }
    std::int16_t DesirabilityAt(unsigned, unsigned) const override { return desirability; }
};

struct FakeHistory {
    float minimum = 0.0f, maximum = 10.0f, average = 5.0f;
};

}  // namespace

struct FakeHost final : IDemandSimulatorHost {
    // the lot of a lot-state message: the test sends a FakeLotState (the game's host resolves a cISC4Lot)
    bool MessageLot(cIGZUnknown* unknown, std::uint32_t& buildingType, cISCPropertyHolder*& building) override {
        auto* lot = static_cast<FakeLotState*>(unknown);
        buildingType = lot->GetBuildingType(false);
        building = lot->occupant.holder;
        return true;
    }
    int buildingsInUse = 0;   // lots of building type 0x50
    void LotsInUse(const std::function<void(std::uint32_t, std::uint32_t, cISCPropertyHolder*)>& each) override {
        for (int i = 0; i < buildingsInUse; ++i) each(0x50, 1, nullptr);
        if (standing)
            for (const auto& [type, wealth] : *standing) each(type, wealth, LoadExemplar(buildingKeys[type]));
    }
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>* standing = nullptr;   // a ModCity's lots
    bool keepsRecord = false;                  // its file has the record of the figures too
    const DemandCounted* record = nullptr;     // the loaded file's
    bool SavedCounted(DemandCounted& out) override {
        if (record) out = *record;
        return record != nullptr;
    }
    std::map<cGZPersistResourceKey, std::unique_ptr<Exemplar>, cGZPersistResourceKeyOrder> exemplars;
    std::map<std::uint32_t, cGZPersistResourceKey> buildingKeys;
    std::vector<std::uint32_t> buildingTypes;
    std::set<std::uint32_t> notifications;
    std::vector<int> agents;
    int agentRemovals = 0;
    int shutdownCallbacks = 0;
    std::uint32_t day = 1000;
    std::uint64_t cycles = 0;
    std::uint64_t cycleStep = 0;         // the clock moves this far on every reading
    float msToCycles = 1000.0f;
    int cellX = 2, cellZ = 1;
    std::uint32_t airportTrips = 3, seaportTrips = 1;
    std::vector<FakeHistory> historyCalls;
    std::vector<std::pair<std::uint32_t, std::int32_t>> records;
    std::vector<std::uint32_t> queueLengths;
    std::map<std::uint32_t, float> nation;
    std::map<std::uint32_t, float> ordinance;
    std::vector<FakeConnection> connections;
    std::list<IDemandRegionCity*> allCities, connectedCities;
    IDemandRegionCity* currentCity = nullptr;
    std::map<std::uint32_t, cISCPropertyHolder*> propertyHolders;   // traffic property holders
    std::uint32_t trafficArrived = 0;
    std::map<std::uint32_t, const DemandBuildingProfile*> profiles;
    std::map<std::uint32_t, IDemandDeveloper*> developers;
    std::vector<IDemandDeveloper*> developerList;
    std::map<std::uint32_t, std::int32_t> lastBuildDay;
    std::map<std::uint32_t, IDemandLot*> lots;
    std::map<std::uint32_t, float> workforce, eq;
    std::vector<std::pair<std::uint32_t, std::int32_t>> posts;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> counted;            // the standing buildings
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> withoutMods;   // by instance and property: the pairs a built-in mod changes
    void CountedBuildings(std::vector<std::pair<std::uint32_t, std::uint32_t>>& out) override { out = counted; }
    bool PairsWithoutMods(const cGZPersistResourceKey& key, std::uint32_t property, std::vector<std::uint32_t>& pairs) override {
        const auto it = withoutMods.find({key.instance, property});
        if (it != withoutMods.end()) pairs = it->second;
        return it != withoutMods.end();
    }
    bool shippedNumbers = false;   // the slider "People and jobs" above 0
    bool CountAtShippedNumbers() override { return shippedNumbers; }
    bool sliderCity = false;       // the open city was founded with it
    bool SliderCity() override { return sliderCity; }

    Exemplar& MakeExemplar(const cGZPersistResourceKey& key) {
        auto& slot = exemplars[key];
        if (!slot) slot = std::make_unique<Exemplar>();
        return *slot;
    }
    Exemplar* Find(const cGZPersistResourceKey& key) {
        auto it = exemplars.find(key);
        return it == exemplars.end() ? nullptr : it->second.get();
    }

    void AddShutdownCallback(bool (*)(void*), void*) override { ++shutdownCallbacks; }
    void AddNotification(cIGZMessageTarget2*, std::uint32_t message) override { notifications.insert(message); }
    void RemoveNotification(cIGZMessageTarget2*, std::uint32_t message) override { notifications.erase(message); }
    void AddSimulatorAgent(cIGZMessageTarget2*, int interval) override { agents.push_back(interval); }
    void RemoveSimulatorAgent(cIGZMessageTarget2*) override { ++agentRemovals; }
    void PostMessage(std::uint32_t type, std::uint32_t data1, std::int32_t data2) override {
        posts.emplace_back(data1, data2);
        (void)type;
    }
    std::uint32_t CurrentDayNumber() override { return day; }
    std::uint64_t NowCycles() override { cycles += cycleStep; return cycles; }
    float MillisecondsToCycles() override { return msToCycles; }
    std::set<std::uint32_t> patched, once;   // by instance: the records a mods' packed file lists again, and those read once
    void ExemplarKeysOfType(std::uint32_t, std::vector<cGZPersistResourceKey>& out) override {
        for (const auto& entry : exemplars) out.insert(out.end(), patched.count(entry.first.instance) ? 2 : 1, entry.first);
    }
    bool ReadsOnce(const cGZPersistResourceKey& key) override { return once.count(key.instance) != 0; }
    cISCPropertyHolder* LoadExemplar(const cGZPersistResourceKey& key) override {
        Exemplar* exemplar = Find(key);
        return exemplar ? &exemplar->holder : nullptr;
    }
    void ReleaseExemplar(cISCPropertyHolder*) override {}
    void CityCellCount(int& x, int& z) override { x = cellX; z = cellZ; }
    std::uint32_t AirportTrips() override { return airportTrips; }
    std::uint32_t SeaportTrips() override { return seaportTrips; }
    IDemandRegionCity* CurrentRegionCity() override { return currentCity; }
    void HistoryMinMaxAverage(std::uint32_t, std::uint32_t, std::uint32_t, float& minimum, float& maximum,
                              float& average) override {
        FakeHistory h = historyCalls.empty() ? FakeHistory{} : historyCalls.front();
        minimum = h.minimum;
        maximum = h.maximum;
        average = h.average;
        historyCalls.push_back(h);
    }
    void HistoryRecord(std::uint32_t series, std::int32_t value) override { records.emplace_back(series, value); }
    void HistoryQueueLength(std::uint32_t series, std::uint32_t length) override {
        queueLengths.push_back(series);
        (void)length;
    }
    float NationDemandModifier(std::uint32_t purpose) override {
        auto it = nation.find(purpose);
        return it == nation.end() ? 0.0f : it->second;
    }
    float OrdinanceFactor(std::uint32_t property, std::uint32_t) override {
        auto it = ordinance.find(property);
        return it == ordinance.end() ? 0.0f : it->second;
    }
    void AllConnections(std::vector<IDemandConnection*>& out) override {
        for (FakeConnection& connection : connections) out.push_back(&connection);
    }
    void ConnectionsOfType(std::uint32_t type, std::vector<IDemandConnection*>& out) override {
        out.clear();   // as the real host does
        for (FakeConnection& connection : connections)
            if (connection.type == type) out.push_back(&connection);
    }
    void AllConnectedCities(std::list<IDemandRegionCity*>& out) override { out = allCities; }
    void ConnectedCities(std::list<IDemandRegionCity*>& out) override { out = connectedCities; }
    std::uint32_t TrafficArrived(cISCPropertyHolder*, std::uint32_t) override { return trafficArrived; }
    const DemandBuildingProfile* BuildingProfile(std::uint32_t type) override {
        auto it = profiles.find(type);
        return it == profiles.end() ? nullptr : it->second;
    }
    std::uint32_t DeveloperType(std::uint32_t purpose, std::int32_t wealth) override {
        switch (purpose) {
        case 1: return (wealth - 1) < 3 ? static_cast<std::uint32_t>((wealth - 1) * 0x10 + 0x1010) : 0;
        case 2: return (wealth - 1) < 3 ? static_cast<std::uint32_t>((wealth - 1) * 0x10 + 0x3110) : 0;
        case 3: return wealth == 2 ? 0x3320u : (wealth == 3 ? 0x3330u : 0u);
        case 5: return 0x4100;
        case 6: return 0x4200;
        case 7: return 0x4300;
        case 8: return 0x4400;
        default: return 0;
        }
    }
    IDemandDeveloper* Developer(std::uint32_t developerType) override {
        auto it = developers.find(developerType);
        return it == developers.end() ? nullptr : it->second;
    }
    void Developers(std::vector<IDemandDeveloper*>& out) override { out = developerList; }
    std::int32_t DayOfLastSuccessfulBuild(std::uint32_t developerType) override {
        auto it = lastBuildDay.find(developerType);
        return it == lastBuildDay.end() ? 0 : it->second;
    }
    IDemandLot* LotAt(int x, int z, int) override {
        auto it = lots.find(static_cast<std::uint32_t>(z) * 100u + static_cast<std::uint32_t>(x));
        return it == lots.end() ? nullptr : it->second;
    }
    float CellWorkforcePercent(unsigned x, unsigned z) override {
        auto it = workforce.find(static_cast<std::uint32_t>(z) * 100u + static_cast<std::uint32_t>(x));
        return it == workforce.end() ? 0.0f : it->second;
    }
    float CellEQ(unsigned x, unsigned z) override {
        auto it = eq.find(static_cast<std::uint32_t>(z) * 100u + static_cast<std::uint32_t>(x));
        return it == eq.end() ? 0.0f : it->second;
    }
    void AllBuildingTypes(std::vector<std::uint32_t>& out) override { out = buildingTypes; }
    bool BuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) override {
        auto it = buildingKeys.find(type);
        if (it == buildingKeys.end()) return false;
        key = it->second;
        return true;
    }
};

namespace {

// demand exemplar type property
void SetExemplarType(Exemplar& e, std::uint32_t type) {
    cSCPropertyHelp::SetPropertyValue(&e.holder, 0x10, type);
}

void AddDemandExemplar(FakeHost& host, std::uint32_t id, std::uint32_t group = 1) {
    Exemplar& e = host.MakeExemplar(Key(0x6534284a, group, id));
    SetExemplarType(e, 3);
    cSCPropertyHelp::SetPropertyValue(&e.holder, kDemandPropMax, std::int32_t{100});
    cSCPropertyHelp::SetPropertyValue(&e.holder, kDemandPropMin, std::int32_t{-100});
}

void AddIntProperty(FakeHost& host, const cGZPersistResourceKey& key, std::uint32_t id, std::int32_t value) {
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(key).holder, id, value);
}

// A built-in mod multiplies a factory's jobs (or a placed building's: a school's jobs, a port's supply), and is switched or moved between a save and the next load: the totals are those of a
// control city whose factories were all counted with the jobs of the day, building and demolishing afterwards keeps them so, and a
// city whose jobs did not change keeps its bytes.
constexpr std::uint32_t kFactory = 0x51, kUncounted = 0x53, kSchool = 0x54, kPort = 0x55;

struct ModCity {
    explicit ModCity(FakeHost& h) : host(h), sim(new cSC4DemandSimulator()) { sim->AddRef(); }
    ~ModCity() { sim->Shutdown(); sim->Release(); }
    void Change(std::uint32_t type, bool stands) {   // the totals take it up at the day's end (DoDemandIndexLinks)
        const std::pair<std::uint32_t, std::uint32_t> building{type, 1};
        if (stands) buildings.push_back(building);
        else buildings.erase(std::find(buildings.begin(), buildings.end(), building));
        FakeLotState lot;
        cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
        message->SetType(kDemandMessageLotStateChanged);
        message->SetIGZUnknown(&lot);
        message->SetData1(stands ? 1 : 3);
        message->SetData2(stands ? 2 : 1);
        message->SetData3(type);
        message->SetData4(1);
        CHECK(sim->DoMessage(message.get()));
        message->SetIGZUnknown(nullptr);
    }
    std::vector<unsigned char> Save(bool olderBuild = false) {
        host.counted = olderBuild ? decltype(buildings){} : buildings;   // an older build takes no share off
        PortMemoryOStream out;
        CHECK(sim->Write(out));
        hasRecord = false;
        if (host.keepsRecord && !olderBuild) KeepRecord();
        return {out.bytes().begin(), out.bytes().end()};
    }
    void KeepRecord() {
        host.standing = &buildings;
        hasRecord = cSC4DemandSimulator::ReadCountedRecord(sim->CountedRecord(), record);
        CHECK(hasRecord);
        host.standing = nullptr;
    }
    void Load(const std::vector<unsigned char>& bytes, const ModCity& saved) {
        host.counted = buildings = saved.buildings;
        PortMemoryIStream in(bytes.data(), bytes.size());
        CHECK(sim->Read(in));
        host.standing = &buildings;
        host.record = saved.hasRecord ? &saved.record : nullptr;
        CHECK(sim->Init());
        host.standing = nullptr;
        host.record = nullptr;
    }
    void CheckSame(const ModCity& control) const {
        for (cSC4DemandSimulator* each : {sim, control.sim}) each->DoDemandIndexLinks();
        for (std::uint32_t id : {0x4100u, 0x90003u, 0x2010u, 0x4c00u, 0x90005u}) {
            CHECK_NEAR(sim->GetDemand(id, 0)->QuerySupplyValue(), control.sim->GetDemand(id, 0)->QuerySupplyValue());
            CHECK_NEAR(sim->GetDemand(id, 0)->QueryDemandValue(), control.sim->GetDemand(id, 0)->QueryDemandValue());
        }
    }
    FakeHost& host;
    cSC4DemandSimulator* sim;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> buildings;
    DemandCounted record;
    bool hasRecord = false;
};

// The slider "People and jobs" (mod "realistic"): a home built for 100 holds 35 and a plant built for 100 offers 140. The rate a city
// tolerates and a cap read the city at the game's numbers with the slider on and as counted with it off. A link whose percent a mod
// changes passes on the percent of the day, whichever percent the save was made with.
constexpr std::uint32_t kHome = 0x56, kPlant = 0x57, kWorkersAsked = 0x90003;

void CheckShippedNumbers(bool keepsRecord) {
    cSC4DemandSimulator::ResetStaticStateForTest();
    FakeHost host;
    host.keepsRecord = keepsRecord;
    SetDemandSimulatorHost(&host);
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(kDemandTuningType, kDemandTuningGroup, kDemandTuningInstance)).holder, kDemandTunePropTaxCurve,
                                      std::vector<float>{0.0f, 0.0f, 1000.0f, 10.0f});   // a hundredth of the size
    for (std::uint32_t id : {0x1001u, 0x1010u, 0x3001u, 0x4001u, 0x4200u, 0x4201u, 0x4a00u, 0x24200u, kWorkersAsked}) AddDemandExemplar(host, id);
    const auto set = [&host](std::uint32_t id, std::uint32_t property, std::vector<std::uint32_t> values) {
        cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, id)).holder, property, values);
    };
    set(0x1001, kDemandPropLinkSum, {0x1010});
    set(0x4001, kDemandPropLinkSum, {0x4201});
    set(0x4a00, kDemandPropLinkCap, {0x24200});   // the plants' cap: room for 1000 jobs
    AddIntProperty(host, Key(0x6534284a, 1, 0x4a00), kDemandPropSupply, 1000);
    const auto askWorkers = [&](std::uint32_t percent, std::uint32_t shipped) {   // the plants' jobs use the cap and ask for workers
        set(0x4201, kDemandPropLinkSupply, {0x4a00, 100, kWorkersAsked, percent});
        host.withoutMods.erase({0x4201, kDemandPropLinkSupply});
        if (percent != shipped) host.withoutMods[{0x4201, kDemandPropLinkSupply}] = {0x4a00, 100, kWorkersAsked, shipped};
    };
    DemandBuildingProfile home, plant;
    home.purpose = 1;
    home.capacities = {{{0x1010, 35}}};
    plant.purpose = 6;
    plant.capacities = {{{0x4200, 140}}};
    host.profiles = {{kHome, &home}, {kPlant, &plant}};
    for (std::uint32_t type : {kHome, kPlant}) host.MakeExemplar(host.buildingKeys[type] = Key(0x6534284a, 2, type));
    host.withoutMods[{kHome, 0x27812834}] = {0x1010, 100};
    host.withoutMods[{kPlant, 0x27812834}] = {0x4200, 100};
    const auto build = [&host](ModCity& city) {   // four homes and three plants, every job taken
        CHECK(city.sim->Init());
        for (int i = 0; i < 4; ++i) city.Change(kHome, true);
        for (int i = 0; i < 3; ++i) city.Change(kPlant, true);
        city.sim->GetDemand(0x4201, 0)->AddToSupplyValue(3 * 140);
        host.counted = city.buildings;
        city.sim->CountShippedShares();
        city.sim->DoDemandIndexLinks();
    };
    askWorkers(100, 100);
    for (bool slider : {false, true}) {
        host.shippedNumbers = slider;
        ModCity city(host);
        build(city);
        CHECK_NEAR(city.sim->GetDemand(0x1001, 0)->QuerySupplyValue() + city.sim->GetDemand(0x4001, 0)->QuerySupplyValue(), 4 * 35 + 3 * 140);
        CHECK_NEAR(city.sim->GetNeutralTaxRate(), slider ? 7.0 : 5.6);                       // 4 x 100 + 3 x 100, or as counted
        CHECK_NEAR(city.sim->GetDemand(0x24200, 0)->GetDemandCap(), slider ? 0.3 : 0.42);   // 300 or 420 of the 1000
        CHECK_NEAR(city.sim->GetDemand(0x4a00, 0)->QueryDemandValue(), 3 * 140);             // the totals themselves stay as counted
    }
    for (const auto& [from, to] : {std::pair<std::uint32_t, std::uint32_t>{50, 50}, {50, 100}, {100, 50}}) {
        askWorkers(from, 100);
        ModCity city(host), loaded(host);
        build(city);
        CHECK_NEAR(city.sim->GetDemand(kWorkersAsked, 0)->QueryDemandValue(), 420 * from / 100);
        const std::vector<unsigned char> saved = city.Save();
        askWorkers(to, 100);
        loaded.Load(saved, city);
        CHECK_NEAR(loaded.sim->GetDemand(kWorkersAsked, 0)->QueryDemandValue(), 420 * to / 100);
        if (from == to) CHECK(loaded.Save() == saved);
        loaded.sim->GetDemand(0x4201, 0)->AddToSupplyValue(-140);   // a plant's jobs go
        loaded.sim->DoDemandIndexLinks();
        CHECK_NEAR(loaded.sim->GetDemand(kWorkersAsked, 0)->QueryDemandValue(), 280 * to / 100);
    }
    SetDemandSimulatorHost(nullptr);
}

// The mods' packed file lists a record it patches a second time: one to read once is read as without the file, another (CAM's) twice.
void CheckListedTwice() {
    cSC4DemandSimulator::ResetStaticStateForTest();
    FakeHost host;
    SetDemandSimulatorHost(&host);
    for (std::uint32_t id : {0x3001u, 0x4001u, 0x90003u, 0x90005u}) AddDemandExemplar(host, id);
    for (const auto& [from, to] : {std::pair<std::uint32_t, std::uint32_t>{0x3001, 0x90003}, {0x4001, 0x90005}})
        cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, from)).holder, kDemandPropLinkSupply, std::vector<std::uint32_t>{to, 100});
    host.patched = {0x3001, 0x4001};
    host.once = {0x3001};
    ModCity city(host);
    CHECK(city.sim->Init());
    for (std::uint32_t id : {0x3001u, 0x4001u}) city.sim->GetDemand(id, 0)->AddToSupplyValue(100);
    city.sim->DoDemandIndexLinks();
    CHECK_NEAR(city.sim->GetDemand(0x90003, 0)->QueryDemandValue(), 100);
    CHECK_NEAR(city.sim->GetDemand(0x90005, 0)->QueryDemandValue(), 200);
    SetDemandSimulatorHost(nullptr);
}

// Without the record of the figures (older builds' files) and with it.
void CheckModSwitches(bool keepsRecord) {
    cSC4DemandSimulator::ResetStaticStateForTest();
    FakeHost host;
    host.keepsRecord = keepsRecord;
    SetDemandSimulatorHost(&host);
    for (std::uint32_t id : {0x4100u, 0x90003u, 0x2010u, 0x4c00u, 0x90005u}) AddDemandExemplar(host, id);
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, 0x4100)).holder, kDemandPropLinkSupply,
                                      std::vector<std::uint32_t>{0x90003, 25});   // a quarter of the factories' jobs wants workers
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, 0x2010)).holder, kDemandPropLinkHi,
                                      std::vector<std::uint32_t>{0x90005, 50});   // half of the placed buildings' jobs is passed on
    host.buildingTypes = {kFactory, kUncounted, kSchool, kPort};
    for (std::uint32_t type : host.buildingTypes) host.MakeExemplar(host.buildingKeys[type] = Key(0x6534284a, 2, type));
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(host.buildingKeys[kUncounted]).holder, kDemandPropBuildingIgnoreCapacity, true);
    DemandBuildingProfile jobs;
    jobs.purpose = 5;
    host.profiles[kFactory] = host.profiles[kUncounted] = &jobs;
    const auto setStrength = [&](double strength) {
        jobs.capacities = {{{0x4100, static_cast<std::uint16_t>(100 * strength)}}};
        host.withoutMods.clear();
        if (strength != 1) host.withoutMods[{kFactory, 0x27812834}] = host.withoutMods[{kUncounted, 0x27812834}] = {0x4100, 100};
        const auto placed = [&](std::uint32_t type, std::uint32_t property, std::vector<std::uint32_t> pairs) {   // the first value is the mod's
            if (strength != 1) host.withoutMods[{type, property}] = pairs;
            pairs[1] = static_cast<std::uint32_t>(pairs[1] * strength);
            cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(host.buildingKeys[type]).holder, property, pairs);
        };
        for (std::uint32_t type : {kSchool, kUncounted}) placed(type, kDemandPropEffectDemand, {0x2010, 12, 0x4c00, 5});
        placed(kPort, kDemandPropEffectSupply, {0x4c00, 7});
        placed(kPort, kDemandPropEffectDemand, {0x2010, 3});   // but its float table says 2.5, with the mod too
    };
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(host.buildingKeys[kPort]).holder, kDemandPropEffectDemandAux, std::vector<float>{2.5f});
    const auto build = [](ModCity& city) {
        CHECK(city.sim->Init());
        for (std::uint32_t type : {kFactory, kSchool, kPort})
            for (int i = 0; i < 3; ++i) city.Change(type, true);
        city.sim->DoDemandIndexLinks();
        city.buildings.emplace_back(kUncounted, 1u);   // stands, but its lot changes no total
    };
    for (const auto& [from, to] : {std::pair<double, double>{1, 1}, {2, 2}, {1, 2}, {4, 2}, {2, 1}, {1, 0.5}, {0.5, 2}, {0.5, 1}}) {   // fewer than shipped too
        setStrength(from);
        ModCity city(host), loaded(host), control(host), again(host);
        build(city);
        const std::vector<unsigned char> saved = city.Save();
        if (from == 1) CHECK(saved == city.Save(true));   // without a mod: what every build writes
        setStrength(to);
        loaded.Load(saved, city);
        CHECK(loaded.sim->ModShareWasTakenOff() == (from != 1));
        build(control);
        if (from == to && from == 1) CHECK(loaded.sim->CorrectedTotals() == 0);
        loaded.CheckSame(control);
        if (from == to) CHECK(loaded.Save() == saved);
        if (keepsRecord) {   // as upstream's game saves it: the mods' share is in the totals and in the record
            setStrength(from);
            ModCity upstreams(host), opened(host);
            build(upstreams);
            const std::vector<unsigned char> bytes = upstreams.Save(true);
            upstreams.KeepRecord();
            setStrength(to);
            opened.Load(bytes, upstreams);
            opened.CheckSame(control);
        }
        // on the day of the load two are demolished and one rebuilt, and the city is saved before that day's changes are counted
        for (ModCity* each : {&loaded, &control})
            for (std::uint32_t type : {kFactory, kSchool, kPort})
                for (bool stands : {false, false, true}) each->Change(type, stands);
        again.Load(loaded.Save(), loaded);
        CHECK(again.sim->ModShareWasTakenOff() == (from != 1 || to != 1));   // the mark stays when the mod is off again
        loaded.CheckSame(control);
        again.CheckSame(control);
        for (std::uint32_t type : {kFactory, kSchool, kPort})
            for (int i = 0; i < 2; ++i) again.Change(type, false);
        ModCity empty(host);
        CHECK(empty.sim->Init());
        again.CheckSame(empty);
        CHECK(again.sim->GetDemand(0x2010, 0)->QueryDemandValue() == 0.0f && again.sim->GetDemand(0x4c00, 0)->QuerySupplyValue() == 0.0f);
    }
    // the mark of a city founded with the slider: one bit of one byte, beside the shares' mark in it, read before Init, gone once the
    // city is saved without the slider
    for (double strength : {1.0, 2.0}) {
        setStrength(strength);
        ModCity city(host), loaded(host), plain(host);
        build(city);
        const std::vector<unsigned char> old = city.Save();
        host.sliderCity = true;
        const std::vector<unsigned char> marked = city.Save();
        std::vector<int> differ;
        for (std::size_t i = 0; i < old.size() && old.size() == marked.size(); ++i)
            if (old[i] != marked[i]) differ.push_back(old[i] ^ marked[i]);
        CHECK(differ == std::vector<int>{4});
        host.counted = loaded.buildings = city.buildings;
        PortMemoryIStream in(marked.data(), marked.size());
        CHECK(loaded.sim->Read(in) && loaded.sim->FoundedWithSlider() && loaded.sim->Init() && loaded.sim->FoundedWithSlider());
        CHECK(loaded.sim->ModShareWasTakenOff() == (strength != 1) && loaded.Save() == marked);
        host.sliderCity = false;
        CHECK(loaded.Save() == old);
        plain.Load(old, city);
        CHECK(!plain.sim->FoundedWithSlider());
    }
    // the mod off, on and off again, with one of each demolished in every state
    {
        ModCity off(host), on(host), offAgain(host), empty(host);
        std::vector<unsigned char> saved;
        const ModCity* last = &off;
        for (const auto& [city, strength] : {std::pair<ModCity*, std::uint16_t>{&off, 1}, {&on, 3}, {&offAgain, 1}}) {
            setStrength(strength);
            if (city == &off) build(off);
            else city->Load(saved, *last);
            for (std::uint32_t type : {kFactory, kSchool, kPort}) city->Change(type, false);
            saved = city->Save();
            last = city;
        }
        on.sim->DoDemandIndexLinks();   // one of each is left there
        CHECK_NEAR(on.sim->GetDemand(0x2010, 0)->QueryDemandValue(), 3 * 12 + 2.5);
        CHECK_NEAR(on.sim->GetDemand(0x4c00, 0)->QuerySupplyValue(), 3 * 7);
        CHECK(empty.sim->Init());
        offAgain.CheckSame(empty);
    }
    // a mod that changes only placed buildings marks their jobs, not the capacities (ModsPostCityInit counts no map again)
    {
        setStrength(2);
        ModCity city(host), loaded(host), again(host);
        CHECK(city.sim->Init());
        city.Change(kSchool, true);
        loaded.Load(city.Save(), city);
        CHECK(loaded.sim->ModShareWasTakenOff(0x2010) && !loaded.sim->ModShareWasTakenOff(0x4100));
        city.Change(kFactory, true);
        again.Load(city.Save(), city);
        CHECK(again.sim->ModShareWasTakenOff(0x4100));
    }
    // a save an older build made with the mod on: every factory counted with the mod's jobs, or only the last one
    for (std::uint16_t before : {2, 1}) {
        setStrength(before);
        ModCity city(host), loaded(host);
        CHECK(city.sim->Init());
        city.Change(kFactory, true);
        city.Change(kFactory, true);
        city.sim->DoDemandIndexLinks();
        setStrength(2);
        city.Change(kFactory, true);   // built on the day of the save: still pending in it
        loaded.Load(city.Save(true), city);
        loaded.sim->DoDemandIndexLinks();
        CHECK_NEAR(loaded.sim->GetDemand(0x4100, 0)->QuerySupplyValue(), 600.0);
    }
    // supply that is not the buildings' (a tuning plugin's) stays, load after load
    {
        ModCity city(host), loaded(host), again(host);
        build(city);
        city.sim->GetDemand(0x4100, 0)->AddToSupplyValue(50.0f);
        city.sim->DoDemandIndexLinks();
        loaded.Load(city.Save(), city);
        again.Load(loaded.Save(), loaded);
        again.CheckSame(city);
    }
    SetDemandSimulatorHost(nullptr);
}

}  // namespace

// A mod changes a factory's jobs, or the share a link passes on, between two sessions: the totals follow.
void TestChangedFigures() {
    cSC4DemandSimulator::ResetStaticStateForTest();
    FakeHost host;
    SetDemandSimulatorHost(&host);
    for (std::uint32_t id : {0x4200u, 0x4201u, 0x2010u, 0x24200u, 0x24000u}) AddDemandExemplar(host, id);
    const auto setShare = [&](std::uint32_t percent) {
        cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, 0x4200)).holder, kDemandPropLinkSupply,
                                          std::vector<std::uint32_t>{0x2010, percent});
    };
    setShare(50);
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, 0x24000)).holder, kDemandPropLinkSum, std::vector<std::uint32_t>{0x4200});
    DemandBuildingProfile factory;
    factory.purpose = 6;
    factory.capacities.push_back({{0x4200, 40}});
    host.profiles[0x50] = &factory;
    const auto jobs = [&](std::uint16_t count) { factory.capacities[0][0x4200] = count; };

    auto* city = new cSC4DemandSimulator();
    city->AddRef();
    CHECK(city->Init());
    const auto total = [&] { return city->GetDemand(0x4200, 0)->QuerySupplyValue(); };
    const auto workers = [&] { return city->GetDemand(0x2010, 0)->QueryDemandValue(); };
    const auto sum = [&] { return city->GetDemand(0x24000, 0)->QuerySupplyValue(); };
    const auto factories = [&](int change) {   // built (1) or bulldozed (-1)
        host.buildingsInUse += change;
        city->UpdateCapacity(0x50, 1, change > 0);
        city->DoDemandIndexLinks();
    };
    DemandCounted saved;
    const auto save = [&] { CHECK(cSC4DemandSimulator::ReadCountedRecord(city->CountedRecord(), saved)); };
    factories(1);
    CHECK_NEAR(total(), 40.0);
    CHECK_NEAR(workers(), 20.0);
    save();
    CHECK(city->CorrectTotals(saved) == 0);      // nothing changed: nothing moves
    CHECK(city->CorrectIndustryTotals() == 0);

    jobs(80);                                    // the multiplier at x2
    CHECK(city->CorrectTotals(saved) == 1);
    CHECK_NEAR(total(), 80.0);
    CHECK_NEAR(workers(), 40.0);
    CHECK_NEAR(sum(), 80.0);
    factories(-1);
    CHECK_NEAR(total(), 0.0);
    CHECK_NEAR(workers(), 0.0);
    factories(1);
    factories(1);
    CHECK_NEAR(total(), 160.0);
    save();
    jobs(40);                                    // and off again
    CHECK(city->CorrectTotals(saved) == 1);
    CHECK_NEAR(total(), 80.0);
    CHECK_NEAR(workers(), 40.0);

    // a link's share: the demand it fed follows
    save();
    for (auto& [link, share] : saved.links) if (std::get<1>(link) == kDemandPropLinkSupply) share = 0.25f;   // as if the city was saved with 25%
    CHECK(city->CorrectTotals(saved) == 1);
    CHECK_NEAR(workers(), 60.0);
    // a sum that took the place of a share: the total was the same before, so it stays
    save();
    saved.links.erase({0x24000, kDemandPropLinkSum, 0x4200});
    saved.links[{0x4200, kDemandPropLinkLo, 0x24000}] = 1.0f;
    CHECK(city->CorrectTotals(saved) == 0);
    CHECK_NEAR(sum(), 80.0);

    // a city without the record, damaged earlier: far from the buildings' jobs, or below zero
    city->GetDemand(0x4200, 0)->SetSupplyValue(70.0f);
    CHECK(city->CorrectIndustryTotals() == 0);   // a few jobs of drift are the city's own
    city->GetDemand(0x4200, 0)->SetSupplyValue(20.0f);
    CHECK(city->CorrectIndustryTotals() == 1);
    CHECK_NEAR(total(), 80.0);
    host.buildingsInUse = 0;
    city->GetDemand(0x4200, 0)->SetSupplyValue(-10.0f);
    CHECK(city->CorrectIndustryTotals() == 1);
    CHECK_NEAR(total(), 0.0);

    // a damaged record is refused whole
    host.buildingsInUse = 1;
    const std::vector<std::uint32_t> good = city->CountedRecord();
    for (std::size_t length = 0; length < good.size(); ++length)
        CHECK(!cSC4DemandSimulator::ReadCountedRecord({good.begin(), good.begin() + static_cast<std::ptrdiff_t>(length)}, saved));
    std::vector<std::uint32_t> bad = good;
    bad[0] = 2;
    CHECK(!cSC4DemandSimulator::ReadCountedRecord(bad, saved));
    bad = good;
    bad[1] = 0xffffffffu;
    CHECK(!cSC4DemandSimulator::ReadCountedRecord(bad, saved));
    bad = good;
    bad[3] = 0x7fc00000u;   // not a number
    CHECK(!cSC4DemandSimulator::ReadCountedRecord(bad, saved));
    bad = good;             // a building's total twice, and a link's share twice
    bad.insert(bad.begin() + 2, good.begin() + 2, good.begin() + 5);
    ++bad[1];
    CHECK(!cSC4DemandSimulator::ReadCountedRecord(bad, saved));
    bad = good;
    bad.insert(bad.end(), good.end() - 4, good.end());
    ++bad[2 + 3 * good[1]];
    CHECK(!cSC4DemandSimulator::ReadCountedRecord(bad, saved));
    CHECK(city->Shutdown());
    city->Release();
    SetDemandSimulatorHost(nullptr);
}

int main() {
    setenv("SC4_FIXEDSTEP", "1", 1);   // the slices below end at an exact step: the clock is read at every one (platform/SimClock.h SliceSteps)
    TestChangedFigures();
    cSC4DemandSimulator::ResetStaticStateForTest();

    FakeHost host;
    SetDemandSimulatorHost(&host);

    // ---- the tuning exemplar -----------------------------------------------------------------------
    Exemplar& tuning = host.MakeExemplar(Key(kDemandTuningType, kDemandTuningGroup, kDemandTuningInstance));
    SetExemplarType(tuning, 0x1c);
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropTaxCurve,
                                      std::vector<float>{0.0f, 0.0f, 100.0f, 5.0f, 200.0f, 10.0f});
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropEconomyCurve,
                                      std::vector<float>{0.0f, 0.0f, 1.0f, 1.0f});
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropHistoryDays, std::uint32_t{90});
    std::vector<float> utilization(13, 0.0f);
    utilization[2] = 1.0f;
    utilization[6] = 2.0f;
    utilization[0] = 3.0f;
    utilization[11] = 4.0f;
    utilization[1] = 5.0f;
    utilization[7] = 6.0f;
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropUtilization, utilization);
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropSalaryWeights,
                                      std::vector<std::uint32_t>(12, 100u));

    // ---- the demand exemplars ----------------------------------------------------------------------
    for (std::uint32_t id : {0x1001u, 0x1010u, 0x1011u, 0x1020u, 0x1021u, 0x1030u, 0x1031u, 0x2000u, 0x3001u, 0x4001u,
                             0x2111u, 0x2112u, 0x2113u, 0x2114u, 0x2121u, 0x2122u, 0x2123u, 0x2124u,
                             0x2131u, 0x2132u, 0x2133u, 0x2134u,
                             0x3111u, 0x3121u, 0x3131u, 0x3321u, 0x3331u,
                             0x4101u, 0x4201u, 0x4301u, 0x4401u,
                             0x21010u, 0x21020u, 0x21030u, 0x23110u, 0x23120u, 0x23130u,
                             0x23320u, 0x23330u, 0x24100u, 0x24200u, 0x24300u, 0x24400u,
                             0x4800u, 0x4900u, 0x3800u,
                             0x12010u, 0x12020u, 0x12030u,
                             0x12111u, 0x12112u, 0x12113u, 0x12114u,
                             0x11010u, 0x13110u, 0x13111u,
                             0x90001u, 0x90002u, 0x90003u, 0x90004u, 0x90005u, 0x90006u,
                             0x90007u, 0x90008u, 0x90009u}) {
        AddDemandExemplar(host, id);
    }
    // the tax channels need a supply so that GetNeutralTaxRate() sees 100 + 50 + 50
    AddIntProperty(host, Key(0x6534284a, 1, 0x1001), kDemandPropSupply, 100);
    AddIntProperty(host, Key(0x6534284a, 1, 0x3001), kDemandPropSupply, 50);
    AddIntProperty(host, Key(0x6534284a, 1, 0x4001), kDemandPropSupply, 50);

    // link owner 0x90001: supply 10, demand 20, a 50% supply link to 0x90002 and a 25% supply->demand link
    // to 0x90003; 0x90005 demands a cap of 0.4 on 0x90006; 0x90007 sums the supply of 0x90008/0x90009.
    {
        Exemplar& owner = host.MakeExemplar(Key(0x6534284a, 1, 0x90001));
        SetExemplarType(owner, 3);
        cSCPropertyHelp::SetPropertyValue(&owner.holder, kDemandPropSupply, std::int32_t{10});
        cSCPropertyHelp::SetPropertyValue(&owner.holder, kDemandPropDemand, std::int32_t{20});
        cSCPropertyHelp::SetPropertyValue(&owner.holder, kDemandPropLinkLo, std::vector<std::uint32_t>{0x90002, 50});
        cSCPropertyHelp::SetPropertyValue(&owner.holder, kDemandPropLinkSupply, std::vector<std::uint32_t>{0x90003, 25});

        Exemplar& cap = host.MakeExemplar(Key(0x6534284a, 1, 0x90005));
        SetExemplarType(cap, 3);
        cSCPropertyHelp::SetPropertyValue(&cap.holder, kDemandPropSupply, std::int32_t{10});
        cSCPropertyHelp::SetPropertyValue(&cap.holder, kDemandPropDemand, std::int32_t{4});
        cSCPropertyHelp::SetPropertyValue(&cap.holder, kDemandPropLinkCap, std::vector<std::uint32_t>{0x90006});

        Exemplar& sum = host.MakeExemplar(Key(0x6534284a, 1, 0x90007));
        SetExemplarType(sum, 3);
        cSCPropertyHelp::SetPropertyValue(&sum.holder, kDemandPropLinkSum, std::vector<std::uint32_t>{0x90008, 0x90009});

        AddIntProperty(host, Key(0x6534284a, 1, 0x90008), kDemandPropSupply, 10);
        AddIntProperty(host, Key(0x6534284a, 1, 0x90009), kDemandPropSupply, 20);
    }

    // region-use flags for the census channels and the regional supply channel
    for (std::uint32_t id : {0x1011u, 0x2112u, 0x1021u, 0x1031u}) {
        cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, id)).holder,
                                          kDemandPropRegionUse, std::uint8_t{2});
    }
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, 0x21010)).holder,
                                      kDemandPropRegionUse, std::uint8_t{1});
    cSCPropertyHelp::SetPropertyValue(&host.MakeExemplar(Key(0x6534284a, 1, 0x31010)).holder,
                                      kDemandPropRegionUse, std::uint8_t{0});
    AddDemandExemplar(host, 0x31010);

    // ---- the building / occupant-effect exemplar ---------------------------------------------------
    const cGZPersistResourceKey buildingKey = Key(0x6534284a, 0x27812840, 0x42);
    {
        Exemplar& building = host.MakeExemplar(buildingKey);
        SetExemplarType(building, 2);
        cSCPropertyHelp::SetPropertyValue(&building.holder, kDemandPropEffectDemand,
                                          std::vector<std::uint32_t>{0x90002, 300});
        cSCPropertyHelp::SetPropertyValue(&building.holder, kDemandPropEffectDemandAux,
                                          std::vector<float>{0.5f});
        cSCPropertyHelp::SetPropertyValue(&building.holder, kDemandPropEffectSupply,
                                          std::vector<std::uint32_t>{0x90003, 200});
    }
    host.buildingTypes = {0x42};
    host.buildingKeys[0x42] = buildingKey;
    host.buildingKeys[0x43] = buildingKey;

    DemandBuildingProfile residentialProfile;
    residentialProfile.purpose = 1;
    residentialProfile.wealth = 1;
    residentialProfile.capacities.push_back({{0x1010, 100}, {0x1020, 40}});
    host.profiles[0x42] = &residentialProfile;

    FakeLot lot;
    host.lots[0] = &lot;                          // (x=0, z=0)
    host.lots[1] = &lot;                          // (x=1, z=0)
    host.workforce[0] = 0.5f;
    host.workforce[1] = 0.5f;
    host.eq[0] = 100.0f;                          // 100 / 50.1 + 1 = 2.996 -> bucket 2
    host.eq[1] = 100.0f;

    FakeDeveloper residentialDeveloper;
    host.developers[0x1010] = &residentialDeveloper;

    for (std::uint32_t purpose : {0x1010u, 0x1020u, 0x1030u, 0x3110u, 0x3120u, 0x3130u,
                                  0x3320u, 0x3330u, 0x4100u, 0x4200u, 0x4300u, 0x4400u})
        host.nation[purpose] = 0.25f;
    host.ordinance[0x2a651010] = 0.5f;            // 0x21010 only

    // ---- construction / interface ------------------------------------------------------------------
    auto* sim = new cSC4DemandSimulator();
    sim->AddRef();
    CHECK(sim->GetGZCLSID() == 0x2990bff2);
    CHECK(sim->GetSimulatorType() == 0x279681d7);
    CHECK(sim->State() == 3);
    void* iface = nullptr;
    CHECK(sim->QueryInterface(0x47967e16, &iface));
    CHECK(iface == static_cast<cISC4DemandSimulator*>(sim));
    static_cast<cIGZUnknown*>(iface)->Release();
    CHECK(sim->QueryInterface(0x452294aa, &iface));
    static_cast<cIGZUnknown*>(iface)->Release();
    CHECK(sim->QueryInterface(0xe4fda3d4, &iface));
    static_cast<cIGZUnknown*>(iface)->Release();
    CHECK(sim->QueryInterface(1, &iface));
    static_cast<cIGZUnknown*>(iface)->Release();
    CHECK(!sim->QueryInterface(0x12345678, &iface));

    // ---- Init --------------------------------------------------------------------------------------
    CHECK(sim->Init());
    CHECK(sim->IsInitialised());
    CHECK(host.shutdownCallbacks == 1);
    CHECK(host.notifications.size() == 5);
    CHECK((host.agents == std::vector<int>{0, 4, 6, 10}));
    CHECK(host.queueLengths.size() == 12);
    CHECK(sim->TaxCurve() && sim->EconomyCurve());
    CHECK(sim->HistoryDays() == 90);
    CHECK(sim->UtilizationWeights().size() == 13 && sim->UtilizationWeights()[2] == 1.0f);
    CHECK(sim->SalaryWeights()[0] == 100 && sim->SalaryWeights()[11] == 100);
    CHECK(sim->DemandsForTest().size() >= 30);

    // tax curve over the three neutral-tax supplies (100 + 50 + 50 = 200 -> 10)
    CHECK_NEAR(sim->GetNeutralTaxRate(), 10.0);
    CHECK(sim->GetDemand(0x21000, 0x10) == sim->GetDemand(0x21010, 0));
    CHECK(sim->GetDemand(0x21010, 0) == sim->DemandsForTest().at(0x21010));

    // DoDemandIndexLinks ran during Init: the sum link settled 0x90007 at 30, the cap at 0.4
    CHECK_NEAR(sim->GetDemand(0x90007, 0)->QuerySupplyValue(), 30.0);
    CHECK_NEAR(sim->GetDemand(0x90006, 0)->GetDemandCap(), 0.4);

    // applying the 0x90001 links by hand
    sim->GetDemand(0x90001, 0)->AddToSupplyValue(10.0f);
    sim->DoDemandIndexLinks();
    CHECK_NEAR(sim->GetDemand(0x90002, 0)->QuerySupplyValue(), 5.0);         // 10 * 50%
    CHECK_NEAR(sim->GetDemand(0x90003, 0)->QueryDemandValue(), 2.5);         // 10 * 25%

    // ---- occupant effects --------------------------------------------------------------------------
    auto* effectDemand = sim->GetDemand(0x90002, 0);
    auto* effectSupply = sim->GetDemand(0x90003, 0);
    const float demandNewBefore = effectDemand->QueryNewDemand();
    const float supplyNewBefore = effectSupply->QueryNewSupply();
    sim->AddAgentEffect(0x42, true, SC4Percentage(0.5f));
    CHECK_NEAR(effectDemand->QueryNewDemand(), demandNewBefore + 0.25);      // aux 0.5 * scale 0.5
    CHECK_NEAR(effectSupply->QueryNewSupply(), supplyNewBefore + 100.0);     // 200 * 0.5
    sim->UpdateOccupantEffects(0x42, SC4Percentage(1.0f), SC4Percentage(1.0f));   // equal -> no change
    CHECK_NEAR(effectDemand->QueryNewDemand(), demandNewBefore + 0.25);
    sim->UpdateOccupantEffects(0x42, SC4Percentage(0.5f), SC4Percentage(0.0f));   // removing 0.5 undoes it
    CHECK_NEAR(effectDemand->QueryNewDemand(), demandNewBefore);
    CHECK_NEAR(effectSupply->QueryNewSupply(), supplyNewBefore);

    // ---- tax / economy modifiers, then the census --------------------------------------------------
    sim->DoMonthlySimulation();                    // state 3 -> 0
    CHECK(sim->State() == 0);
    sim->DoIdle(5);                                // state 0 -> 1
    CHECK(sim->State() == 1);
    // The walk runs out of time after one cell (Windows 0x006a7020): nothing is applied, the next call goes on from
    // that cell, and the finished walk counts both cells once.
    const float pendingBefore = sim->GetDemand(0x1011, 0)->QueryNewDemand();
    host.cycleStep = 4000;                         // budget 6 ms = 6000: two clock readings fit, the third is late
    sim->DoIdle(6);
    CHECK(sim->State() == 1);
    CHECK_NEAR(sim->GetDemand(0x1011, 0)->QueryNewDemand(), pendingBefore);
    int calls = 1;
    while (sim->State() == 1 && calls < 10) { sim->DoIdle(6); ++calls; }
    host.cycleStep = 0;
    CHECK(calls == 3);
    CHECK(sim->State() == 2);
    CHECK_NEAR(sim->CensusForTest().at(0x2112), 100.0);   // 2 cells * (workforce 0.5 * 100)
    CHECK_NEAR(sim->CensusForTest().at(0x1011), 200.0);   // 2 cells * 100: the wealth total takes no workforce share (i386 0x00192b0c)
    CHECK_NEAR(sim->GetDemand(0x1011, 0)->QueryNewDemand(), 200.0);
    CHECK_NEAR(sim->GetDemand(0x2112, 0)->QueryNewDemand(), 100.0);
    // the histories read the supply: residents, jobs and the salary average, whose last key is 0x2134
    cSC4Demand* const residents = sim->GetDemand(0x1011, 0);
    cSC4Demand* const topSalary = sim->GetDemand(0x2134, 0);
    CHECK(residents && topSalary);
    const float supplyBefore = residents->QuerySupplyValue(), demandBefore = residents->QueryDemandValue();
    const float topSalaryBefore = topSalary->QuerySupplyValue();
    residents->SetSupplyValue(70.0f);
    residents->SetDemandValue(-900.0f);
    topSalary->SetSupplyValue(10.0f);
    sim->DoIdle(5);                                // state 2 -> 3, records the history
    CHECK(sim->State() == 3);
    const auto recorded = [&](std::uint32_t series) {
        std::int32_t value = -12345;
        for (const auto& r : host.records) if (r.first == series) value = r.second;
        return value;
    };
    CHECK(recorded(0x4a5e9485) == 70);
    CHECK(recorded(kDemandHistorySalary) > 0);
    residents->SetSupplyValue(supplyBefore);
    residents->SetDemandValue(demandBefore);
    topSalary->SetSupplyValue(topSalaryBefore);
    sim->DoDemandIndexLinks();                     // fold the pending supply/demand into the channels
    CHECK_NEAR(sim->GetDemand(0x1011, 0)->QueryDemandValue(), 200.0);
    CHECK_NEAR(sim->GetDemand(0x2112, 0)->QueryDemandValue(), 100.0);

    // the tax modifier of 0x21010: curve(10 * 0.1 / 10) + 0.5 - 1 = 0.1 - 0.5
    CHECK_NEAR(sim->GetDemand(0x21010, 0)->GetTaxModifier(), -0.4);
    CHECK_NEAR(sim->GetDemand(0x21010, 0)->GetEconomyModifier(), 0.25);
    CHECK_NEAR(sim->GetDemand(0x21020, 0)->GetTaxModifier(), -0.9);
    CHECK_NEAR(sim->GetDemand(0x23320, 0)->GetEconomyModifier(), 0.25);
    CHECK(!host.records.empty());

    // ---- daily simulation / messages ---------------------------------------------------------------
    host.records.clear();
    auto* day = new cRZMessage2Standard();
    day->AddRef();
    day->SetType(kDemandMessageDay);
    CHECK(sim->DoMessage(day));
    CHECK(!host.records.empty());
    auto* month = new cRZMessage2Standard();
    month->AddRef();
    month->SetType(kDemandMessageMonth);
    CHECK(sim->DoMessage(month));
    auto* connections = new cRZMessage2Standard();
    connections->AddRef();
    connections->SetType(kDemandMessageConnectionCreated);
    connections->SetData1(1);
    connections->SetData2(2);
    connections->SetData3(3);
    CHECK(sim->DoMessage(connections));
    auto* tunables = new cRZMessage2Standard();
    tunables->AddRef();
    tunables->SetType(kDemandMessageReadTunables);
    CHECK(sim->DoMessage(tunables));
    auto* links = new cRZMessage2Standard();
    links->AddRef();
    links->SetType(kDemandMessageIndexLinks);
    CHECK(sim->DoMessage(links));
    auto* interval0 = new cRZMessage2Standard();
    interval0->AddRef();
    interval0->SetType(kDemandMessageInterval0);
    CHECK(sim->DoMessage(interval0));
    auto* idle = new cRZMessage2Standard();
    idle->AddRef();
    idle->SetType(kDemandMessageIdleTime);
    idle->SetData3(5);
    CHECK(sim->DoMessage(idle));
    CHECK(sim->DoMessage(nullptr));

    // ---- the lot-state message ---------------------------------------------------------------------
    FakeLotState lotState;
    auto* lotMessage = new cRZMessage2Standard();
    lotMessage->AddRef();
    lotMessage->SetType(kDemandMessageLotStateChanged);
    lotMessage->SetIGZUnknown(&lotState);
    lotMessage->SetData1(2);                       // occupied before
    lotMessage->SetData2(0);                       // empty now
    lotMessage->SetData3(0);                       // building type from the lot
    lotMessage->SetData4(2);                       // wealth $$
    const float capSupplyBefore = sim->GetDemand(0x1020, 0)->QueryNewSupply();
    const float agentDemandBefore = effectDemand->QueryNewDemand();
    CHECK(sim->DoMessage(lotMessage));
    CHECK_NEAR(sim->GetDemand(0x1020, 0)->QueryNewSupply(), capSupplyBefore - 40.0);   // capacity 0x1020
    CHECK_NEAR(effectDemand->QueryNewDemand(), agentDemandBefore - 0.5);               // effect, add=false
    lotMessage->SetData1(2);
    lotMessage->SetData2(2);                       // both occupied -> no change
    const float unchangedDemand = effectDemand->QueryNewDemand();
    CHECK(sim->DoMessage(lotMessage));
    CHECK_NEAR(effectDemand->QueryNewDemand(), unchangedDemand);
    // the supply that moves is the lot's wealth's (Data4), whatever the old state: a $ lot emptied, then filled again
    lotMessage->SetData1(2);
    lotMessage->SetData2(0);
    lotMessage->SetData4(1);                       // wealth $
    const float supply1010 = sim->GetDemand(0x1010, 0)->QueryNewSupply();
    const float supply1020 = sim->GetDemand(0x1020, 0)->QueryNewSupply();
    CHECK(sim->DoMessage(lotMessage));
    CHECK_NEAR(sim->GetDemand(0x1010, 0)->QueryNewSupply(), supply1010 - 100.0);
    CHECK_NEAR(sim->GetDemand(0x1020, 0)->QueryNewSupply(), supply1020);
    lotMessage->SetData1(6);                       // an abandoned lot reoccupied
    lotMessage->SetData2(2);
    CHECK(sim->DoMessage(lotMessage));
    CHECK_NEAR(sim->GetDemand(0x1010, 0)->QueryNewSupply(), supply1010);
    CHECK_NEAR(sim->GetDemand(0x1020, 0)->QueryNewSupply(), supply1020);
    lotMessage->SetIGZUnknown(nullptr);

    // ---- EvaluateConnectionUtilization -------------------------------------------------------------
    FakeCity cityA, cityB, cityC, cityE, cityF, cityG;
    FakeConnection all1;
    all1.type = 1;
    all1.holder = &tuning.holder;
    host.trafficArrived = 1000;
    host.connections.push_back(all1);
    auto addCityConnection = [&](std::uint32_t type, FakeCity& city) {
        FakeConnection c;
        c.type = type;
        c.city = &city;
        host.connections.push_back(c);
    };
    addCityConnection(3, cityA);
    addCityConnection(0xc, cityB);
    addCityConnection(8, cityC);
    addCityConnection(2, cityA);   // counts although a type 3 connection leads there too
    addCityConnection(0xa, cityE);
    addCityConnection(1, cityF);
    addCityConnection(7, cityG);
    host.airportTrips = 3;
    host.seaportTrips = 1;
    const float util3800Before = sim->GetDemand(0x3800, 0)->QueryNewSupply();
    const float util4800Before = sim->GetDemand(0x4800, 0)->QueryNewSupply();
    const float old130 = sim->Value130();
    const float old134 = sim->Value134();
    sim->EvaluateConnectionUtilization();
    // log2 of connections plus cities, times the group's weight: types 3 and 12: 1 + 2; 8: 1 + 1; 2: 1 + 1; 10: 1 + 1;
    // 1: 2 + 2; 7: 1 + 1. Then 1 * 3 (airport) + 20 * 1 (seaport).
    const double connected = std::log2(3.0) + 2 + 3 + 4 + 2 * 5 + 6 + 23;
    CHECK(std::fabs(sim->Value130() - connected) < 1e-3);
    // seven connections match the 0x150e type mask (1, 2, 3, 8, 10, 12), each 1000 arrived * 20
    CHECK_NEAR(sim->Value134(), 140002.3f);
    CHECK_NEAR(sim->GetDemand(0x3800, 0)->QueryNewSupply(), util3800Before + (sim->Value130() - old130));
    CHECK_NEAR(sim->GetDemand(0x4800, 0)->QueryNewSupply(), util4800Before + (140002.3f - old134));

    // Each group counts its connections plus its distinct cities (@ 0x1002282ef, 0x100228789): four type-8
    // connections and one type-1 connection to one city give B = 4 + 1 and E = 1 + 1.
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropUtilization,
        std::vector<float>{10000, 10000, 100000, 0, 0, 0, 20000, 20000, 20000, 20000, 0, 1000, 100000});
    sim->ReadSimulatorTunableValues();
    host.connections.clear();
    for (int i = 0; i < 4; ++i) addCityConnection(8, cityA);
    addCityConnection(1, cityA);
    host.airportTrips = 0;
    host.seaportTrips = 0;
    const float smallBefore3800 = sim->GetDemand(0x3800, 0)->QueryNewSupply();
    const float smallOld130 = sim->Value130();
    sim->EvaluateConnectionUtilization();
    const double smallExpected130 = 20000.0 * std::log2(5.0) + 10000.0 * std::log2(2.0);   // ~56438.56
    CHECK(std::fabs(sim->Value130() - smallExpected130) < 0.05);
    CHECK(std::fabs(sim->GetDemand(0x3800, 0)->QueryNewSupply() - (smallBefore3800 + (smallExpected130 - smallOld130))) < 0.05);
    utilization.assign(13, 0.0f);
    utilization[2] = 1.0f;
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropUtilization, utilization);
    sim->ReadSimulatorTunableValues();
    host.connections.clear();

    // ---- ResetRegionalDemands ----------------------------------------------------------------------
    cityA.extrapolated[0x21010] = 100;
    cityB.extrapolated[0x21010] = 50;
    host.allCities = {&cityA, &cityB};
    host.connectedCities = {&cityB};
    host.currentCity = &cityA;
    sim->GetDemand(0x21010, 0)->SetSupplyValue(5.0f);
    sim->ResetRegionalDemands(true);
    CHECK_NEAR(sim->GetDemand(0x31010, 0)->QueryNewSupply(), 50.0);   // sumAll 50 - (0 + 0)
    host.currentCity = nullptr;

    // ---- ExportDemand ------------------------------------------------------------------------------
    host.connectedCities = {&cityA, &cityB};
    sim->ResetRegionalDemands(false);
    cityA.tax = 1.0f;
    cityB.tax = 2.0f;
    cityA.allowable[0x1010] = 500;
    cityB.allowable[0x1010] = 20;
    cityA.population[0x1010] = 10;
    cityA.population[0x1011] = 5;
    cityA.population[0x2111] = 40;
    cityA.population[0x2112] = 30;
    cityA.population[0x2113] = 20;
    cityA.population[0x2114] = 10;
    auto* sourceDemand = new cSC4Demand(sim);
    sourceDemand->SetDemandValue(300.0f);
    FakeDeveloper exporter;
    exporter.type = 1;
    exporter.developerType = 0x1010;
    exporter.source = sourceDemand;
    host.developerList = {&exporter};
    const float exportSupplyBefore = sim->GetDemand(0x11010, 0)->QueryNewSupply();
    host.lastBuildDay[0x1010] = static_cast<std::int32_t>(host.day) + 1;   // a last build after today: skipped
    sim->ExportDemand();
    CHECK_NEAR(sim->GetDemand(0x11010, 0)->QueryNewSupply(), exportSupplyBefore);
    host.lastBuildDay[0x1010] = static_cast<std::int32_t>(host.day) - 100;
    sim->ExportDemand();
    CHECK_NEAR(sim->GetDemand(0x11010, 0)->QueryNewSupply(), exportSupplyBefore + 300.0);
    CHECK_NEAR(sim->GetDemand(0x12111, 0)->QueryNewSupply(), 30.0);    // 40 * (0.5*0.5*300) / 100
    CHECK_NEAR(sim->GetDemand(0x12112, 0)->QueryNewSupply(), 22.5);
    CHECK(cityA.growth.size() >= 5);                                    // 0x1010 + 0x2111..0x2114
    bool sawGrowth = false;
    for (const auto& entry : cityA.growth)
        if (entry.first == 0x1010 && std::fabs(entry.second - 300.0f) < 1e-3f) sawGrowth = true;
    CHECK(sawGrowth);

    // ExtrapolateBusinessCensus on a commercial demand type
    const cGZPersistResourceKey jobsKey = Key(0x6534284a, 0xc7bb4816, 0x3111);
    Exemplar& jobs = host.MakeExemplar(jobsKey);
    cSCPropertyHelp::SetPropertyValue(&jobs.holder, kDemandJobsProperty,
                                      std::vector<std::uint32_t>{0x2010, 100, 0x2020, 50, 0x2030, 25});
    cityA.population[0x3110] = 10;
    cityA.population[0x3111] = 5;
    const float jobsBefore = sim->GetDemand(0x12010, 0)->QueryNewDemand();
    const float jobs2Before = sim->GetDemand(0x12020, 0)->QueryNewDemand();
    const float jobs3Before = sim->GetDemand(0x12030, 0)->QueryNewDemand();
    sim->ExtrapolateBusinessCensus(&cityA, 0x3110, 10.0f);
    CHECK_NEAR(sim->GetDemand(0x12010, 0)->QueryNewDemand(), jobsBefore + 5.0);   // 1.0 * 5
    CHECK_NEAR(sim->GetDemand(0x12020, 0)->QueryNewDemand(), jobs2Before + 2.5);  // 0.5 * 5
    CHECK_NEAR(sim->GetDemand(0x12030, 0)->QueryNewDemand(), jobs3Before + 1.25); // 0.25 * 5
    CHECK_NEAR(sim->GetDemand(0x13111, 0)->QueryNewSupply(), 5.0);

    // ---- GetJobsBySensus / population summary ------------------------------------------------------
    CHECK(sim->GetJobsBySensus(0x1011) == 0);
    float jobsOut[4] = {0, 0, 0, 0};
    sim->CalculateJobsPerUnitOfDemand(jobsOut, 0x3111, 0);
    CHECK_NEAR(jobsOut[1], 1.0);
    CHECK_NEAR(jobsOut[2], 0.5);
    CHECK_NEAR(jobsOut[3], 0.25);
    std::map<std::uint32_t, int> summary;
    sim->GetLocalPopulationSummary(summary);
    CHECK(summary.count(0x1011) == 1 && summary[0x1011] == 200);
    CHECK(summary.count(0x21010) == 1);

    // ---- jobs and the monthly histories count the supply, not the active demand (vslot 0x40) --------
    auto setChannel = [&](std::uint32_t id, float supply, float demandValue) {
        cSC4Demand* demand = sim->GetDemand(id, 0);
        demand->SetSupplyValue(supply);
        demand->SetDemandValue(demandValue);
        demand->CalculateActiveDemand(false);
    };
    setChannel(0x3111, 100.0f, 0.0f);
    CHECK(sim->GetJobsBySensus(0x3111) == 175);                              // 100 * (1.0 + 0.5 + 0.25)
    setChannel(0x1011, 400.0f, 0.0f);
    setChannel(0x2000, 0.0f, 1000.0f);
    // the salary average takes all 12 groups, and a product above 32 bits wraps, as in the original (Windows 0x006a732b): 20,000 residents each at 17,000 and 300,000
    std::vector<std::uint32_t> salaries(12, 0u);
    salaries[0] = 17000u;
    salaries[11] = 300000u;
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropSalaryWeights, salaries);
    sim->ReadSimulatorTunableValues();
    for (std::uint32_t id : kDemandSalaryKeys) setChannel(id, id == 0x2111 || id == 0x2134 ? 20000.0f : 0.0f, 0.0f);
    sim->DoMonthlySimulation();
    host.records.clear();
    for (int i = 0; i < 5 && sim->State() != 3; ++i) sim->DoIdle(5);
    CHECK(sim->State() == 3);
    std::map<std::uint32_t, std::int32_t> history(host.records.begin(), host.records.end());
    CHECK(history[0x4a5e9485] == 400);                                       // R$ residents
    CHECK(history[0x8a5e950e] == 175 && history[0x0a4e2056] == 175);         // CS$ jobs, all commercial jobs
    CHECK(history[kDemandHistoryEmployment] == 825);                         // workforce 1000 - 175 jobs
    CHECK(history[kDemandHistorySalary] == 51125);                           // (340,000,000 + (6,000,000,000 mod 2^32)) / 40,000

    // ---- persistence -------------------------------------------------------------------------------
    PortMemoryOStream out;
    CHECK(sim->Write(out));
    CHECK(out.bytes().size() > 6 && out.bytes()[0] == 2 && out.bytes()[1] == 0);
    auto* copy = new cSC4DemandSimulator();
    copy->AddRef();
    PortMemoryIStream in(out.bytes().data(), out.bytes().size());
    CHECK(copy->Read(in));
    CHECK(copy->DemandsForTest().size() == sim->DemandsForTest().size());
    CHECK_NEAR(copy->DemandsForTest().at(0x1011)->QueryDemandValue(),
               sim->GetDemand(0x1011, 0)->QueryDemandValue());
    CHECK_NEAR(copy->DemandsForTest().at(0x21010)->GetTaxModifier(),
               sim->GetDemand(0x21010, 0)->GetTaxModifier());
    const unsigned char badVersion[2] = {3, 0};
    PortMemoryIStream badStream(badVersion, 2);
    CHECK(!copy->Read(badStream));
    copy->Release();   // read but never initialised: its destructor frees the demands it read

    // ---- the highest tax rate a type still accepts (mod "realistic") ---------------------------------
    // The shipped curves' shape: the modifier is 0 at the neutral rate, +0.3 at 0.2 times it, -3.5 at 5 times it.
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropTaxCurve,
                                      std::vector<float>{0.0f, 9.0f, 1200000.0f, 8.5f, 3000000.0f, 7.5f});
    cSCPropertyHelp::SetPropertyValue(&tuning.holder, kDemandTunePropEconomyCurve,
                                      std::vector<float>{0.2f, 0.3f, 1.0f, 0.0f, 5.0f, -3.5f});
    sim->ReadSimulatorTunableValues();
    host.nation.clear();
    for (std::uint32_t purpose : {0x1010u, 0x1020u, 0x1030u}) host.ordinance[0x2a650000u + purpose] = 1.0f;
    host.nation[0x1020] = 0.05f;                  // R$$ has a bonus,
    host.nation[0x1030] = -0.047f;                // R$$$ a penalty: the curve's flatter side
    for (const std::uint32_t id : {0x3001u, 0x4001u}) sim->GetDemand(id, 0)->SetSupplyValue(0.0f);
    const int expected[3][3] = {{90, 95, 78}, {85, 89, 74}, {75, 79, 65}};
    const float sizes[3] = {0.0f, 1200000.0f, 3000000.0f};
    for (int size = 0; size < 3; ++size) {
        sim->GetDemand(0x1001, 0)->SetSupplyValue(sizes[size]);
        for (int type = 0; type < 3; ++type) {
            const int limit = sim->HighestAcceptedTax(type);
            CHECK(limit == expected[size][type]);
            // the monthly update itself, with the history at the limit and a tenth above it
            const auto modifierAt = [&](int tenths) {
                host.historyCalls.assign(1, FakeHistory{0.0f, static_cast<float>(tenths), 0.0f});
                sim->UpdateTaxAndEconomyModifiers();
                const cSC4Demand* demand = sim->GetDemand(kDemandChannels[type].demandId, 0);
                return demand->GetTaxModifier() + demand->GetEconomyModifier();
            };
            CHECK(modifierAt(limit - 1) >= 0.0f);
            CHECK(modifierAt(limit) >= 0.0f);
            CHECK(modifierAt(limit + 1) < 0.0f);
        }
    }
    host.nation[0x1010] = -0.5f;                  // more than the lowest rate makes up for
    CHECK(sim->HighestAcceptedTax(0) == -1);

    // ---- shutdown ----------------------------------------------------------------------------------
    CHECK(sim->Shutdown());
    CHECK(!sim->IsInitialised());
    CHECK(host.notifications.empty());
    CHECK(host.agentRemovals == 1);
    CHECK(sim->DemandsForTest().empty());

    delete sourceDemand;
    day->Release();
    month->Release();
    connections->Release();
    tunables->Release();
    links->Release();
    interval0->Release();
    idle->Release();
    lotMessage->Release();
    sim->Release();
    SetDemandSimulatorHost(nullptr);
    for (bool record : {false, true}) CheckModSwitches(record);
    for (bool record : {false, true}) CheckShippedNumbers(record);
    CheckListedTwice();
    std::printf(failures ? "FAILED (%d)\n" : "OK\n", failures);
    return failures != 0;
}
