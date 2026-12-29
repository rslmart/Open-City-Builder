// The building development simulator on the native application (notes/GROWTH_PLAN.md layer 1). Replaces the generated neutral
// IBuildingDevelopmentSimHost: the building / simulator exemplars come from the resource manager (so the building catalogue and the
// growth developers exist), the simulator becomes a real simulator agent and SL::spMS2 listener through a message-target adapter,
// its construction resources are a real cSC4Demand, and its growth developers are real cSC4GrowthDeveloper objects.
//
// Still neutral (each logs SC4_UNWIRED or is named here): the foundation occupants (layer 4), the
// maintenance cost and localized names, the lot configurations behind the zone capacity map.
#include "platform/SimClock.h"
#include "app/NativeMods.h"
#include "app/NativeZoneDeveloperHost.h"
#include "app/NativeBuildingDevelopment.h"

#include <cstdio>
#include <functional>
#include <string>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <array>
#include <chrono>
#include <map>
#include <utility>

#include "rz/cRZRandom.h"

#include "app/NativeCity.h"
#include "app/NativeGrowthDevelopers.h"
#include "app/NativeKeyboard.h"
#include "gz/CommandServer.h"
#include "app/NativeLotConstruction.h"
#include "app/NativeUi.h"
#include "gz/CheatCodeManager.h"
#include "gz/cGZPersistResourceManager.h"
#include "gz/cIGZPersistResourceKeyList.h"
#include "platform/Unwired.h"
#include "sc4/AdvisorSystem.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/BuildingDevelopmentSimulator.h"
#include "sc4/Lot.h"
#include "sc4/LotConfiguration.h"
#include "sc4/cSC4SimGrid.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/cSTETerrain.h"
#include "sc4/DemandSimulator.h"
#include "sc4/Exemplar.h"
#include "sc4/FoundationOccupant.h"
#include "sc4/LotDeveloper.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4Demand.h"

namespace native {
namespace {
using namespace sc4;

// Every key of one resource type.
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

template <class T> T* CityComponent(sc4::CityComponent c, std::uint32_t clsid) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}

// The simulator's cIGZMessageTarget2 view (+0x10 in the original): the message server and the simulator deliver to it.
class SimulatorTarget final : public cIGZMessageTarget2 {
public:
    explicit SimulatorTarget(cSC4BuildingDevelopmentSimulator* simulator) : simulator_(simulator) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != kGZIID_cIGZMessageTarget2 && iid != 1) return false;
        *out = static_cast<cIGZMessageTarget2*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return refs_ > 1 ? --refs_ : 1; }   // owned by the host's table
    bool DoMessage(cIGZMessage2* message) override {
        static const bool trace = std::getenv("SC4_SIMDEBUG") != nullptr;
        if (trace && message && (message->GetType() == 0x66956816 || message->GetType() == 0x66956810))
            std::fprintf(stderr, "building development: month %08x, stage %d, %zu developers;%s\n", message->GetType(), simulator_ ? simulator_->GrowthStage() : -1,
                         simulator_ ? simulator_->GetDevelopers().size() : 0, GrowthDevelopersSummary().c_str());
        return simulator_ ? simulator_->DoMessage(message) : true;
    }
private:
    cSC4BuildingDevelopmentSimulator* simulator_;
    std::uint32_t refs_ = 1;
};
std::map<cSC4BuildingDevelopmentSimulator*, SimulatorTarget*> g_targets;
constexpr std::uint32_t kPlaceBuilding = 0x0b99ae81;   // the PlaceBuilding command
constexpr std::uint32_t kMessages[] = {0xe8bda2e7, 0x278e6003, 0x99ef1142, 0x99ef1143, kPlaceBuilding};
constexpr int kAgentIntervals[] = {0, 4, 6, 10};
// The three cheats Init registers with SL::spCCM and listens to (0x10014ce64): no plumbing needed, no power needed, the coffee bar.
constexpr std::pair<std::uint32_t, const char*> kCheats[] = {{0x491865e1, "HowDryIAm"}, {0x08dad89a, "FightThePower"}, {0x6ab6a2d7, "Barstuck"}};
cGZCheatCodeManager* CheatCodes() { return dynamic_cast<cGZCheatCodeManager*>(SL::spCCM); }

// cSC4Demand as the construction resources (+0xe0): supply = the month's total, demand = what construction holds.
class ConstructionResources final : public IConstructionResources {
public:
    float Total() const override { return demand_.QuerySupplyValue(); }       // vslot 0x40
    float Used() const override { return demand_.QueryDemandValue(); }        // vslot 0x48
    void Add(float amount) override { demand_.AddToDemandValue(amount); }      // vslot 0x88
    void Update() override { demand_.EndOfCycle(); }                           // vslot 0xf0
    void Init() override { demand_.Init(); }
    void SetTotal(float total) override { demand_.SetSupplyValue(total); }     // vslot 0x90
    void SetUsed(float used) override { demand_.SetDemandValue(used); }        // vslot 0x98
    cSC4Demand* Demand() override { return &demand_; }                         // the record's construction node
private:
    cSC4Demand demand_;
};

