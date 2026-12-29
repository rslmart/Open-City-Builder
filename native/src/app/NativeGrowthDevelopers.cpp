// cSC4GrowthDeveloper behind plain functions: GrowthDeveloper.h (through TractDeveloper.h) and BuildingDevelopmentSimulator.h
// define the same names (TractOutcome, ConstructionProfile), so the building development host reaches the class from this TU.
#include "platform/SimClock.h"
#include "app/NativeGrowthDevelopers.h"
#include "platform/Unwired.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "sc4/GrowthDeveloper.h"
#include "sc4/ViewInputControlQuery.h"
#include <map>
#include <memory>

namespace native {

namespace {
// The current city's developers (a list of every developer ever made answered the first city's developer in the next city).
std::vector<sc4::cSC4GrowthDeveloper*> Developers() {
    std::vector<sc4::cSC4GrowthDeveloper*> out;
    for (void* handle : CityGrowthDeveloperHandles()) out.push_back(static_cast<sc4::cSC4GrowthDeveloper*>(handle));
    return out;
}
}

void* NewGrowthDeveloper() {
    auto* developer = new sc4::cSC4GrowthDeveloper();
    developer->AddRef();
    return developer;
}

void* AdoptGrowthDeveloper(cIGZUnknown* object) {
    auto* developer = dynamic_cast<sc4::cSC4GrowthDeveloper*>(object);
    if (developer) developer->AddRef();
    return developer;
}

void ReleaseGrowthDeveloper(void* developer) {
    if (!developer) return;
    auto* growth = static_cast<sc4::cSC4GrowthDeveloper*>(developer);
    growth->Shutdown();
    growth->Release();
}

std::uint32_t GrowthDeveloperSubType(void* developer) {
    return developer ? static_cast<std::uint32_t>(static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetSubType()) : 0;
}
bool GrowthDeveloperListsValid(void* developer) {
    return developer && static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GrowthAndDeclineListsAreValid();
}
void GrowthDeveloperGrowthList(void* developer, std::vector<std::array<std::int32_t, 3>>& out) {
    out.clear();
    if (!developer) return;
    for (const auto& item : static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetGrowthList()) out.push_back({item.x, item.z, item.style});
}
std::int32_t GrowthDeveloperPurpose(void* developer) {
    return developer ? static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetPurpose() : 0;
}
void GrowthDeveloperDeclineList(void* developer, std::vector<std::array<std::int32_t, 3>>& out) {
    out.clear();
    if (!developer) return;
    for (const auto& item : static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetDeclineList()) out.push_back({item.x, item.z, item.style});
}
float GrowthDeveloperActiveDemand(void* developer) {
    sc4::IGrowthDemandApi* demand = developer ? static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetSourceDemand() : nullptr;
    return demand ? demand->GetActiveValue() : 0.0f;
}
cIGZUnknown* GrowthDeveloperObject(void* developer) {
    return developer ? static_cast<sc4::cISC4GrowthDeveloper*>(static_cast<sc4::cSC4GrowthDeveloper*>(developer)) : nullptr;
}
sc4::cSC4GrowthDeveloper* GrowthDeveloperOfType(std::uint32_t type) {
    return static_cast<sc4::cSC4GrowthDeveloper*>(CityGrowthDeveloperHandleOfType(type));
}
// The same developer through its interface (for code that cannot include the class header next to its own).
const sc4::cISC4GrowthDeveloper* GrowthDeveloperInterfaceOfType(std::uint32_t type) { return GrowthDeveloperOfType(type); }

// the debug query's desirability terms of one developer type (building development 0x84 GetDeveloper; i386 offsets in
// sc4::QueryDesirabilityTerms); false when the type has no developer
bool GrowthDeveloperDesirabilityTerms(std::uint32_t type, sc4::QueryDesirabilityTerms& out) {
    out = sc4::QueryDesirabilityTerms{};
    const sc4::cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(type);
    if (!developer) return false;
    out.baseValue = developer->DesirabilityBaseValue();
    out.useIntrinsicLandValue = developer->UsesIntrinsicLandValue();
    out.landValue = developer->LandValueCurve();
    out.slope = developer->SlopeCurve();
    const std::vector<cSC4ResponseCurve*>& pollution = developer->PollutionCurves();
    for (std::size_t i = 0; i < 4 && i < pollution.size(); ++i) out.pollution[i] = pollution[i];
    out.park = developer->ParkCurve();
    for (int wealth = 1; wealth <= 3; ++wealth) out.residential[wealth - 1] = developer->ResidentialProximityCurve(wealth);
    out.commercial[0] = developer->CommercialProximityCurve(0x3320);
    out.commercial[1] = developer->CommercialProximityCurve(0x3330);
    out.school = developer->SchoolGradeCurve();
    out.hospital = developer->HospitalGradeCurve();
    out.crime = developer->CrimeCurve();
    out.tripLength = developer->TripLengthCurve();
    out.traffic = developer->TrafficCurve();
    out.landmark = developer->LandmarkCurve();
    out.transient = developer->TransientCurve();
    const sc4::cSC4SimGrid<std::int16_t>* desirability = developer->GetDesirabilityMap();
    out.tractShift = desirability ? static_cast<std::uint32_t>(desirability->GetTractShift()) : 0;
    return true;
}
// the developer's population, capacity, maximum capacity and desirability maps at a tract (their 0x58 GetTractValue)
void GrowthDeveloperTractValues(std::uint32_t type, int tractX, int tractZ, std::int16_t& population, std::uint16_t& capacity,
                            std::uint16_t& maxCapacity, std::int16_t& desirability) {
    population = desirability = 0;
    capacity = maxCapacity = 0;
    const sc4::cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(type);
    if (!developer) return;
    // the maps' 0x58 GetTractValue (unchecked in the original; a tract outside the grid reads 0 here)
    auto tract = [&](const auto* map, auto& value) {
        if (map && map->TractIsInBounds(tractX, tractZ)) value = map->GetTractValue(tractX, tractZ);
    };
    tract(developer->GetPopulationMap(), population);
    tract(developer->GetCapacityMap(), capacity);
    tract(developer->GetMaxCapacityMap(), maxCapacity);
    tract(developer->GetDesirabilityMap(), desirability);
}

bool GrowthDeveloperCell(std::uint32_t type, int x, int z, std::uint16_t& maxCapacity, std::uint16_t& capacity, std::int16_t& desirability) {
    maxCapacity = capacity = 0;
    desirability = 0;
    sc4::cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(type);
    if (!developer) return false;
    auto cell = [&](auto* grid) -> int {
        if (!grid || x < 0 || z < 0 || !grid->TractIsInBounds(x >> grid->GetTractShift(), z >> grid->GetTractShift())) return 0;
        return grid->GetCellValue(x, z);
    };
    maxCapacity = static_cast<std::uint16_t>(cell(developer->GetMaxCapacityMap()));
    capacity = static_cast<std::uint16_t>(cell(developer->GetCapacityMap()));
    desirability = static_cast<std::int16_t>(cell(developer->GetDesirabilityMap()));
    return true;
}

bool GrowthDeveloperSubType(std::uint32_t type, std::uint32_t& subType) {
    sc4::cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(type);
    subType = developer ? static_cast<std::uint32_t>(developer->GetSubType()) : 0;
    return developer != nullptr;
}

namespace {
// The developer as the query's rating rows read it: the subjective thresholds (vslot 0x78) and the curves.
class QueryDeveloper final : public sc4::IQueryGrowthDeveloper {
public:
    explicit QueryDeveloper(sc4::cSC4GrowthDeveloper* developer) : d_(developer) {}
    void GetRatingThresholds(int kind, int& low, int& high) override { d_->GetSubjectiveThresholds(kind, low, high); }
    const cSC4ResponseCurve* PollutionCurve(int index) override {
        const auto& curves = d_->PollutionCurves();
        return index >= 0 && static_cast<std::size_t>(index) < curves.size() ? curves[static_cast<std::size_t>(index)] : nullptr;
    }
    const cSC4ResponseCurve* SchoolCurve() override { return d_->SchoolGradeCurve(); }
    const cSC4ResponseCurve* HospitalCurve() override { return d_->HospitalGradeCurve(); }
    const cSC4ResponseCurve* CrimeCurve() override { return d_->CrimeCurve(); }
    const cSC4ResponseCurve* TripLengthCurve() override { return d_->TripLengthCurve(); }
    const cSC4ResponseCurve* TrafficCurve() override { return d_->TrafficCurve(); }

private:
    sc4::cSC4GrowthDeveloper* d_;
};
sc4::IQueryGrowthDeveloper* QueryAdapter(sc4::cSC4GrowthDeveloper* developer) {
    if (!developer) return nullptr;
    static auto* adapters = new std::map<sc4::cSC4GrowthDeveloper*, std::unique_ptr<QueryDeveloper>>();   // never destroyed
    auto& adapter = (*adapters)[developer];
    if (!adapter) adapter = std::make_unique<QueryDeveloper>(developer);
    return adapter.get();
}
}  // namespace

sc4::IQueryGrowthDeveloper* NativeQueryGrowthDeveloper(std::uint32_t developerType, std::uint32_t zoneType, int cellX, int cellZ) {
    if (developerType != 0) return QueryAdapter(GrowthDeveloperOfType(developerType));
    // FindBestDeveloper(cISC4Lot*)::resi/comm/ires/ilgt/ihvy_developers (i386 0x00ab9700 / 96e8 / 96e0 / 96d4 / 96c4)
    static const std::vector<std::uint32_t> kResidential{0x1010, 0x1020, 0x1030};
    static const std::vector<std::uint32_t> kCommercial{0x3110, 0x3120, 0x3130, 0x3320, 0x3330};
    static const std::vector<std::uint32_t> kAgriculture{0x4100};
    static const std::vector<std::uint32_t> kLightIndustry{0x4400, 0x4300};
    static const std::vector<std::uint32_t> kHeavyIndustry{0x4200, 0x4400, 0x4300};
    const std::vector<std::uint32_t>* types = nullptr;
    switch (zoneType) {
    case 1: case 2: case 3: types = &kResidential; break;
    case 4: case 5: case 6: types = &kCommercial; break;
    case 7: types = &kAgriculture; break;
    case 8: types = &kLightIndustry; break;
    case 9: types = &kHeavyIndustry; break;
    default: return nullptr;
    }
    std::int16_t best = -1000;
    int bestDemand = -1000;
    sc4::cSC4GrowthDeveloper* chosen = nullptr;
    for (std::uint32_t type : *types) {
        sc4::cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(type);
        if (!developer) continue;   // the original dereferences the simulator's answer unguarded
        const auto desirability = static_cast<std::int16_t>(developer->EstimateDesirability(cellX, cellZ));
        sc4::IGrowthDemandApi* demand = developer->GetSourceDemand();
        const int active = demand ? static_cast<int>(demand->GetActiveValue()) : 0;
        if (best < desirability || (best == desirability && bestDemand < active)) {
            best = desirability;
            bestDemand = active;
            chosen = developer;
        }
    }
    return QueryAdapter(chosen);
}

std::string GrowthDevelopersSummary() {
    std::string out;
    for (sc4::cSC4GrowthDeveloper* d : Developers()) {
        char line[96];
        sc4::IGrowthDemandApi* demand = d->GetSourceDemand();
        std::snprintf(line, sizeof line, " %x:%s%zu/%zu d%.0f", d->GetSubType(), d->GrowthAndDeclineListsAreValid() ? "" : "!",
                      d->GetGrowthList().size(), d->GetDeclineList().size(), demand ? demand->GetActiveValue() : -1.0f);
        out += line;
    }
    return out;
}
bool GrowthDeveloperInit(void* developer, sc4::cISCPropertyHolder* exemplar) {
    return developer && static_cast<sc4::cSC4GrowthDeveloper*>(developer)->Init(exemplar);
}
void GrowthDeveloperStartMapUpdate(void* developer) {
    if (developer) static_cast<sc4::cSC4GrowthDeveloper*>(developer)->StartMapUpdate();
}
bool GrowthDeveloperMapUpdateFinished(void* developer) {
    return !developer || static_cast<sc4::cSC4GrowthDeveloper*>(developer)->IsMapUpdateFinished();
}

}  // namespace native

