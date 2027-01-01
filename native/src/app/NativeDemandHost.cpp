// IDemandSimulatorHost on the native application (DEMAND-1; replaces the generated neutral stub, under which the demand simulator
// loaded no exemplar: no tunables, no demand channels set up, every R / C / I demand 0 with unset bounds, so growth never drew a
// developer). The exemplars come from the resource manager, the history from the city's history warehouse, the census from the
// zone developer's lots, the building catalogue and developers from the growth chain.
//
// The members the original simulator caches (Init, i386 0x00196f7e) answer as there: the ordinance factor is the ordinance
// simulator's GetCumulativeFactor (+0x60, vslot 0x64), the census cell workforce / EQ the residential simulator's (+0x64, vslots
// 0x78 / 0x8c), the connections the neighbours simulator's (+0x5c, vslots 0x40 / 0x44), the arrived traffic the traffic
// simulator's GetTrafficArrived (vslot 0x54) and the port trips the city's airport / seaport developers (cSC4City vslots
// 0x134 / 0x130, then vslot 0x34) (EvaluateConnectionUtilization, i386 0x001931da).
#include "platform/SimClock.h"
#include "platform/CrashLog.h"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <map>
#include <memory>

#include "app/NativeBuildingDevelopment.h"
#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeDemolition.h"
#include "app/NativeMods.h"
#include "app/NativePlumbing.h"
#include "app/NativePower.h"
#include "sc4/PlumbingSimulator.h"
#include "sc4/PowerSimulator.h"
#include "sc4/Budget.h"
#include "sc4/BudgetSimulator.h"
#include "app/NativeSimHosts.h"
#include "sc4/App.h"
#include "app/NativeGrowthDevelopers.h"
#include "gz/cGZPersistResourceManager.h"
#include "gz/cIGZPersistResourceKeyList.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/DemandSimulator.h"
#include "sc4/NeighborsSimulator.h"
#include "sc4/NeighborConnection.h"
#include "sc4/AirportDeveloper.h"
#include "sc4/SeaportDeveloper.h"
#include "sc4/TrafficSimulator.h"
#include "sc4/RegionalCity.h"
#include "app/NativeRegion.h"
#include "sc4/Exemplar.h"
#include "sc4/HistoryWarehouse.h"
#include "sc4/Lot.h"
#include "sc4/BuildingDevelopmentSimulator.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4Demand.h"

namespace native {
float NativeOrdinanceFactor(std::uint32_t property, std::uint32_t index);   // NativeDisasters.cpp
namespace {
using namespace sc4;

template <class T> T* Com(sc4::CityComponent c, std::uint32_t clsid) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}

class TypeFilter final : public cIGZPersistResourceKeyFilter {
public:
    explicit TypeFilter(std::uint32_t type) : type_(type) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool IsKeyIncluded(const cGZPersistResourceKey& key) override { return key.type == type_; }
private:
    std::uint32_t type_;
};

// The census's view of a lot (cISC4Lot +0x130 / +0x170 / +0x148 / +0x198).
class LotView final : public IDemandLot {
public:
    cSC4Lot* lot = nullptr;
    bool HasCapacity() const override { return lot && lot->HasCapacity(); }
    std::uint32_t GetBuildingType(bool ignoreFamily) const override { return lot ? lot->GetBuildingType(ignoreFamily) : 0; }
    std::int32_t GetOccupantWealth() const override { return lot ? lot->GetOccupantWealth() : 0; }
    std::uint16_t GetCapacity(std::uint32_t developerType, bool ignorePartial) const override { return lot ? lot->GetCapacity(developerType, ignorePartial) : 0; }
};

// A growth developer as the demand simulator sees it.
class DeveloperView final : public IDemandDeveloper {
public:
    void* developer = nullptr;
    std::uint32_t GetType() const override { return GrowthDeveloperKind(developer); }
    std::uint32_t GetDeveloperType() const override { return GrowthDeveloperSubType(developer); }
    cSC4Demand* GetSourceDemand() const override { return GrowthDeveloperDemandChannel(developer); }
    std::int16_t DesirabilityAt(unsigned x, unsigned z) const override { return GrowthDeveloperDesirabilityAt(developer, x, z); }
};

std::map<std::uint32_t, sc4::DemandBuildingProfile> g_demandProfiles;
}  // namespace