// One cSC4GrowthDeveloper (a COM object: the reference taken at creation is the simulator's).
class GrowthDeveloperRef final : public IGrowthDeveloperRef {
public:
    GrowthDeveloperRef() : developer_(NewGrowthDeveloper()) {}
    explicit GrowthDeveloperRef(void* adopted) : developer_(adopted) {}
    ~GrowthDeveloperRef() override { native::ReleaseGrowthDeveloper(developer_); }   // the wrapper's one reference
    GrowthDeveloperRef(const GrowthDeveloperRef&) = delete;
    GrowthDeveloperRef& operator=(const GrowthDeveloperRef&) = delete;
    void Init(cISCPropertyHolder* properties) override { GrowthDeveloperInit(developer_, properties); }
    void StartMapUpdate() override { GrowthDeveloperStartMapUpdate(developer_); }
    bool IsMapUpdateFinished() const override { return GrowthDeveloperMapUpdateFinished(developer_); }
    std::uint32_t SubType() const override { return GrowthDeveloperSubType(developer_); }
    bool ListsValid() const override { return GrowthDeveloperListsValid(developer_); }
    std::vector<GrowthTract> GrowthList() const override {
        std::vector<std::array<std::int32_t, 3>> items;
        GrowthDeveloperGrowthList(developer_, items);
        std::vector<GrowthTract> out;
        for (const auto& i : items) out.push_back(GrowthTract{i[0], i[1], i[2]});
        return out;
    }
    float ActiveDemand() const override { return GrowthDeveloperActiveDemand(developer_); }
    std::int32_t Purpose() const override { return GrowthDeveloperPurpose(developer_); }
    std::vector<GrowthTract> DeclineList() const override {
        std::vector<std::array<std::int32_t, 3>> items;
        GrowthDeveloperDeclineList(developer_, items);
        std::vector<GrowthTract> out;
        for (const auto& i : items) out.push_back(GrowthTract{i[0], i[1], i[2]});
        return out;
    }
    cIGZUnknown* Object() const override { return GrowthDeveloperObject(developer_); }   // the record's developer reference
    void* Handle() const { return developer_; }
private:
    void* developer_;
};

// SL::spTractDeveloper: the city's cSC4TractDeveloper, reached through NativeTractDevelopment.cpp.
class TractDeveloperRef final : public ITractDeveloperRef {
public:
    int ExecuteOutcome(const TractOutcome& outcome) override {   // vslot 0x30 Decline
        auto* ref = static_cast<GrowthDeveloperRef*>(outcome.source);   // every developer this host made is one
        return ref ? NativeTractDecline(ref->Handle(), outcome.a, outcome.b, outcome.flag) : 0;
    }
    int Grow(IGrowthDeveloperRef* developer, int x, int z, std::uint8_t style) override {
        auto* ref = static_cast<GrowthDeveloperRef*>(developer);   // every developer this host made is one
        return ref ? NativeTractGrow(ref->Handle(), x, z, style) : 0;
    }
} g_tract;

sc4::cISC4OccupantManager* Occupants() {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
    auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
    manager->Release();   // the city keeps the manager
    return manager;
}
sc4::cSTETerrain* Terrain() {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Terrain) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    serializable->Release();
    return static_cast<sc4::cSTETerrain*>(serializable);
}

// A building occupant while AddNewBuildingOccupant places it: the slots it calls on the new cSC4BuildingOccupant. The wrapper
// holds the creation reference; ReleaseBuilding drops it (the occupant manager keeps its own once inserted).
class PlacedBuilding final : public IPlacedBuilding {
public:
    PlacedBuilding() : occupant(new sc4::cSC4BuildingOccupant()) { occupant->AddRef(); }   // operator new + vslot 0x4
    cISCPropertyHolder* PropertyHolder() override { return occupant->AsPropertyHolder(); }
    void SetBuildingType(std::uint32_t type) override { occupant->SetBuildingType(type); }                      // 0x14
    void SetBounds(const float minimum[3], const float maximum[3]) override { occupant->SetBoundingBox(minimum, maximum); }   // 0x20
    void SetRotation(int rotation) override { occupant->SetOrientation(rotation); }                              // 0x3c
    void FinishPlacement() override { occupant->Init(); }                                                         // 0x64
    void SetPosition(const float position[3]) override { occupant->SetPosition(position); }                      // 0x70
    void GetBounds(float minimum[3], float maximum[3]) override { occupant->GetBoundingBox(minimum, maximum); }   // 0x74
    sc4::cSC4BuildingOccupant* occupant;
    bool inserted = false;
};