// ==================================================================================================== IGrowthDeveloperHost
// The growth developers' host (notes/GROWTH_PLAN.md layer 2; replaces the generated neutral stub, under which Init failed on
// its first service so the map update never left stage 1 and the building development simulator's month waited forever).
// Each service answers from the city's component when the port carries what the developer reads; a map the port does not expose
// (the residential wealth maps, the traffic density and congestion) is null and the map update skips that stage.

#include <chrono>

#include "app/NativeBuildingDevelopment.h"
#include "app/NativeCity.h"
#include "app/NativeDemolition.h"
#include "app/NativeTraffic.h"
#include "sc4/NeighborsSimulator.h"
#include "rz/cRZRandom.h"
#include "sc4/AuraSimulator.h"
#include "sc4/CommercialSimulator.h"
#include "sc4/CrimeSimulator.h"
#include "sc4/ServiceLocator.h"
#include "sc4/PollutionSimulator.h"
#include "sc4/Simulator.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4ZoneManager.h"
#include "sc4/DBSegment.h"
#include "sc4/cSC4Demand.h"
#include "sc4/PlainSerializableAdapter.h"

namespace native {
namespace {
using namespace sc4;

// A city component as its class: the COM classes through their serializable view's class id, the plain classes through the
// adapter's plain view.
template <class T> T* Component(sc4::CityComponent c, std::uint32_t clsid) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    if (!object) return nullptr;
    void* raw = nullptr;
    if (object->QueryInterface(kGZIID_PlainObject, &raw) && raw) return static_cast<T*>(raw);   // borrowed, no reference
    if (!object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}

struct PlainService final : IGrowthDeveloperService {} g_occupantManager;   // stored by Init, never used again (growth.md)

struct CityApi final : IGrowthCityApi {
    IGrowthDeveloperService* OccupantManager() override { return &g_occupantManager; }
    // city vslot 0xc8 GetSimulator -> its agent list: the developer stops hearing the simulator
    void RemoveDeveloper(cIGZMessageTarget2* view) override { native::RemoveCitySimulatorAgent(view); }
    void PositionToCell(float x, float z, int& cellX, int& cellZ) override { if (cSC4City* c = HostCity()) c->PositionToCell(x, z, cellX, cellZ); }
} g_city;

struct BuildingDevelopmentApi final : IGrowthBuildingDevelopmentApi {
    const BuildingProfile& GetBuildingProfile(std::uint32_t type) override {
        static const BuildingProfile none{};
        const BuildingProfile* profile = NativeBuildingProfile(type);
        return profile ? *profile : none;
    }
    void GetSpecialBuildings(std::list<cRZAutoRefCount<cISC4Occupant>>& out) override { NativeSpecialBuildings(out); }
    float GetMaxCapacity(int zoneType, int purpose, int wealth) override {
        return NativeMaxCapacity(zoneType, static_cast<std::uint32_t>(purpose), static_cast<std::uint32_t>(wealth));
    }
    // i386 0x000f7380: the tuned table 0x47e2c383 (BDS +0x118) at the city's difficulty (city vslot 0x60)
    float GetStagePopulationMultiplier() override {
        cSC4City* city = HostCity();
        return city ? NativeStagePopulationMultiplier(static_cast<int>(city->GetDifficultyLevel())) : 1.0f;
    }
    void UpdateTractPopulation(cISC4GrowthDeveloper* developer, int tractX, int tractZ) override {   // vslot 0x118
        NativeTractUpdatePopulation(static_cast<cSC4GrowthDeveloper*>(developer), tractX, tractZ);
    }
} g_buildingDevelopment;

struct LandValueApi final : IGrowthLandValueApi {
    cSC4SimGrid<std::uint8_t>* TotalLandValueMap() override { return NativeTotalLandValueMap(); }
    cSC4SimGrid<std::uint8_t>* IntrinsicLandValueMap() override { return NativeIntrinsicLandValueMap(); }
    cSC4SimGrid<float>* SlopeMap() override { return NativeSlopeMap(); }
} g_landValue;

struct TripLengthApi final : IGrowthTrafficDensityApi {   // the trip-length map's cell getter (i386 grid vslot 0x1c)
    cSC4SimGrid<std::uint8_t>* map = nullptr;   // set by Density(), which a pass over the cells calls once at its start
    std::uint8_t GetValue(int x, int z) const override { return map ? map->GetCellValue(x, z) : 0; }
} g_tripLength;

struct TrafficApi final : IGrowthTrafficApi {   // null until the traffic simulator is initialised: those stages are skipped
    IGrowthTrafficDensityApi* Density() override {
        g_tripLength.map = NativeTrafficTripLengthMap();
        return g_tripLength.map ? &g_tripLength : nullptr;
    }
    cSC4SimGrid<std::uint8_t>* CongestionMap() override { return NativeTrafficCommercialMap(); }
} g_traffic;

struct ZoneManagerApi final : IGrowthZoneManagerApi {
    int ZoneTypeAt(int x, int z) override {
        auto* m = Component<cSC4ZoneManager>(sc4::CityComponent::ZoneManager, kZoneManagerClassId);
        return m ? m->GetZoneType(x, z) : 0;
    }
} g_zoneManager;

struct ResidentialApi final : IGrowthResidentialApi {
    cSC4SimGrid<std::uint8_t>* WealthMap(int wealth) override { return NativeResidentialProximityMap(wealth); }   // slot 5
    cSC4SimGrid<float>* Map138() override { return NativeResidentialGradeMap(true); }    // slot 39: the school grade map
    cSC4SimGrid<float>* Map140() override { return NativeResidentialGradeMap(false); }   // slot 40: the hospital grade map
} g_residential;

struct CommercialApi final : IGrowthCommercialApi {
    cSC4SimGrid<std::uint8_t>* DeveloperMap(std::uint32_t type) override {
        auto* s = Component<cSC4CommercialSimulator>(sc4::CityComponent::CommercialSimulator, kGZCLSID_cSC4CommercialSimulator);
        return s ? s->GetProximityMap(type) : nullptr;
    }
} g_commercial;

struct PollutionApi final : IGrowthPollutionApi {
    cSC4SimGrid<std::int16_t>* TypeMap(int type) override {
        auto* s = Component<cSC4PollutionSimulator>(sc4::CityComponent::PollutionSimulator, kGZCLSID_cSC4PollutionSimulator);
        return s && type >= 0 && type < 4 ? s->GetPollutionGrid(static_cast<PollutionType>(type)) : nullptr;
    }
} g_pollution;

struct AuraApi final : IGrowthAuraApi {
    static cSC4AuraSimulator* Sim() {
        cSC4City* city = HostCity();
        return city ? dynamic_cast<cSC4AuraSimulator*>(city->GetComponent(sc4::CityComponent::AuraSimulator)) : nullptr;
    }
    cSC4SimGrid<std::int8_t>* Int8Map() override { auto* s = Sim(); return s ? s->GetTransientAuraGrid() : nullptr; }   // vslot 0x68
    cSC4SimGrid<std::int16_t>* Int16MapA() override { auto* s = Sim(); return s ? s->GetParkMap() : nullptr; }           // 0x70
    cSC4SimGrid<std::int16_t>* Int16MapB() override { auto* s = Sim(); return s ? s->GetLandmarkMap() : nullptr; }       // 0x78
} g_aura;

struct CrimeApi final : IGrowthCrimeApi {   // crime simulator vslot 0x1c GetCrimeGrid; stage 11 only reads it
    cSC4SimGrid<std::uint8_t>* CrimeMap() override {
        cSC4City* city = HostCity();   // a plain class: only the adapter's plain view
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::CrimeSimulator) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return nullptr;
        auto* s = static_cast<cSC4CrimeSimulator*>(raw);   // borrowed, no reference
        return s ? const_cast<cSC4SimGrid<std::uint8_t>*>(s->GetCrimeGrid()) : nullptr;
    }
} g_crime;

// One demand channel: vslot 0x40 / 0x88 of cSC4Demand.
struct DemandChannel final : IGrowthDemandApi {
    cSC4Demand* demand = nullptr;
    float GetValue() const override { return demand ? demand->QuerySupplyValue() : 0.0f; }
    float GetActiveValue() const override { return demand ? demand->QueryActiveDemandValue() : 0.0f; }
    void AddToSupply(float amount) override { if (demand) demand->AddToSupplyValue(amount); }
};
struct DemandSimulatorApi final : IGrowthDemandSimulatorApi {
    std::map<std::uint32_t, DemandChannel> channels;
    IGrowthDemandApi* GetChannel(std::uint32_t type, std::uint32_t flags) override;
} g_demand;

// SL::spNeighborsSim vslots 0x54 / 0x58 (GetConnectedCities / GetAllConnectedCities, both with false): the commercial and
// residential developers take the neighbour share of demand scaled by connected / all (DoIdle, i386 0x000ff9e8).
struct NeighborsApi final : IGrowthNeighborsApi {
    int ConnectedCityCount() override { return Count(false); }
    int AllCityCount() override { return Count(true); }   // 0 = the demand is local
private:
    static int Count(bool all) {
        cSC4NeighborsSimulator* neighbors = CityNeighborsSimulator();
        if (!neighbors) return 0;
        std::list<cRZAutoRefCount<cISC4RegionalCity>> cities;
        if (all) neighbors->GetAllConnectedCities(cities, false);
        else neighbors->GetConnectedCities(cities, false);
        return static_cast<int>(cities.size());
    }
} g_neighbors;

struct GrowthHost final : IGrowthDeveloperHost {
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    IGrowthCityApi* City() override { return HostCity() ? &g_city : nullptr; }
    IGrowthBuildingDevelopmentApi* BuildingDevelopment() override { return &g_buildingDevelopment; }
    IGrowthLandValueApi* LandValue() override { return &g_landValue; }
    IGrowthTrafficApi* Traffic() override { return &g_traffic; }
    IGrowthZoneManagerApi* ZoneManager() override { return &g_zoneManager; }
    IGrowthResidentialApi* Residential() override { return &g_residential; }
    IGrowthCommercialApi* Commercial() override { return &g_commercial; }
    IGrowthPollutionApi* Pollution() override { return &g_pollution; }
    IGrowthAuraApi* Aura() override { return &g_aura; }
    IGrowthCrimeApi* Crime() override { return &g_crime; }
    IGrowthDemandSimulatorApi* DemandSimulator() override { return &g_demand; }
    IGrowthNeighborsApi* Neighbors() override { return &g_neighbors; }
    const cSC4SimGrid<std::int16_t>* EmptyBuildingMap(bool renew) override { return NativeEmptyBuildingMap(renew); }
    std::int32_t SimDateNumber() override {
        auto* s = Component<cSC4Simulator>(sc4::CityComponent::Simulator, kGZCLSID_cSC4Simulator);
        return s ? static_cast<std::int32_t>(s->GetSimDateNumber()) : 0;
    }
    bool SimulatorPresent() override { return CitySimulatorPresent(); }
    void AddSimulatorAgent(cIGZMessageTarget2* target, int interval, const char* name, std::uint32_t flags) override {
        AddCitySimulatorAgent(target, interval, name, flags);
    }
    bool BuildingFitsInZone(std::uint32_t purpose, std::uint32_t zoneType) override { return NativeBuildingFitsInZone(purpose, zoneType); }
    std::uint64_t BeginSlice(std::uint32_t milliseconds) override { return NowMicros() + static_cast<std::uint64_t>(milliseconds) * 1000; }
    bool SliceExpired(std::uint64_t slice) override { return NowMicros() >= slice; }
    std::uint32_t RandomUint32Raw() override { static cRZRandom random(platform::LaunchSeed(0xac09c0e8u)); return random.RandomUint32Uniform(); }   // Windows 0x00a74d0b
    cSC4Lot* MessageLot(cIGZMessage2* message) override {
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        cIGZUnknown* unknown = standard ? standard->GetIGZUnknown() : nullptr;
        void* raw = nullptr;
        if (unknown && unknown->QueryInterface(kGZIID_PlainObject, &raw) && raw) return static_cast<cSC4Lot*>(raw);
        return nullptr;
    }
    void WriteGrid(cIGZOStream& stream, cIGZSerializable* grid) override { SC4WriteGZSerializable(stream, grid); }
    // The read answers the grid interface (0xc9bd939a, the grid's first base); the developer wants its serializable view, a different
    // sub-object (casting the pointer as it came landed 8 bytes off the grid). The read's reference is handed on.
    cIGZSerializable* ReadGrid(cIGZIStream& stream) override {
        void* out = nullptr;
        if (!SC4ReadGZSerializable(stream, 0xc9bd939a, &out, false) || !out) return nullptr;
        auto* grid = static_cast<cIGZUnknown*>(out);
        void* view = nullptr;
        if (!grid->QueryInterface(0xe4fda3d4, &view) || !view) {
            grid->Release();
            return nullptr;
        }
        grid->Release();   // the view's reference replaces the read's
        return static_cast<cIGZSerializable*>(view);
    }
    static std::uint64_t NowMicros() {
        return platform::ClockMicroseconds();
    }
} g_host;

IGrowthDemandApi* DemandSimulatorApi::GetChannel(std::uint32_t type, std::uint32_t flags) {
    cSC4Demand* demand = NativeDemandChannel(type, flags);   // SL::spDemandSim vslot 0x30
    if (!demand) return nullptr;
    DemandChannel& channel = channels[type + flags];
    channel.demand = demand;
    return &channel;
}

}  // namespace