// Before the city's components Init: the capacities this city is played with (NativeKeepsGameCapacities).
void NativeChooseCityCapacities() {
    auto* demand = Com<cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
    const cSC4City* city = HostCity();
    // a region tile saved before the player founded a city on it is no old city
    const bool changed = NativeSetOldCity(city && city->GetEstablished() && !(demand && demand->FoundedWithSlider()));
    if (NativeSliderOn()) std::fprintf(stderr, "mods: this city's buildings have %s numbers\n", NativeKeepsGameCapacities() ? "the game's" : "the slider's");
    if (!changed) return;
    cSC4BuildingDevelopmentSimulator::ReloadCapacities();
    g_demandProfiles.clear();
}

// The census's copy of a building's profile (a structural copy of BuildingProfile's first fields), cached per type.
const sc4::DemandBuildingProfile* NativeDemandBuildingProfile(std::uint32_t buildingType) {
    auto it = g_demandProfiles.find(buildingType);
    if (it != g_demandProfiles.end()) return &it->second;
    const sc4::BuildingProfile* profile = NativeBuildingProfile(buildingType);
    if (!profile) return nullptr;
    sc4::DemandBuildingProfile& copy = g_demandProfiles[buildingType];
    copy.purpose = profile->purpose;
    copy.wealth = profile->wealth;
    copy.capacity = profile->capacity;
    copy.growthStage = profile->growthStage;
    copy.capacities = profile->capacities;
    return &copy;
}