sc4::cSC4LotDeveloper* LotDeveloperOf() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::LotDeveloper) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    auto* developer = serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4LotDeveloper ? static_cast<sc4::cSC4LotDeveloper*>(serializable) : nullptr;
    serializable->Release();
    return developer;
}

// A foundation occupant being placed (cSC4BuildingDevelopmentSimulator::AddNewFoundationOccupant): the recovered occupant, its
// cISC4FoundationOccupant calls mapped onto it (i386 slots in the comments).
class PlacedFoundation final : public IPlacedFoundation {
public:
    PlacedFoundation() : occupant(new sc4::cSC4FoundationOccupant()) { occupant->AddRef(); }   // operator new + vslot 0x4
    cISCPropertyHolder* PropertyHolder() override { return occupant->AsPropertyHolder(); }
    std::uint32_t FoundationType() override { return occupant->GetFoundationType(); }                  // 0x10
    void SetFoundationType(std::uint32_t type) override { occupant->SetFoundationType(type); }        // 0x14
    void SetHeight(float height) override { occupant->SetMaxHeight(height); }                         // 0x1c
    void SetSize(const float size[3]) override { occupant->SetSize(size); }                           // 0x20
    void SetStyle(int style) override { occupant->SetUsage(style); }                                  // 0x28
    void SetRotation(int rotation) override { occupant->SetOrientation(rotation); }                   // 0x30
    void SetPosition(const float position[3]) override { occupant->SetPosition(position); }           // 0x4c
    // the 0xac2b5f7 view, vslot 0x18: the foundation exemplar (the holder of a resource exemplar) becomes the default one
    void ApplyExemplar(cISCPropertyHolder* exemplar) override {
        if (auto* resource = dynamic_cast<cISCResExemplar*>(exemplar)) occupant->SetDefaultExemplar(resource);
    }
    void FinishPlacement() override { occupant->Init(); }
    sc4::cSC4FoundationOccupant* occupant;
    bool inserted = false;
};