// Replaces the generated neutral host; installed before the city's components Init.
void InstallGrowthDeveloperHost() { sc4::SetGrowthDeveloperHost(&g_host); }

}  // namespace native

// ---- the demand simulator's view of the growth developers (NativeDemandHost.cpp)
namespace native {
std::uint32_t GrowthDeveloperKind(void* developer) {
    return developer ? static_cast<std::uint32_t>(static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetType()) : 0;
}
sc4::cSC4Demand* GrowthDeveloperDemandChannel(void* developer) {
    if (!developer) return nullptr;
    auto* channel = dynamic_cast<DemandChannel*>(static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetSourceDemand());
    return channel ? channel->demand : nullptr;
}
std::int16_t GrowthDeveloperDesirabilityAt(void* developer, unsigned x, unsigned z) {
    sc4::cSC4SimGrid<std::int16_t>* map = developer ? static_cast<sc4::cSC4GrowthDeveloper*>(developer)->GetDesirabilityMap() : nullptr;
    return map ? map->GetCellValue(static_cast<std::int32_t>(x), static_cast<std::int32_t>(z)) : 0;
}
sc4::cSC4SimGrid<std::int16_t>* GrowthDeveloperDesirabilityMap(std::uint32_t type) {
    sc4::cSC4GrowthDeveloper* d = GrowthDeveloperOfType(type);
    return d ? d->GetDesirabilityMap() : nullptr;
}
sc4::cSC4SimGrid<std::int16_t>* GrowthDeveloperPopulationMap(std::uint32_t type) {
    sc4::cSC4GrowthDeveloper* d = GrowthDeveloperOfType(type);
    return d ? d->GetPopulationMap() : nullptr;
}
std::vector<void*> AllGrowthDevelopers() {
    std::vector<void*> out;
    for (sc4::cSC4GrowthDeveloper* d : Developers()) out.push_back(d);
    return out;
}
}  // namespace native