namespace {

// A region city as the demand simulator reads it (demand.md §9): place, size, workforce, taxes, populations.
class RegionCityView final : public IDemandRegionCity {
public:
    explicit RegionCityView(cSC4RegionalCity* city) : city_(city) {}
    void GetPosition(int& x, int& z) const override { city_->GetPosition(x, z); }
    void GetCitySize(int& w, int& h) const override { city_->GetCitySize(w, h); }
    float WorkforcePercentage() const override { return city_->GetWorkforcePercentage(); }
    float GetTaxRate(std::uint32_t purpose) const override { return city_->GetTaxRate(purpose); }
    int GetPopulation(std::uint32_t purpose) const override { return city_->GetPopulation(purpose); }
    int GetExtrapolatedPopulation(std::uint32_t purpose) const override { return city_->GetExtrapolatedPopulation(purpose); }
    int GetAllowableExtrapolation(std::uint32_t purpose) const override { return city_->GetAllowableExtrapolation(purpose); }
    void ExtrapolateGrowth(std::uint32_t purpose, float amount) override { city_->ExtrapolateGrowth(purpose, amount); }
private:
    cSC4RegionalCity* city_;
};
std::map<cISC4RegionalCity*, std::unique_ptr<RegionCityView>> g_regionViews;   // the region keeps its cities for the session
IDemandRegionCity* RegionView(cISC4RegionalCity* city) {
    if (!city) return nullptr;
    auto& view = g_regionViews[city];
    if (!view) view = std::make_unique<RegionCityView>(static_cast<cSC4RegionalCity*>(city));
    return view.get();
}
// The neighbours simulator's cities (slots 21 / 22, unestablished ones left out).
void NeighborCities(bool all, std::list<IDemandRegionCity*>& out) {
    out.clear();
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(CityComponent::NeighborsSimulator) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    auto* neighbors = serializable->GetGZCLSID() == kGZCLSID_cSC4NeighborsSimulator ? static_cast<cSC4NeighborsSimulator*>(serializable) : nullptr;
    serializable->Release();
    if (!neighbors) return;
    std::list<cRZAutoRefCount<cISC4RegionalCity>> cities;
    if (all) neighbors->GetAllConnectedCities(cities, false);
    else neighbors->GetConnectedCities(cities, false);
    for (auto& ref : cities)
        if (IDemandRegionCity* view = RegionView(ref.get())) out.push_back(view);
}

// A neighbour connection as the utilization pass reads it (i386 connection vslots 0x0c / 0x14 / 0x24).
class ConnectionView final : public IDemandConnection {
public:
    cSC4NeighborConnection* connection = nullptr;
    sc4::cISCPropertyHolder* PropertyHolder() override { return connection ? static_cast<sc4::cISCPropertyHolder*>(connection) : nullptr; }
    std::uint32_t GetType() const override { return connection ? connection->GetType() : 0; }
    const void* CityOnOtherSide() const override { return connection ? connection->GetCityOnOtherSideOfConnection() : nullptr; }
};

template <class T> T* CityComponentAs(CityComponent component) {
    cSC4City* city = HostCity();
    return city ? dynamic_cast<T*>(city->GetComponent(component)) : nullptr;
}

// The record of the figures a city's demand totals were counted with. The original looks records up by key and never asks for
// this one, so it opens the city as before; it writes a city file from scratch, so a record never outlives the totals it describes.
const cGZPersistResourceKey kDemandCountedKey{0x6c4b38f1, 0x6c4b38f2, 0x6c4b38f1};
// False: the file has no such record, or one that cannot be read.
bool ReadCounted(cIGZPersistDBSegment* segment, std::int32_t& power, std::int32_t& water, DemandCounted& totals) {
    if (!segment || !segment->TestForRecord(kDemandCountedKey)) return false;
    std::uint32_t size = segment->GetRecordSize(kDemandCountedKey);
    if (size == 0xffffffffu || size < 8 || size % 4 != 0 || size > (1u << 20)) return false;
    std::vector<std::uint32_t> words(size / 4);
    if (segment->ReadRecord(kDemandCountedKey, words.data(), size) == 0xffffffffu) return false;
    power = static_cast<std::int32_t>(words[0]);
    water = static_cast<std::int32_t>(words[1]);
    return cSC4DemandSimulator::ReadCountedRecord({words.begin() + 2, words.end()}, totals);
}

class DemandHost final : public IDemandSimulatorHost {
public:
    bool MessageLot(cIGZUnknown* object, std::uint32_t& buildingType, sc4::cISCPropertyHolder*& building) override {
        buildingType = 0;
        building = nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return false;
        auto* lot = static_cast<cSC4Lot*>(raw);
        buildingType = lot->GetBuildingType(true);
        void* view = nullptr;
        if (cIGZUnknown* occupant = lot->GetBuilding(); occupant && occupant->QueryInterface(kGZIID_cISC4Occupant, &view) && view) {
            building = static_cast<cISC4Occupant*>(view)->AsPropertyHolder();
            static_cast<cISC4Occupant*>(view)->Release();
        }
        return true;
    }
    void LotsInUse(const std::function<void(std::uint32_t, std::uint32_t, sc4::cISCPropertyHolder*)>& each) override {
        auto* developer = Com<cSC4ZoneDeveloper>(sc4::CityComponent::ZoneDeveloper, cSC4ZoneDeveloper::kZoneDeveloperClassId);
        if (!developer) return;
        for (cSC4Lot* lot : developer->Lots()) {
            if (!lot || !lot->HasCapacity()) continue;
            sc4::cISCPropertyHolder* building = nullptr;
            void* view = nullptr;
            if (cIGZUnknown* occupant = lot->GetBuilding(); occupant && occupant->QueryInterface(kGZIID_cISC4Occupant, &view) && view) {
                building = static_cast<cISC4Occupant*>(view)->AsPropertyHolder();
                static_cast<cISC4Occupant*>(view)->Release();
            }
            each(lot->GetBuildingType(true), static_cast<std::uint32_t>(lot->GetOccupantWealth()), building);
        }
    }
    void AddShutdownCallback(bool (*)(void*), void*) override {}   // the app's shutdown callbacks: the native app tears the city down itself
    void AddNotification(cIGZMessageTarget2* target, std::uint32_t message) override { if (SL::spMS2) SL::spMS2->AddNotification(target, message); }
    void RemoveNotification(cIGZMessageTarget2* target, std::uint32_t message) override { if (SL::spMS2) SL::spMS2->RemoveNotification(target, message); }
    void AddSimulatorAgent(cIGZMessageTarget2* target, int interval) override { AddCitySimulatorAgent(target, interval, "cSC4DemandSimulator", 2); }
    void RemoveSimulatorAgent(cIGZMessageTarget2* target) override { RemoveCitySimulatorAgent(target); }
    // cISC4Demand::CalculateActiveDemand's announcement (0x426840a0 {id, value})
    void PostMessage(std::uint32_t type, std::uint32_t data1, std::int32_t data2) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetData1(data1);
        message->SetData2(static_cast<std::uint64_t>(static_cast<std::int64_t>(data2)));
        SL::spMS2->MessagePost(message, false);
        message->Release();
    }
    std::uint32_t CurrentDayNumber() override {
        auto* simulator = Com<cSC4Simulator>(sc4::CityComponent::Simulator, kGZCLSID_cSC4Simulator);
        return simulator ? simulator->GetSimDateNumber() : 0;
    }
    std::uint64_t NowCycles() override {   // mach_absolute_time in microseconds, with MillisecondsToCycles to match
        return platform::ClockMicroseconds();
    }
    float MillisecondsToCycles() override { return 1000.0f; }
    void ExemplarKeysOfType(std::uint32_t type, std::vector<cGZPersistResourceKey>& out) override {
        out.clear();
        if (!SL::spRM) return;
        cIGZPersistResourceKeyList* list = nullptr;
        TypeFilter filter(type);
        SL::spRM->GetAvailableResourceList(&list, &filter);
        if (!list) return;
        for (std::uint32_t i = 0; i < list->Size(); ++i) out.push_back(*list->GetKey(i));
        list->Release();
    }
    bool ReadsOnce(const cGZPersistResourceKey& key) override { return NativeModsReadOnce(key); }
    sc4::cISCPropertyHolder* LoadExemplar(const cGZPersistResourceKey& key) override {
        if (!SL::spRM) return nullptr;
        void* raw = nullptr;
        if (!SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        auto* exemplar = static_cast<cISCResExemplar*>(raw);
        sc4::cISCPropertyHolder* holder = exemplar->AsISCPropertyHolder();
        held_.emplace(holder, exemplar);
        return holder;
    }
    void ReleaseExemplar(sc4::cISCPropertyHolder* holder) override {
        auto it = held_.find(holder);
        if (it == held_.end()) return;
        it->second->Release();
        held_.erase(it);
    }
    void CityCellCount(int& x, int& z) override {
        cSC4City* city = HostCity();
        x = city ? city->CellCountX() : 0;
        z = city ? city->CellCountZ() : 0;
    }
    std::uint32_t AirportTrips() override {
        auto* airports = CityComponentAs<cSC4AirportDeveloper>(CityComponent::AirportDeveloper);
        return airports ? static_cast<std::uint32_t>(airports->GetNumAirportTrips()) : 0;
    }
    std::uint32_t SeaportTrips() override {
        auto* seaports = CityComponentAs<cSC4SeaportDeveloper>(CityComponent::SeaportDeveloper);
        return seaports ? static_cast<std::uint32_t>(seaports->GetNumSeaportTrips()) : 0;
    }
    IDemandRegionCity* CurrentRegionCity() override { return RegionView(NativeCurrentRegionalCity()); }
    void HistoryMinMaxAverage(std::uint32_t series, std::uint32_t fromDay, std::uint32_t toDay, float& minimum, float& maximum, float& average) override {
        minimum = maximum = average = 0.0f;
        if (cSC4HistoryWarehouse* history = History()) history->GetMinMaxAverageDays(series, fromDay, toDay, minimum, maximum, average);
    }
    void HistoryRecord(std::uint32_t series, std::int32_t value) override { if (cSC4HistoryWarehouse* history = History()) history->RecordHistoryData(series, value); }
    void HistoryQueueLength(std::uint32_t series, std::uint32_t length) override { if (cSC4HistoryWarehouse* history = History()) history->SetHistoryDataQueueLength(series, length); }
    // UpdateTaxAndEconomyModifiers (i386 0x00191b66): SL::spSC4 GetNation -> vslot 0x40 GetEconomyModifier(demand type).
    float NationDemandModifier(std::uint32_t type) override {
        cSC4App* app = BootApplication();
        cISC4Nation* nation = app ? app->GetNation() : nullptr;
        return nation ? nation->GetEconomyModifier(type) : 0.0f;
    }
    float OrdinanceFactor(std::uint32_t property, std::uint32_t index) override { return NativeOrdinanceFactor(property, index); }
    void AllConnections(std::vector<IDemandConnection*>& out) override { Connections(false, 0, out); }
    void ConnectionsOfType(std::uint32_t type, std::vector<IDemandConnection*>& out) override { Connections(true, type, out); }
    void AllConnectedCities(std::list<IDemandRegionCity*>& out) override { NeighborCities(true, out); }
    void ConnectedCities(std::list<IDemandRegionCity*>& out) override { NeighborCities(false, out); }
    std::uint32_t TrafficArrived(sc4::cISCPropertyHolder* holder, std::uint32_t kind) override { return holder ? cSC4TrafficSimulator::GetTrafficArrived(holder, kind) : 0; }
    const DemandBuildingProfile* BuildingProfile(std::uint32_t buildingType) override { return NativeDemandBuildingProfile(buildingType); }
    std::uint32_t DeveloperType(std::uint32_t purpose, std::int32_t wealth) override { return NativeDeveloperType(purpose, wealth); }
    IDemandDeveloper* Developer(std::uint32_t developerType) override {
        void* d = GrowthDeveloperOfType(developerType);
        if (!d) return nullptr;
        DeveloperView& view = views_[d];
        view.developer = d;
        return &view;
    }
    void Developers(std::vector<IDemandDeveloper*>& out) override {
        out.clear();
        for (void* d : AllGrowthDevelopers()) {
            DeveloperView& view = views_[d];
            view.developer = d;
            out.push_back(&view);
        }
    }
    void AllBuildingTypes(std::vector<std::uint32_t>& out) override { NativeAllBuildingTypes(out); }
    bool BuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) override { return NativeBuildingKeyFromType(type, key); }
    bool SavedCounted(DemandCounted& out) override {
        const cSC4App* app = BootApplication();
        std::int32_t power = 0, water = 0;
        return app && ReadCounted(app->CitySegment(), power, water, out);
    }
    void CountedBuildings(std::vector<std::pair<std::uint32_t, std::uint32_t>>& out) override {
        out.clear();
        auto* developer = Com<cSC4ZoneDeveloper>(sc4::CityComponent::ZoneDeveloper, cSC4ZoneDeveloper::kZoneDeveloperClassId);
        if (!developer || !NativeModsChangePairs()) return;
        for (const cSC4Lot* lot : developer->Lots())
            if ((lot->GetState() & 0xfe) == 2) out.emplace_back(lot->GetBuildingType(true), lot->GetOccupantWealth());
    }
    bool PairsWithoutMods(const cGZPersistResourceKey& key, std::uint32_t property, std::vector<std::uint32_t>& pairs) override {
        return !(property == kDemandPropBuildingCapacities && NativeKeepsGameCapacities()) && NativePairsWithoutMods(key, property, pairs);
    }
    bool CountAtShippedNumbers() override { return SliderCity(); }   // else its buildings have them
    bool SliderCity() override { return NativeSliderOn() && !NativeKeepsGameCapacities(); }
    std::int32_t DayOfLastSuccessfulBuild(std::uint32_t developerType) override { return NativeDayOfLastSuccessfulBuild(developerType); }
    IDemandLot* LotAt(int x, int z, int) override {
        auto* developer = Com<cSC4ZoneDeveloper>(sc4::CityComponent::ZoneDeveloper, cSC4ZoneDeveloper::kZoneDeveloperClassId);
        cSC4Lot* lot = developer ? developer->GetLot(x, z, true) : nullptr;   // the census visits a lot once, at its anchor cell
        if (!lot) return nullptr;
        lot_.lot = lot;
        return &lot_;
    }
    float CellWorkforcePercent(unsigned x, unsigned z) override { return NativeResidentialWorkforcePercent(int(x), int(z)); }
    float CellEQ(unsigned x, unsigned z) override { return NativeResidentialCellEQ(int(x), int(z)); }

private:
    static cSC4HistoryWarehouse* History() { return Com<cSC4HistoryWarehouse>(sc4::CityComponent::HistoryWarehouse, kGZCLSID_cSC4HistoryWarehouse); }
    std::multimap<sc4::cISCPropertyHolder*, cISCResExemplar*> held_;   // one entry per acquire: the same exemplar may be held twice
    std::map<void*, DeveloperView> views_;
    // the connections stay referenced until the next request; a view per connection, stable while it lives
    void Connections(bool ofType, std::uint32_t type, std::vector<IDemandConnection*>& out) {
        out.clear();
        held_connections_.clear();
        cSC4NeighborsSimulator* neighbors = CityNeighborsSimulator();
        if (!neighbors) return;
        if (ofType) neighbors->GetConnectionsOfType(type, held_connections_);
        else neighbors->GetAllConnections(held_connections_);
        for (auto& ref : held_connections_) {
            auto* connection = dynamic_cast<cSC4NeighborConnection*>(ref.get());
            if (!connection) continue;
            ConnectionView& view = connection_views_[connection];
            view.connection = connection;
            out.push_back(&view);
        }
    }
    ConnectionList held_connections_;
    std::map<const void*, ConnectionView> connection_views_;
    LotView lot_;
};

}  // namespace