// IBuildingPlacementServices: the growth developers, and the building occupants AddNewBuildingOccupant places.
class PlacementServices final : public IBuildingPlacementServices {
public:
    IPlacedBuilding* CreateBuilding() override { return new PlacedBuilding(); }
    void ReleaseBuilding(IPlacedBuilding* building) override {   // vslot 0x8; the wrapper goes with the last use (NativeAddNewBuildingOccupant)
        auto* placed = static_cast<PlacedBuilding*>(building);
        sc4::cSC4BuildingOccupant* occupant = placed->occupant;
        if (!placed->inserted) delete placed;
        occupant->Release();
    }
    IPlacedFoundation* CreateFoundation() override { return new PlacedFoundation(); }
    void ReleaseFoundation(IPlacedFoundation* foundation) override {
        auto* placed = static_cast<PlacedFoundation*>(foundation);
        sc4::cSC4FoundationOccupant* occupant = placed->occupant;
        delete placed;
        occupant->Release();
    }
    // the lot developer's GetLowestOrHighestAreaAltitude(cells, which == 1 (lowest), include water): BDS +0xd8 vslot 0x80
    float FoundationSurfaceHeight(const int* cells, int which) override {
        sc4::cSC4LotDeveloper* developer = LotDeveloperOf();
        return developer ? developer->GetLowestOrHighestAreaAltitude(sc4::LotCellRect{cells[0], cells[1], cells[2], cells[3]}, which != 0, true) : 0.0f;
    }
    // @ i386 0x000fc808: the building's exemplar becomes the occupant's default exemplar (the 0xac2b5f7 view, vslot 0xc), and its
    // size (0x27812810) the bounding box from the origin.
    void LoadBuildingProperties(IPlacedBuilding& building, std::uint32_t type) override {
        auto& placed = static_cast<PlacedBuilding&>(building);
        if (type == 0) type = placed.occupant->GetBuildingType();
        cGZPersistResourceKey key;
        void* raw = nullptr;
        if (!NativeBuildingKeyFromType(type, key) || !SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return;
        auto* exemplar = static_cast<cISCResExemplar*>(raw);
        placed.occupant->SetDefaultExemplar(exemplar);
        std::vector<float> size;
        if (cSCPropertyHelp::GetPropertyValue(exemplar->AsISCPropertyHolder(), 0x27812810, size) && size.size() >= 3) {
            const float origin[3] = {0.0f, 0.0f, 0.0f};
            placed.occupant->SetBoundingBox(origin, size.data());
        }
        exemplar->Release();
    }
    IGrowthDeveloperRef* CreateGrowthDeveloper() override { return new GrowthDeveloperRef(); }
    IGrowthDeveloperRef* AdoptGrowthDeveloper(cIGZUnknown* object) override {
        void* developer = native::AdoptGrowthDeveloper(object);
        return developer ? new GrowthDeveloperRef(developer) : nullptr;
    }
    void ReleaseGrowthDeveloper(IGrowthDeveloperRef* developer) override { delete static_cast<GrowthDeveloperRef*>(developer); }   // every one this host made is one
    // AddNewBuildingOccupant (i386 0x000fc94e): the lot developer (+0x88) vslot 0x44 GetLowestOrHighestAreaAltitude(rect, highest, with water) over the
    // building's bounds as they are (the original passes the footprint before it is placed at the position).
    float SurfaceHeightForFootprint(const float rect[4]) override {
        sc4::cSC4LotDeveloper* developer = LotDeveloperOf();
        return developer ? developer->GetLowestOrHighestAreaAltitude(sc4::LotMetreRect{rect[0], rect[1], rect[2], rect[3]}, false, true) : 0.0f;
    }
    void CellToPosition(int x, int z, float& px, float& pz) override { px = (static_cast<float>(x) + 0.5f) * 16.0f; pz = (static_cast<float>(z) + 0.5f) * 16.0f; }
    void PositionToCell(float x, float z, int& cx, int& cz) override {
        if (cSC4City* city = HostCity()) city->PositionToCell(x, z, cx, cz);
        else { cx = static_cast<int>(x / 16.0f); cz = static_cast<int>(z / 16.0f); }
    }
    float TerrainHeight(float x, float z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    bool OccupantAtCell(int cx, int cz, std::uint32_t type) override {   // occupant manager vslot 0x80 GetFirstOccupantByStandardCityCell
        sc4::cISC4OccupantManager* occupants = Occupants();
        sc4::cISC4Occupant* occupant = nullptr;
        if (!occupants || !occupants->GetFirstOccupantByStandardCityCell(occupant, cx, cz, type) || !occupant) return false;
        occupant->Release();
        return true;
    }
    // BDS vslot 0x18 (i386 0x000f6ed8): occupant manager vslot 0x50 InsertOccupant(building, 0).
    bool AddOccupant(IPlacedOccupant* occupant, bool) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        if (auto* foundation = dynamic_cast<PlacedFoundation*>(occupant)) {
            foundation->inserted = occupants && occupants->InsertOccupant(foundation->occupant->AsOccupant(), 0);
            return foundation->inserted;
        }
        auto* placed = static_cast<PlacedBuilding*>(occupant);
        placed->inserted = occupants && occupants->InsertOccupant(placed->occupant->AsOccupant(), 0);
        return placed->inserted;
    }
    // occupant manager vslot 0xa8 [21] RemoveOccupant(occupant, shutdown, 0) (DemolishFoundationOccupant)
    bool RemoveOccupant(IPlacedOccupant* occupant, bool shutdown, bool) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        if (!occupants || !occupant) return false;
        if (auto* foundation = dynamic_cast<PlacedFoundation*>(occupant)) {
            const bool removed = foundation->inserted && occupants->RemoveOccupant(foundation->occupant->AsOccupant(), shutdown, 0);
            if (removed) foundation->inserted = false;
            return removed;
        }
        auto* placed = static_cast<PlacedBuilding*>(occupant);
        const bool removed = placed->inserted && occupants->RemoveOccupant(placed->occupant->AsOccupant(), shutdown, 0);
        if (removed) placed->inserted = false;
        return removed;
    }
} g_placement;