namespace {
cSC4DemandSimulator* DemandSimulator() {
    return Com<cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
}
}  // namespace

// A private school with the Private School Funding Sliders mod is paid for through budget items the mod gives its building. The
// building keeps them as its own, as a station's lot does, so its costs leave the budget with it after the mod is turned off.
static void KeepPrivateSchoolFunding() {
    auto* budget = Com<cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator, kGZCLSID_cSC4BudgetSimulator);
    IDemandSimulatorHost* host = DemandSimulatorHost();
    if (!budget || !host || !BuiltinModOn("privateschoolfunding")) return;
    host->LotsInUse([&](std::uint32_t type, std::uint32_t, sc4::cISCPropertyHolder* building) {
        if (!building || (type != 0x03180000u && type != 0x03790000u && type != 0x037a0000u)) return;
        std::vector<BudgetItem> items;
        if (!budget->GetBudgetItemInfo(building, items)) return;
        for (const BudgetItem& item : items) {
            cSC4DepartmentBudget* department = budget->GetDepartmentBudget(static_cast<std::uint32_t>(item.departmentId));
            if (!department || !department->IsLocallyFundedObjectInDepartment(building, static_cast<std::uint32_t>(item.reserved8))) continue;
            cSC4BudgetSimulator::CopyBudgetItemProperties(building, building);
            return;
        }
    });
}

// The record: the power and water needs of the buildings as a word each, then the demand simulator's figures.
bool NativeWriteDemandCounted(cIGZPersistDBSegment* segment) {
    KeepPrivateSchoolFunding();
    cSC4DemandSimulator* simulator = DemandSimulator();
    cSC4PowerSimulator* power = NativePowerSimulator();
    cSC4PlumbingSimulator* water = NativePlumbingSimulator();
    if (!segment || !simulator || !power || !water) return true;   // nothing to write
    std::vector<std::uint32_t> words{static_cast<std::uint32_t>(power->CountConsumption().total), static_cast<std::uint32_t>(water->CountWaterDemand())};
    const std::vector<std::uint32_t> demand = simulator->CountedRecord();
    words.insert(words.end(), demand.begin(), demand.end());
    if (segment->WriteRecord(kDemandCountedKey, words.data(), static_cast<std::uint32_t>(words.size() * 4))) return true;
    platform::LogStep("city: the record of the job counts could not be written");
    return false;
}

void NativeReadDemandCounted(cIGZPersistDBSegment* segment) {
    cSC4DemandSimulator* simulator = DemandSimulator();
    cSC4PowerSimulator* power = NativePowerSimulator();
    cSC4PlumbingSimulator* water = NativePlumbingSimulator();
    if (!segment || !simulator || !power || !water) return;
    DemandCounted saved;
    std::int32_t savedPower = 0, savedWater = 0;
    const bool known = ReadCounted(segment, savedPower, savedWater, saved);
    if (!known && segment->TestForRecord(kDemandCountedKey)) platform::LogStep("city: the record of the job counts could not be read");
    if (const int changed = known ? simulator->CorrectedTotals() : simulator->CorrectIndustryTotals())   // known: done in its Init (SavedCounted)
        platform::LogStep("city: %d demand totals corrected: the figures of the city's buildings changed since they were counted", changed);
    cSC4PowerSimulator::Consumption counted = power->CountConsumption();
    const auto off = power->CompareConsumption(counted);
    const bool wrong = known ? savedPower != counted.total
                             : off.negative || FarFromBuildings(power->totalConsumption, counted.total, static_cast<double>(off.sum));
    if (wrong && off.cells != 0) {
        platform::LogStep("city: power needs corrected from %d to %d", power->totalConsumption, counted.total);
        power->SetConsumption(std::move(counted));
    }
    const std::int64_t used = water->CountWaterDemand(), total = water->GetWaterDemand();
    if (used != total && (known ? savedWater != static_cast<std::int32_t>(used)
                                : FarFromBuildings(static_cast<double>(total), static_cast<double>(used), std::fabs(static_cast<double>(total - used))))) {
        platform::LogStep("city: water needs corrected from %lld to %lld", static_cast<long long>(total), static_cast<long long>(used));
        water->SetWaterDemand(used);
    }
}