class BuildingDevelopmentHost final : public IBuildingDevelopmentSimHost {
public:
    bool NoPlumbingNeeded() override { return ChosenBuildingCheats().noWater; }   // the Cheats rows (native)
    bool NoPowerNeeded() override { return ChosenBuildingCheats().noPower; }
    void ForEachExemplarKey(const std::function<void(const cGZPersistResourceKey&)>& fn) override {
        if (!SL::spRM) return;
        cIGZPersistResourceKeyList* list = nullptr;
        TypeFilter filter(0x6534284a);
        SL::spRM->GetAvailableResourceList(&list, &filter);
        if (!list) return;
        std::vector<cGZPersistResourceKey> keys;
        for (std::uint32_t i = 0; i < list->Size(); ++i) keys.push_back(*list->GetKey(i));
        list->Release();
        for (const cGZPersistResourceKey& key : keys) fn(key);
    }
    cISCPropertyHolder* AcquireExemplar(const cGZPersistResourceKey& key) override {
        if (!SL::spRM) return nullptr;
        void* raw = nullptr;
        if (!SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        auto* exemplar = static_cast<cISCResExemplar*>(raw);
        cISCPropertyHolder* holder = exemplar->AsISCPropertyHolder();
        held_.emplace(holder, exemplar);
        return holder;
    }
    void ReleaseExemplar(cISCPropertyHolder* holder) override {
        auto it = held_.find(holder);
        if (it == held_.end()) return;
        it->second->Release();
        held_.erase(it);
    }
    // LoadBuildingProperties (i386 0x000fb866): SL::spBudgetSim vslot 0x190 GetBudgetItemInfo(exemplar, items), the items'
    // costs summed (the 64-bit word at i386 +0xc of each 0x1c-byte item). The catalogue loads in the simulator's Init, after
    // the budget simulator's (cSC4City::Init order); without one there is nothing to sum.
    std::int64_t MaintenanceCost(cISCPropertyHolder* exemplar) override {
        cSC4BudgetSimulator* budget = CityComponent<cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator, kGZCLSID_cSC4BudgetSimulator);
        if (!budget) return 0;
        std::vector<BudgetItem> items;
        budget->GetBudgetItemInfo(exemplar, items);
        std::int64_t total = 0;
        for (const BudgetItem& item : items) total += item.cost;
        return total;
    }
    bool LoadLocalizedName(cISCPropertyHolder* exemplar, std::uint32_t property, cRZString& out) override {
        return LoadExemplarString(out, exemplar, property);   // SC4LoadExemplarString with the game's detokenizer
    }
    void CityCellSize(float& x, float& z) override { x = 16.0f; z = 16.0f; }
    bool CityCellCounts(int& x, int& z) override {
        cSC4City* city = HostCity();
        if (!city) return false;
        x = city->CellCountX();
        z = city->CellCountZ();
        return x > 0 && z > 0;
    }
    void PostBuildingTypesUpdated() override {}
    std::int32_t SimulatorDay() override {
        cSC4Simulator* simulator = CityComponent<cSC4Simulator>(sc4::CityComponent::Simulator, kGZCLSID_cSC4Simulator);
        return simulator ? static_cast<std::int32_t>(simulator->GetSimDateNumber()) : 0;
    }
    // CalculateMaxCapacity (i386 0x000fa9e8): SL::spLotConfigurationManager vslot 0x50 GetLotConfigurationMap, and of each
    // configuration GetSize (vslot 0x1c), IsCompatibleWithZoneType (vslot 0x3c) for the 16 zone types and the primary building
    // object (vslot 0x60: orientation +2, x +4, z +0xc, its building or family ids +0x28). A configuration without a primary
    // building contributes nothing. The manager has loaded them: it initializes before this simulator (cSC4City::Init).
    void LotConfigurations(std::vector<LotConfigurationInfo>& out) override {
        NativeForEachLotConfiguration([&out](cSC4LotConfiguration* configuration) {
            cSC4LotConfigurationObject* building = configuration ? configuration->GetPrimaryBuildingConfigurationObject() : nullptr;
            if (!building) return;
            LotConfigurationInfo info;
            configuration->GetSize(info.sizeX, info.sizeZ);
            info.buildingIds = building->extra;
            info.objectX = building->x;
            info.objectZ = building->z;
            info.objectOrientation = building->orientation;
            info.zoneCompatibility.resize(16);
            for (int zone = 0; zone < 16; ++zone) info.zoneCompatibility[zone] = configuration->IsCompatibleWithZoneType(zone);
            out.push_back(std::move(info));
        });
    }