// Kit command `demandtotals`: every demand's totals beside what the lots in use and the links account for. Read-only.
void NativeDemandTotalsReport() {
    cSC4DemandSimulator* simulator = DemandSimulator();
    if (!simulator) return;
    const DemandCounted counted = simulator->Counted();
    std::map<std::uint32_t, DemandCounted::Totals> links;
    for (const auto& [link, share] : counted.links) {
        const auto& [owner, type, target] = link;
        if (type == kDemandPropLinkSum) continue;
        const auto it = simulator->DemandsForTest().find(owner);
        if (it == simulator->DemandsForTest().end() || !it->second) continue;
        const double passed = double(share) * (type == kDemandPropLinkHi ? it->second->QueryDemandValue() : it->second->QuerySupplyValue());
        (type == kDemandPropLinkLo ? links[target].supply : links[target].demand) += passed;
    }
    for (const auto& [owner, link] : simulator->LinksForTest())
        std::printf("demandlink: %05x -> %05x %08x %g\n", owner, link.targetId, link.type, link.percent);
    for (const auto& [id, demand] : simulator->DemandsForTest()) {
        if (!demand) continue;
        const auto b = counted.buildings.find(id);
        const DemandCounted::Totals own = b == counted.buildings.end() ? DemandCounted::Totals{} : b->second;
        std::printf("demandtotals: %05x supply %.1f buildings %.1f links %.1f | demand %.1f buildings %.1f links %.1f\n", id, demand->QuerySupplyValue(),
                    own.supply, links[id].supply, demand->QueryDemandValue(), own.demand, links[id].demand);
    }
    if (cSC4PlumbingSimulator* water = NativePlumbingSimulator())
        std::printf("watertotals: needs %lld buildings %lld\n", static_cast<long long>(water->GetWaterDemand()), static_cast<long long>(water->CountWaterDemand()));
}

void InstallDemandSimulatorHost() {
    static DemandHost host;
    sc4::SetDemandSimulatorHost(&host);
}

}  // namespace native