    void RegisterMessageTarget(cSC4BuildingDevelopmentSimulator* simulator) override {
        if (!simulator || g_targets.count(simulator)) return;
        auto* target = new SimulatorTarget(simulator);
        g_targets[simulator] = target;
        if (SL::spMS2) for (std::uint32_t type : kMessages) SL::spMS2->AddNotification(target, type);
        // Windows Init 0x0069d515: the PlaceBuilding command's name; its message reaches DoMessage (0x0069cd8b)
        if (cIGZCommandServer* server = native::GameCommandServer()) server->RegisterCommand(kPlaceBuilding, "PlaceBuilding", nullptr);
        int agents = 0;
        for (int interval : kAgentIntervals) agents += AddCitySimulatorAgent(target, interval, "cSC4BuildingDevelopmentSimulator", 2) ? 1 : 0;
        if (std::getenv("SC4_SIMDEBUG")) std::fprintf(stderr, "building development: %d agents registered\n", agents);
        if (cGZCheatCodeManager* cheats = CheatCodes())
            for (const auto& [id, text] : kCheats) {
                cheats->RegisterCheatCode(id, cRZString(text));
                cheats->AddNotification2(target, id);
            }
    }
    void UnregisterMessageTarget(cSC4BuildingDevelopmentSimulator* simulator) override {
        auto it = g_targets.find(simulator);
        if (it == g_targets.end()) return;
        if (SL::spMS2) for (std::uint32_t type : kMessages) SL::spMS2->RemoveNotification(it->second, type);
        if (cIGZCommandServer* server = native::GameCommandServer()) server->UnregisterCommand(kPlaceBuilding);   // Shutdown 0x0069a2e7
        RemoveCitySimulatorAgent(it->second);
        if (cGZCheatCodeManager* cheats = CheatCodes())
            for (const auto& [id, text] : kCheats) {
                cheats->RemoveNotification2(it->second, id);
                cheats->UnregisterCheatCode(id);
            }
        delete it->second;
        g_targets.erase(it);
    }
    IBuildingPlacementServices* PlacementServices() override { return &g_placement; }
    ITractDeveloperRef* TractDeveloper() override { return &g_tract; }
    std::uint32_t RandomBelow(std::uint32_t range) override { static cRZRandom random(platform::LaunchSeed(0x0c09c0b8u)); return range ? random.RandomUint32Uniform(range) : 0; }   // Windows 0x00a74b4b
    std::uint64_t BeginGrowSlice(std::uint32_t scale) override { return NowMicros() + 3000ull * scale; }   // cSC4DynamicLimitTimer: 3 ms (x k)
    // the hugegrowth mod's k, from this city's size; the simulator takes it at Init, as the city opens
    std::uint32_t GrowthScale() override {
        int x = 0, z = 0;
        return CityCellCounts(x, z) ? HugeGrowthScale(BuiltinModOn("hugegrowth"), x, z) : 1;
    }
    bool GrowSliceExpired(std::uint64_t slice) override { return NowMicros() >= slice; }
    cSC4SimGrid<std::uint8_t>* CreateByteGrid() override {
        auto* grid = new cSC4SimGrid<std::uint8_t>();
        grid->AddRef();
        grid->Init();
        return grid;
    }
    // The lot travels as the plain object of the message (NativeZoneDeveloperHost's PostLotMessage).
    bool MessageLot(cIGZUnknown* object, ChangedLot& out) override {
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return false;
        const auto* lot = static_cast<const cSC4Lot*>(raw);
        out.buildingType = lot->GetBuildingType(false);
        lot->GetBoundingRect(out.rect);
        const cSC4LotConfiguration* configuration = NativeLotConfiguration(lot->GetLotConfiguration());
        out.hasConfiguration = configuration != nullptr;
        out.growthStage = configuration ? configuration->GetGrowthStage() : 0;
        return true;
    }
    void PushAdvisorEvent(int advisor, std::uint32_t event) override {
        cSC4AdvisorSystem* system = cSC4AdvisorSystem::Instance();
        if (cISC4Advisor* target = system ? system->GetAdvisor(advisor) : nullptr) target->PushEvent(static_cast<int>(event), nullptr);
    }
    static std::uint64_t NowMicros() {
        return platform::ClockMicroseconds();
    }
    IConstructionResources* CreateConstructionResources() override { return new ConstructionResources(); }
    void DestroyConstructionResources(IConstructionResources* resources) override { delete resources; }
    bool CapacitiesWithoutSlider(const cGZPersistResourceKey& key, std::vector<std::uint32_t>& pairs) override {
        return BuiltinModAmount("realistic") > 0.0 && NativePairsWithoutMods(key, 0x27812834, pairs);
    }
    void ConstructionModShare(float& changed, float& whole) override { NativeConstructionModShare(changed, whole); }
    float DemandChannelSupply(std::uint32_t type) override {
        cSC4DemandSimulator* demand = CityComponent<cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
        cSC4Demand* channel = demand ? demand->GetDemand(type, 0) : nullptr;
        return channel ? channel->QuerySupplyValue() : 0.0f;
    }

private:
    std::multimap<cISCPropertyHolder*, cISCResExemplar*> held_;   // one entry per acquire: the same exemplar may be held twice
};

}  // namespace

namespace {
// The city's building development simulator: a plain class held in its serializable adapter (the plain view).
cSC4BuildingDevelopmentSimulator* CityBuildingDevelopment() {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::BuildingDevelopmentSimulator) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return nullptr;
    return static_cast<cSC4BuildingDevelopmentSimulator*>(raw);
}
}  // namespace

cSC4BuildingDevelopmentSimulator* NativeBuildingDevelopmentSimulator() { return CityBuildingDevelopment(); }
std::uint32_t NativeGrowthScale() {
    cSC4BuildingDevelopmentSimulator* bds = CityBuildingDevelopment();
    return bds ? bds->GrowthScale() : 1u;
}
// cSC4BuildingDevelopmentSimulator::AddNewFoundationOccupant for the lot developer's foundations (app/NativeLotConstruction.cpp).
bool NativeAddNewFoundationOccupant(std::uint32_t type, int usage, float position[3], float width, float depth, int rotation, float bottom) {
    cSC4BuildingDevelopmentSimulator* bds = CityBuildingDevelopment();
    return bds && bds->AddNewFoundationOccupant(type, usage, position, width, depth, rotation, bottom);
}

// The first of CityGrowthDeveloperHandles() whose subtype is `type`, without building the list: the traffic map rescan asks
// for a developer by type for every road cell.
void* CityGrowthDeveloperHandleOfType(std::uint32_t type) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    if (!simulator) return nullptr;
    for (const auto& [key, developer] : simulator->GetDevelopers())
        if (auto* ref = dynamic_cast<GrowthDeveloperRef*>(developer))
            if (GrowthDeveloperSubType(ref->Handle()) == type) return ref->Handle();
    return nullptr;
}

std::vector<void*> CityGrowthDeveloperHandles() {
    std::vector<void*> out;
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    if (!simulator) return out;
    for (const auto& [type, developer] : simulator->GetDevelopers())
        if (auto* ref = dynamic_cast<GrowthDeveloperRef*>(developer)) out.push_back(ref->Handle());   // every developer this host made
    return out;
}

// BDS vslot 0x1c AddNewBuildingOccupant(type, position, rotation): the inserted building (borrowed: the occupant manager holds it).
sc4::cISC4BuildingOccupant* NativeAddNewBuildingOccupant(std::uint32_t type, float position[3], int rotation) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    IPlacedBuilding* building = simulator ? simulator->AddNewBuildingOccupant(type, position, rotation) : nullptr;
    if (!building) return nullptr;
    auto* placed = static_cast<PlacedBuilding*>(building);
    sc4::cSC4BuildingOccupant* occupant = placed->occupant;
    delete placed;
    return occupant;
}

const sc4::BuildingProfile* NativeBuildingProfile(std::uint32_t buildingType) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    return simulator ? simulator->GetBuildingProfilePtr(buildingType) : nullptr;
}
float NativeMaxCapacity(int zoneType, std::uint32_t purpose, std::uint32_t wealth) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    return simulator ? simulator->GetMaxCapacity(zoneType, purpose, wealth) : 0.0f;
}
void NativeSpecialBuildings(std::list<cRZAutoRefCount<cISC4Occupant>>& out) {
    out.clear();
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    if (!simulator) return;
    for (cIGZUnknown* object : simulator->GetSpecialBuildings()) {
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_cISC4Occupant, &raw) || !raw) continue;
        auto* occupant = static_cast<cISC4Occupant*>(raw);
        out.emplace_back(occupant);   // the list's reference
        occupant->Release();          // the query's
    }
}
sc4::cSC4Demand* NativeDemandChannel(std::uint32_t type, std::uint32_t keyOffset) {
    cSC4DemandSimulator* demand = CityComponent<cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
    return demand ? demand->GetDemand(type, keyOffset) : nullptr;
}
bool NativeWorkersForMoreJobs() {
    const cSC4DemandSimulator* demand = CityComponent<cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
    const cSC4Demand* jobs = demand ? demand->CityDemand(0x2000) : nullptr;
    const cSC4Demand* workers = demand ? demand->CityDemand(0x2100) : nullptr;
    return !jobs || !workers || jobs->QueryDemandValue() < 1.1f * workers->QuerySupplyValue();
}
std::uint32_t NativeDeveloperType(std::uint32_t purpose, std::int32_t wealth) { return cSC4BuildingDevelopmentSimulator::GetDeveloperType_Static(purpose, wealth); }
std::uint32_t NativeDeveloperWealth(std::uint32_t developerType) { return cSC4BuildingDevelopmentSimulator::GetWealth_Static(developerType); }
void NativeBuildingCostReport(const char* match) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    if (!simulator) { std::printf("buildingcosts: no city\n"); return; }
    std::vector<std::uint32_t> types;
    simulator->GetAllBuildingTypes(types);
    std::sort(types.begin(), types.end());
    int withCost = 0;
    for (std::uint32_t type : types) {
        const BuildingProfile* profile = simulator->GetBuildingProfilePtr(type);
        if (!profile) continue;
        if (profile->maintenance != 0) ++withCost;
        const char* name = simulator->GetBuildingName(type).ToChar();
        if (match && *match && std::strstr(name, match))
            std::printf("buildingcosts: %08x \"%s\" cost %lld monthly %lld\n", type, name, static_cast<long long>(profile->cost),
                        static_cast<long long>(profile->maintenance));
    }
    std::printf("buildingcosts: %zu buildings, %d with a monthly cost\n", types.size(), withCost);
}
void NativeZoneCapacityReport() {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    if (!simulator) { std::printf("zonecapacity: no city\n"); return; }
    int filled = 0;
    for (int zone = 1; zone < 16; ++zone) {
        std::string line;
        for (std::uint32_t purpose = 1; purpose <= 8; ++purpose) for (std::uint32_t wealth = 0; wealth <= 3; ++wealth) {
            const float capacity = simulator->GetMaxCapacity(zone, purpose, wealth);
            if (capacity == 0.0f) continue;
            ++filled;
            char item[48];
            std::snprintf(item, sizeof item, " p%u/w%u=%.0f", purpose, wealth, capacity);
            line += item;
        }
        if (!line.empty()) std::printf("zonecapacity: zone %d:%s\n", zone, line.c_str());
    }
    std::printf("zonecapacity: %d entries\n", filled);
}
void NativeAllBuildingTypes(std::vector<std::uint32_t>& out) {
    out.clear();
    if (cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment()) simulator->GetAllBuildingTypes(out);
}
bool NativeBuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    return simulator && simulator->GetBuildingKeyFromType(type, key);
}
std::int32_t NativeDayOfLastSuccessfulBuild(std::uint32_t developerType) {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    return simulator ? simulator->GetDayOfLastSuccessfulBuild(static_cast<std::int32_t>(developerType)) : 0;
}
bool NativeCheatDebugGrowth() {
    cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
    return simulator && simulator->CheatDebugGrowth();
}
void NativeEnsureBuildingCatalogue() { cSC4BuildingDevelopmentSimulator::StaticInit(); }
const char* NativeBuildingExemplarName(std::uint32_t type) {
    auto* s = CityBuildingDevelopment();
    return s ? s->GetExemplarName(type).ToChar() : "";
}
bool NativeIsBuildingType(std::uint32_t id) { auto* s = CityBuildingDevelopment(); return s && s->IsBuildingTypeValid(id); }
bool NativeIsBuildingFamily(std::uint32_t id) { auto* s = CityBuildingDevelopment(); return s && s->IsBuildingFamilyTypeValid(id); }
void NativeBuildingsInFamily(std::uint32_t family, std::vector<std::uint32_t>& out) {
    out.clear();
    if (auto* s = CityBuildingDevelopment()) s->GetBuildingTypesByFamily(out, family);
}
std::uint16_t NativeFreeConstructionResources() { auto* s = CityBuildingDevelopment(); return s ? s->GetFreeConstructionResources() : 0; }
bool NativeClaimConstructionResources(std::uint16_t amount) { auto* s = CityBuildingDevelopment(); return s && s->ClaimConstructionResources(amount); }
void NativeReleaseConstructionResources(std::uint16_t amount) { if (auto* s = CityBuildingDevelopment()) s->ReleaseConstructionResources(amount); }
void NativeAddConstructionModShare() { if (auto* s = CityBuildingDevelopment()) s->AddConstructionModShare(); }
bool NativeBuildingCheat(int which) {
    auto* s = CityBuildingDevelopment();
    if (!s) return false;
    return which == 0 ? s->CheatIgnorePlumbing() : which == 1 ? s->CheatIgnorePower() : s->CheatIgnoreCaps();
}
bool NativeIsBuildingInFamily(std::uint32_t type, std::uint32_t family) { auto* s = CityBuildingDevelopment(); return s && s->IsBuildingInFamily(type, family); }
bool NativeRetainingWallExists(std::uint32_t id) {
    cGZPersistResourceKey key;
    auto* s = CityBuildingDevelopment();
    return s && s->GetLotRetainingWallKeyFromType(id, key);
}
bool NativeBuildingFitsInZone(std::uint32_t buildingPurpose, std::uint32_t zoneType) {
    return cSC4BuildingDevelopmentSimulator::BuildingFitsInZone(buildingPurpose, zoneType);
}

namespace {
// cSC4BuildingOccupant's per-type answers (the building development simulator's vslots 0x128 / 0x130 / 0x138): exemplar name,
// building name and profile (purpose, wealth, capacities, ...). Without it every building's profile was empty: no taxes, no
// purpose for the systems that read one.
class BuildingTypeHost final : public sc4::IBuildingDevelopmentHost {
public:
    const cRZString& ExemplarName(std::uint32_t type) override {
        cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
        return simulator ? simulator->GetExemplarName(type) : empty_;
    }
    const cRZString& BuildingName(std::uint32_t type) override {
        cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
        return simulator ? simulator->GetBuildingName(type) : empty_;
    }
    const sc4::BuildingProfile& Profile(std::uint32_t type) override {
        cSC4BuildingDevelopmentSimulator* simulator = CityBuildingDevelopment();
        const sc4::BuildingProfile* profile = simulator ? simulator->GetBuildingProfilePtr(type) : nullptr;
        return profile ? *profile : emptyProfile_;
    }
private:
    cRZString empty_;
    sc4::BuildingProfile emptyProfile_;
};
}  // namespace

void InstallTerrainChangedHost();   // app/NativeTerrainChangedLots.cpp

void InstallBuildingDevelopmentHost() {
    static BuildingDevelopmentHost host;
    sc4::SetBuildingDevelopmentSimHost(&host);
    InstallTerrainChangedHost();
    static BuildingTypeHost types;
    sc4::SetBuildingDevelopment(&types);
    // cSC4BuildingOccupant::GetName's localized fallback (the exemplar's user-visible name key)
    sc4::SetExemplarStringLoader([](cRZString& out, sc4::cISCPropertyHolder* holder, std::uint32_t property) {
        return LoadExemplarString(out, holder, property);
    });
}

float NativeStagePopulationMultiplier(int difficulty) {
    sc4::cSC4BuildingDevelopmentSimulator* bds = NativeBuildingDevelopmentSimulator();
    if (!bds || difficulty < 0 || difficulty >= bds->StagePopulationMultiplierCount()) return 1.0f;
    return bds->GetStagePopulationMultiplier(difficulty);
}

}  // namespace native
