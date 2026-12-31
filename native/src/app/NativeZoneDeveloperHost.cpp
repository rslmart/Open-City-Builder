// IZoneDeveloperHost on the native application (was the generated neutral stub, so cSC4ZoneDeveloper::Init failed on its
// first service and every zone placement ran the dezone branch: no lot was ever made). The services are the loaded city's
// components: the zone manager, the terrain, the occupant manager, the lot developer, the city's cell grid. The lot developer's
// base-texture services (ILotBaseTextureServices) are installed here too, so a new empty lot draws the game's zone texture.
//
// The lots get a native ILotHost here as well (zone type, date, altitude). Still neutral (each a to-do): the building development simulator (GROWTH-1: no growth developers, so DetermineLotSize falls
// back to 2x2 lots and no building is ever proposed), the lot configuration manager queries, and the terrain view's highlight textures (the drag preview stays the native
// overlay's).
#include "sc4/NamSettings.h"
#include "platform/SimClock.h"
#include "sc4/WinSmallViews.h"
#include "sc4/DemandSimulator.h"
#include "app/NativeCheats.h"
#include "app/NativeCity.h"
#include "app/NativeSimHosts.h"
#include "app/NativeTraffic.h"
#include "sc4/TrafficSimulator.h"
#include "app/NativeZoneDeveloperHost.h"
#include "app/NativeDemolition.h"
#include "sc4/Demolition.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <cstdlib>

#include "app/NativeBuildingDevelopment.h"
#include "app/NativeGrowthDevelopers.h"
#include "app/NativeLotConstruction.h"
#include "app/NativeLotSerial.h"
#include "app/NativeModelMaker.h"
#include "app/NativeMods.h"
#include "app/NativeZoneOverlay.h"
#include "platform/Unwired.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZRandom.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/LotDeveloper.h"
#include "sc4/ModelMaker.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/NetworkTool.h"
#include <map>
#include <memory>
#include <unordered_set>
#include <vector>
#include "sc4/CommonIIDs.h"
#include "sc4/DBSegment.h"
#include "sc4/GrowthDeveloper.h"
#include "sc4/LotConfigurationManager.h"
#include "sc4/Simulator.h"
#include "sc4/Lot.h"
#include "sc4/OccupantManager.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4ZoneManager.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"
#include "sc4/Exemplar.h"
#include "gz/cGZPersistResourceManager.h"
#include "sc4/SurfaceWater.h"
#include "sc4/PropOccupant.h"
#include "sc4/PropOccupantInterface.h"
#include "sc4/TrafficNetworkMap.h"
#include "sc4/LotConfiguration.h"

namespace native {
extern sc4::cSTETerrainView3D* g_terrainView;   // app/NativeTerrainView.cpp
int NativeViewZoom();   // NativeAutomataManagerHost.cpp
std::uint8_t NativeLandValueAt(int x, int z);   // NativeGrowthMaps.cpp (LandValueSimulator.h clashes with this file's headers)
namespace {
using namespace sc4;

// The current city: SL::spCity, as the original asks (a pointer kept from an earlier city outlives it).
sc4::cSC4City* CurrentCity() { return static_cast<sc4::cSC4City*>(SL::spCity); }   // the game's only cISC4City class

// SL::spLotConfigurationManager: the city's lot configuration manager (a plain object), or null.
cSC4LotConfigurationManager* ZoneLotConfigurations() {
    cSC4City* city = CurrentCity();
    cIGZUnknown* object = city ? city->GetComponent(CityComponent::LotConfigurationManager) : nullptr;
    void* raw = nullptr;
    return object && object->QueryInterface(kGZIID_PlainObject, &raw) ? static_cast<cSC4LotConfigurationManager*>(raw) : nullptr;
}

template <class T> T* Component(CityComponent c, std::uint32_t clsid) {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}
cSC4ZoneManager* Zones() { return Component<cSC4ZoneManager>(CityComponent::ZoneManager, kZoneManagerClassId); }
cSC4ZoneDeveloper* Developer() { return Component<cSC4ZoneDeveloper>(CityComponent::ZoneDeveloper, cSC4ZoneDeveloper::kZoneDeveloperClassId); }
cSC4LotDeveloper* LotDeveloper() { return Component<cSC4LotDeveloper>(CityComponent::LotDeveloper, kGZCLSID_cSC4LotDeveloper); }
cSTETerrain* Terrain() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(CityComponent::Terrain) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* terrain = static_cast<cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
    static_cast<cIGZSerializable*>(raw)->Release();
    return terrain;
}
cISC4OccupantManager* Occupants() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(CityComponent::OccupantManager) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
    auto* manager = static_cast<cISC4OccupantManager*>(raw);
    manager->Release();
    return manager;
}
bool CellIsWater(int x, int z) {
    cSTETerrain* t = Terrain();
    return t && t->IsWaterVertex(x, z) && t->IsWaterVertex(x + 1, z) && t->IsWaterVertex(x, z + 1) && t->IsWaterVertex(x + 1, z + 1);
}

// The services the zone developer AddRefs and Releases: the city keeps them alive, so the counts are not modelled.
struct CityApi final : IZoneDeveloperCityApi {
    int CellCountX() override { return CurrentCity() ? CurrentCity()->CellCountX() : 0; }
    int CellCountZ() override { return CurrentCity() ? CurrentCity()->CellCountZ() : 0; }
    void PositionToCell(float x, float z, int& cellX, int& cellZ) override { if (CurrentCity()) CurrentCity()->PositionToCell(x, z, cellX, cellZ); }
    bool LocationIsInBounds(float x, float z) override { return CurrentCity() && CurrentCity()->LocationIsInBounds(x, z); }
} g_cityApi;

struct TerrainApi final : IZoneDeveloperTerrainApi {
    bool IsCellWater(int x, int z) override { return CellIsWater(x, z); }
    float Altitude(float x, float z) override { cSTETerrain* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    // terrain vslot 0x70: the altitude at the cell's centre
    float CellAltitude(int x, int z) override { return Altitude((static_cast<float>(x) + 0.5f) * 16.0f, (static_cast<float>(z) + 0.5f) * 16.0f); }
    bool CellHasWater(int x, int z) override {
        cSTETerrain* t = Terrain();
        return t && x >= 0 && z >= 0 && t->CellHasWater(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z));
    }
    bool CellHasLand(int x, int z) override {
        cSTETerrain* t = Terrain();
        return t && x >= 0 && z >= 0 && t->CellHasLand(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z));
    }
    bool IsNavigable(int x, int z) override {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(CityComponent::SurfaceWater) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_cISTESurfaceWater, &raw) || !raw) return false;
        auto* water = static_cast<cSTESurfaceWater*>(static_cast<cIGZSerializable*>(raw));
        static_cast<cIGZSerializable*>(raw)->Release();
        return water->IsNavigable(x, z, 0, nullptr);
    }
    bool CellIsInBounds(int x, int z) override { return CurrentCity() && CurrentCity()->CellIsInBounds(x, z); }
} g_terrainApi;

struct ZoneManagerApi final : IZoneDeveloperZoneManagerApi {
    int ZoneTypeAt(int x, int z) override { cSC4ZoneManager* m = Zones(); return m ? m->GetZoneType(x, z) : 0; }
    bool IsZoneTypeValid(int zoneType) override { return cSC4ZoneManager::IsRCIZone(zoneType); }   // vslot 0x68 IsRCIZone
    std::uint32_t ZoneDragColor(int zoneType) override { cSC4ZoneManager* m = Zones(); return m ? m->GetZoneDragColor(zoneType) : 0; }
    void PlaceZone(const SC4CellRegion<int>& region, int zoneType, bool a2, bool a3, bool a4, bool a5, bool a6) override {
        cSC4ZoneManager* m = Zones();
        if (!m) return;
        SC4CellRegion<int> copy = region;
        m->PlaceZone(copy, zoneType, a2, a3, a4, a5, a6, nullptr, nullptr, nullptr);
    }
} g_zoneApi;

struct OccupantApi final : IZoneDeveloperOccupantManagerApi {
    // vslot 0x140 GetOccupantsByStandardCityCells over the one cell; every entry carries a reference
    void ListOccupants(std::vector<cISC4Occupant*>& out, int x, int z, std::uint32_t typeId, int maxCount) override {
        cISC4OccupantManager* m = Occupants();
        if (!m) return;
        OccupantList list;
        const int cell[2] = {x, z};
        if (!m->GetOccupantsByStandardCityCells(list, cell, cell, typeId, static_cast<std::uint32_t>(maxCount))) return;
        out.insert(out.end(), list.begin(), list.end());
    }
    void RemoveOccupant(cISC4Occupant* occupant, bool shutdown, std::uint32_t data) override {   // vslot 0xa8
        if (cISC4OccupantManager* m = Occupants()) m->RemoveOccupant(occupant, shutdown, data);
    }
    IZoneDeveloperNetworkOccupant* NetworkView(cISC4Occupant* occupant) override {
        auto* network = dynamic_cast<cSC4NetworkOccupant*>(occupant);
        if (!network) return nullptr;
        view_.network = network;   // used before the next lookup only, like the original's released QI pointer
        return &view_;
    }
    struct View final : IZoneDeveloperNetworkOccupant {
        cSC4NetworkOccupant* network = nullptr;
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        bool HasNetworkFlag(std::uint32_t flags) const override { return network->HasNetworkFlag(flags); }
        bool HasAnyNetworkFlag(std::uint32_t flags) const override { return network->HasAnyNetworkFlag(flags); }
        std::uint32_t GetNetworkFlag() override { return network->GetNetworkFlag(); }
        bool IsImmovable() const override { return network->IsImmovable(); }
        bool IsOfType(std::uint32_t type) const override { return network->IsOfType(type); }
        std::uint32_t GetEdgeTypesFlag(std::uint32_t type) override { return network->GetEdgeTypesFlag(static_cast<std::uint8_t>(type)); }
        bool ConnectsToNeighbor(int edge, std::uint32_t type) const override { return network->ConnectsToNeighbor(edge, static_cast<std::uint8_t>(type)); }
    } view_;
} g_occupantApi;

// SL::spLotDeveloper as the zone developer calls it.
struct LotDeveloperApi final : IZoneDeveloperLotDeveloperApi {
    void RemoveBuildingZotProp(cSC4Lot* lot) override {
        if (cSC4LotDeveloper* d = LotDeveloper(); d && lot) d->RemoveBuildingZotProp(*lot, 0);
    }
    void ConstructDefaultLot(cSC4Lot* lot, cSC4LotConfiguration* configuration, std::uint32_t type, bool construct) override {
        if (cSC4LotDeveloper* d = LotDeveloper()) d->ConstructDefaultLot(lot, configuration, type, construct);
    }
    void SetEmptyLotBaseTexture(cSC4Lot* lot) override { if (cSC4LotDeveloper* d = LotDeveloper()) d->SetEmptyLotBaseTexture(lot); }
    float GetAreaSlope(const SC4Rect<int>& rect, bool withWater) override {
        cSC4LotDeveloper* d = LotDeveloper();
        return d ? d->GetAreaSlope(LotCellRect{rect.x0, rect.z0, rect.x1, rect.z1}, withWater) : 0.0f;
    }
    bool GetForceEmptyLotBaseTextures() override { cSC4LotDeveloper* d = LotDeveloper(); return d && d->GetForceEmptyLotBaseTextures(); }
    bool GetLotBaseTextureOccupant(cSC4Lot* lot, cISC4Occupant*& out) override {
        out = nullptr;
        cSC4LotDeveloper* d = LotDeveloper();
        cISC4LotBaseTextureOccupant* texture = nullptr;
        if (!d || !d->GetLotBaseTextureOccupant(lot, texture, false) || !texture) return false;
        out = texture->AsOccupant();
        out->AddRef();
        texture->Release();
        return true;
    }
    void ReleaseLotUnit(cSC4Lot* lot) override { if (cSC4LotDeveloper* developer = LotDeveloper()) developer->RemoveLotFromItsBusinessUnit(lot); }
    void AttemptAreaLevelling(const SC4Rect<int>& rect, float altitude, bool a3, bool a4, float a5, cSC4Lot* lot) override {
        if (cSC4LotDeveloper* d = LotDeveloper()) d->AttemptAreaLevelling(LotCellRect{rect.x0, rect.z0, rect.x1, rect.z1}, altitude, a3, a4, a5, lot);
    }
} g_lotDeveloperApi;

// SL::spBuildingDevelopmentSim as DetermineLotSize reads it: the growth developers (their purpose, wealth, growth list,
// desirability map and demand) and the building catalogue. Its vslot 0x120 is the lot developer.
struct GridView final : IZoneDeveloperGridApi {
    cSC4SimGrid<std::int16_t>* grid = nullptr;
    int TractSize() const override { return grid ? grid->GetTractSize() : 0; }
    std::int16_t TractValue(int x, int z) const override { return grid ? grid->GetTractValue(x, z) : 0; }
};
struct DemandView final : IZoneDeveloperDemandApi {
    sc4::IGrowthDemandApi* demand = nullptr;
    float ActiveDemandValue() const override { return demand ? demand->GetActiveValue() : 0.0f; }
};
class GrowthView final : public IZoneDeveloperGrowthApi {
public:
    explicit GrowthView(sc4::cSC4GrowthDeveloper* d) : d_(d) {}
    int Purpose() const override { return d_->GetPurpose(); }
    int Wealth() const override { return d_->GetWealth(); }
    bool GrowthAndDeclineListsAreValid() const override { return d_->GrowthAndDeclineListsAreValid(); }
    const std::vector<ZoneDeveloperGrowthItem>& GrowthList() const override {
        list_.clear();
        for (const sc4::GrowthItem& item : d_->GetGrowthList()) list_.push_back({item.x, item.z, item.style});
        return list_;
    }
    IZoneDeveloperGridApi* DesirabilityMap() const override { grid_.grid = d_->GetDesirabilityMap(); return grid_.grid ? &grid_ : nullptr; }
    IZoneDeveloperDemandApi* SourceDemand() const override { demand_.demand = d_->GetSourceDemand(); return demand_.demand ? &demand_ : nullptr; }
    std::int32_t EstimateDesirability(int x, int z) const override { return d_->EstimateDesirability(x, z); }
private:
    sc4::cSC4GrowthDeveloper* d_;
    mutable std::vector<ZoneDeveloperGrowthItem> list_;
    mutable GridView grid_;
    mutable DemandView demand_;
};
struct BuildingDevelopmentApi final : IZoneDeveloperBuildingDevelopmentApi {
    IZoneDeveloperGrowthApi* GetGrowthDeveloper(std::uint32_t type) override {
        sc4::cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(type);
        if (!developer) return nullptr;
        auto it = views_.find(developer);
        if (it == views_.end()) it = views_.emplace(developer, std::make_unique<GrowthView>(developer)).first;
        return it->second.get();
    }
    void GetAllBuildingTypes(std::vector<std::uint32_t>& out) override { NativeAllBuildingTypes(out); }
    IZoneDeveloperLotDeveloperApi* GetLotDeveloper() override { return &g_lotDeveloperApi; }
    void GetBuildingTypesByFamily(std::unordered_set<std::uint32_t>& out, std::uint32_t family) override {
        std::vector<std::uint32_t> types;
        NativeBuildingsInFamily(family, types);
        out.insert(types.begin(), types.end());
    }
    const BuildingProfile& GetBuildingProfile(std::uint32_t type) override {
        static const BuildingProfile none{};
        const BuildingProfile* profile = NativeBuildingProfile(type);
        return profile ? *profile : none;
    }
    std::map<sc4::cSC4GrowthDeveloper*, std::unique_ptr<GrowthView>> views_;
} g_buildingDevelopmentApi;

struct PlainService final : IZoneDeveloperService {} g_renderer, g_trafficSim;   // only AddRef / Release reach these

// The terrain view's highlight textures, as in the GOG Windows build (UpdateHighlightTextures 0x0072db60 -> terrain view
// 0x007526e0 -> cSTESelectedTerrainArea, sc4/TerrainSelection.cpp): each parcel cell gets the FSH {type, group, highlight
// scale + the boundary rule's texture} turned by the rule's shape, flipped by its flag, in the zone colour, combine mode
// `layer` (3), without clearing; ClearHighlight clears the selection.
struct TerrainViewApi final : IZoneDeveloperTerrainViewApi {
    void ClearHighlight() override {
        if (g_terrainView) g_terrainView->ClearCurrentSelections();
    }
    void PlaceHighlightTexture(const sc4::SC4Point<int>& cell, const ZoneHighlightTexture& texture, std::uint8_t shape, bool flag,
                               std::uint32_t zoneColor, int layer) override {
        if (!g_terrainView) return;
        const sc4::SelectionTextureKey key{texture.type, texture.group, static_cast<std::uint32_t>(texture.texture)};
        g_terrainView->MarkSelected({cell.x, cell.z}, key, shape, flag, zoneColor, layer, false);
    }
} g_terrainViewApi;

// One of the zone developer's network tools (the original's SL::spNetworkManager vslot 0x28(type, 1)): a
// cSC4NetworkTool of that type, which draws the auto-streets of a zone drag and its connection fix-ups.
class ZoneNetworkTool final : public IZoneDeveloperNetworkApi {
public:
    explicit ZoneNetworkTool(std::uint32_t type) : tool_(new sc4::cSC4NetworkTool(type)) { tool_->AddRef(); }
    ~ZoneNetworkTool() override { tool_->Release(); }
    void AddRef() override { ++refs_; }
    void Release() override { if (--refs_ == 0) delete this; }
    void Init() override { tool_->Init(); }
    void Shutdown() override { tool_->Shutdown(); }
    bool GetCellFlags(int x, int z, std::uint32_t flag, std::uint32_t& out) override { return tool_->OccupantExists(x, z, flag, out); }
    void ClearHighlight() override { tool_->Reset(); }
    bool PlaceNetworkOccupants(int x0, int z0, int x1, int z1, std::uint32_t flags, bool nullToolArgument, bool place, int type) override {
        const bool ok = tool_->PlaceNetworkOccupants(x0, z0, x1, z1, flags, nullToolArgument ? nullptr : tool_, place, type);
        static const bool trace = std::getenv("SC4_ZONEDEBUG") != nullptr;   // the zone developer's streets, call by call
        if (trace) std::fprintf(stderr, "zonedev street: %d,%d..%d,%d flags %#x place %d type %d -> %s\n", x0, z0, x1, z1, flags, place ? 1 : 0, type, ok ? "placed" : "FAILED");
        return ok;
    }

private:
    sc4::cSC4NetworkTool* tool_;
    int refs_ = 0;
};

struct ZoneDeveloperHost final : IZoneDeveloperHost {
    void LotPlaceChanged(int x0, int z0, int x1, int z1) override {
        auto* traffic = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator, kGZCLSID_cSC4TrafficSimulator);
        if (traffic) traffic->InsideRingChanged(x0, z0, x1, z1);
    }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    // the draw context's zoom (SL::spRenderer vslot 0x28 -> +0x14, i386 0x000e100c); message 0xa6b79602 replaces it with void2's zoom
    int RendererHighlightScale() override { return NativeViewZoom(); }
    IZoneDeveloperService* Renderer() override { return &g_renderer; }
    IZoneDeveloperLotDeveloperApi* LotDeveloper() override { return &g_lotDeveloperApi; }
    IZoneDeveloperBuildingDevelopmentApi* BuildingDevelopment() override { return &g_buildingDevelopmentApi; }
    IZoneDeveloperCityApi* City() override { return &g_cityApi; }
    IZoneDeveloperOccupantManagerApi* OccupantManager() override { return &g_occupantApi; }
    IZoneDeveloperTerrainApi* Terrain() override { return &g_terrainApi; }
    IZoneDeveloperTerrainViewApi* TerrainView() override { return &g_terrainViewApi; }
    IZoneDeveloperService* TrafficSim() override { return &g_trafficSim; }
    IZoneDeveloperZoneManagerApi* ZoneManager() override { return &g_zoneApi; }
    IZoneDeveloperNetworkApi* NetworkSubnet(int which) override {                 // 0 road, 1 street, 2 dirt road
        static constexpr std::uint32_t kTypes[3] = {0, 3, 0xb};
        return which >= 0 && which < 3 ? new ZoneNetworkTool(kTypes[which]) : nullptr;
    }
    IZoneDeveloperSafeListApi* SafeListIterator() override { return nullptr; }     // the developer keeps its own lot list
    void LotConfigurationsByFilter(std::vector<cSC4LotConfiguration*>& out, IZoneDeveloperLotFilter* filter) override {   // manager vslot 0x48
        struct Bridge final : sc4::cISC4LotConfigurationFilter {
            IZoneDeveloperLotFilter* filter = nullptr;
            bool Matches(cSC4LotConfiguration* configuration) override { return filter->IsLotConfigurationIncluded(configuration); }
        } bridge;
        bridge.filter = filter;
        if (filter) NativeLotConfigurationsByFilter(out, &bridge);
    }
    // SL::spLotConfigurationManager vslot 0xa0 GetLotConfigurationMap (the plop-all cheat; the port's map has its own order).
    void AllLotConfigurations(std::vector<cSC4LotConfiguration*>& out) override {
        out.clear();
        for (const auto& entry : cSC4LotConfigurationManager::GetLotConfigurationMap())
            if (entry.second) out.push_back(entry.second);
    }
    // vslot 0xb0 CreateGenericLotConfiguration(out, buildingType).
    void LotConfigurationForBuildingType(cSC4LotConfiguration*& out, std::uint32_t buildingType) override {
        out = nullptr;
        if (cSC4LotConfigurationManager* manager = ZoneLotConfigurations()) manager->CreateGenericLotConfiguration(out, buildingType);
    }
    // cISC4LotConfiguration vslot 0x78 IsCompatibleWithZoneType: the configuration the lot names, by its id.
    bool LotConfigurationCompatibleWithZone(cISC4LotConfigurationRef* configuration, int zoneType) override {
        if (!configuration) return false;
        const auto& map = cSC4LotConfigurationManager::GetLotConfigurationMap();
        const auto it = map.find(configuration->GetID());
        return it != map.end() && it->second && it->second->IsCompatibleWithZoneType(zoneType);
    }
    // OnDezone's orphan rail: SL::spDemolition vslot 0x18 DemolishRegion(true, region, privilege, flags, false, ...).
    void DemolishRegion(const SC4CellRegion<int>& region, int privilege, std::uint32_t flags) override {
        sc4::DemolitionRegion cells;
        cells.bounds = sc4::DemolitionCellRect{region.bounds.x0, region.bounds.z0, region.bounds.x1, region.bounds.z1};
        const int w = region.bounds.x1 - region.bounds.x0 + 1, h = region.bounds.z1 - region.bounds.z0 + 1;
        if (w <= 0 || h <= 0) return;
        cells.mask.assign(static_cast<std::size_t>(w), std::vector<bool>(static_cast<std::size_t>(h), false));
        for (int dx = 0; dx < w; ++dx)
            for (int dz = 0; dz < h; ++dz) cells.mask[dx][dz] = region.Test(region.bounds.x0 + dx, region.bounds.z0 + dz);
        native::DemolishRegion(true, cells, privilege, flags, false, nullptr);
    }
    bool CheatCodesEnabled() override { return native::GameCheatCodeManager() && native::GameDebugMode(); }
    void RegisterCheatCode(const char* text, std::uint32_t id, cIGZMessageTarget2* target) override {
        native::RegisterGameCheat(id, text);
        native::AddGameCheatListener(target, id);
    }
    void UnregisterCheatCode(std::uint32_t id) override { native::UnregisterGameCheat(id); }
    std::uint32_t RandomBelow(std::uint32_t range) override {
        static cRZRandom random(platform::LaunchSeed(0x8c09c68au));   // Windows 0x00a74f0b
        return range ? random.RandomUint32Uniform(range) : 0;
    }
    void GameDelay(int milliseconds, bool timed) override { SC4GameDelay(milliseconds, timed); }
    void WriteLot(cIGZOStream& stream, cSC4Lot* lot) override { SC4WriteGZSerializable(stream, LotSerializable(lot)); }
    cSC4Lot* ReadLot(cIGZIStream&) override { return nullptr; }   // the load path reads lots through the serializable factory
    void LotRead(cSC4Lot* lot, cIGZUnknown* serializable) override { RememberLotSerializable(lot, serializable); }
} g_host;

// The lot developer's base-texture services.
struct BaseTextureServices final : ILotBaseTextureServices {
    cSC4Lot* LotAtCell(int x, int z) override { cSC4ZoneDeveloper* d = Developer(); return d ? d->GetLot(x, z, false) : nullptr; }
    cISC4OccupantManager* OccupantManager() override { return Occupants(); }
    std::uint32_t ZoneDragColor(int zoneType) override { cSC4ZoneManager* m = Zones(); return m ? m->GetZoneDragColor(zoneType) : 0; }
    std::uint8_t ZoneDisplayAlpha() override { cSC4ZoneManager* m = Zones(); return m ? m->GetZoneDisplayAlpha() : 0xff; }
    int CityCellsX() override { return CurrentCity() ? CurrentCity()->CellCountX() : 0; }
    int CityCellsZ() override { return CurrentCity() ? CurrentCity()->CellCountZ() : 0; }
    cISC4LotBaseTextureOccupant* CreateBaseTextureOccupant() override {
        auto* occupant = new cSC4LotBaseTextureOccupant();
        occupant->AddRef();
        return occupant;
    }
} g_baseTextures;

// ILotHost: the lot's zone type, date, altitude and random come from the city's components. Everything about buildings,
// business units, traffic and power is still the neutral answer of the generated stub (GROWTH-1: the building development
// simulator, the residential / commercial simulators and the traffic simulator are not wired natively).
// The building's property holder (cSC4Lot::GetBuilding -> cISC4Occupant -> AsPropertyHolder), borrowed.
sc4::cISCPropertyHolder* BuildingProperties(const cSC4Lot& lot) {
    cIGZUnknown* building = const_cast<cSC4Lot&>(lot).GetBuilding();
    void* raw = nullptr;
    if (!building || !building->QueryInterface(kGZIID_cISC4Occupant, &raw) || !raw) return nullptr;
    auto* occupant = static_cast<cISC4Occupant*>(raw);
    sc4::cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    occupant->Release();
    return holder;
}

struct LotHost final : ILotHost {
    std::uint8_t ZoneTypeAt(int x, int z) override { cSC4ZoneManager* m = Zones(); return m ? static_cast<std::uint8_t>(m->GetZoneType(x, z)) : 0; }
    std::int32_t SimulatorDay() override { cSC4Simulator* sim = Component<cSC4Simulator>(CityComponent::Simulator, kGZCLSID_cSC4Simulator); return sim ? static_cast<std::int32_t>(sim->GetSimDateNumber()) : 0; }
    float TerrainAltitude(float x, float z) override { cSTETerrain* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    const LotBuildingProfile* BuildingProfile(std::uint32_t buildingType) override { return NativeBuildingProfile(buildingType); }   // BDS vslot 0x138
    // SL::spBuildingDevelopmentSim GetLotDeveloper -> GetLotSlope(lot, false) (cSC4Lot::SetAltitude / UpdateSlope, i386 0x0011dd90)
    float SlopeOf(const cSC4Lot& lot) override { cSC4LotDeveloper* d = LotDeveloper(); return d ? d->GetLotSlope(lot, false) : 0.0f; }
    std::uint32_t DeveloperType(std::uint32_t purpose, std::int32_t wealth) override { return NativeDeveloperType(purpose, wealth); }   // BDS vslot 0xf0
    // a built lot leaving state 2 gives its building's capacity back (SetState, i386 0x001210a8: BDS vslot 0xcc)
    void OnDeveloperLotAbandoned(std::uint16_t capacity) override { NativeReleaseConstructionResources(capacity); }
    // SL::spLandValueSim vslot 0x18 GetLandValue (cSC4Lot::GetLandValue, i386 0x0011dcba)
    std::uint8_t LandValueAt(int x, int z) override {
        return NativeLandValueAt(x, z);
    }
    std::uint32_t RandomPercent() override { static cRZRandom random(platform::LaunchSeed(0x0c09c461u)); return random.RandomUint32Uniform(100); }   // Windows 0x00a74deb
    cISC4LotConfigurationRef* LotConfigurationById(std::uint32_t id) override { return NativeLotConfigurationRef(id); }
    // The state change (0xe8bda2e7) and the condition change (0xe99b3d4d) go to SL::spMS2's subscribers (the lot developer turns a
    // built lot's base texture, the growth developers add the lot's capacity to their maps; data1/2 old/new value, data3 building
    // type, data4 wealth, the lot as the message object). The lot travels as a copy.
    void PostLotMessage(std::uint32_t message, const cSC4Lot& snapshot, std::uint32_t oldValue, std::uint32_t newValue, std::uint32_t buildingType,
                        std::int32_t wealth) override {
        if (message != sc4::kMessageLotStateChanged && message != sc4::kMessageLotConditionChanged) return;
        if (!SL::spMS2) return;
        // Reference counted and on the heap: a message sent while the server is dispatching may be delivered later.
        struct LotObject final : cIGZUnknown {   // the plain lot behind the message's object slot (a copy it owns)
            explicit LotObject(const cSC4Lot& lot) : lot_(new cSC4Lot(lot)) { lot_->AddRef(); }
            ~LotObject() { lot_->Release(); }
            bool QueryInterface(std::uint32_t iid, void** out) override {
                if (iid != kGZIID_PlainObject || !out) return false;
                *out = lot_;   // borrowed, like every plain view
                return true;
            }
            std::uint32_t AddRef() override { return ++refs_; }
            std::uint32_t Release() override {
                if (refs_ < 2) { delete this; return 0; }
                return --refs_;
            }
            cSC4Lot* lot_;
            std::uint32_t refs_ = 0;
        };
        auto* object = new LotObject(snapshot);
        object->AddRef();
        auto* m = new cRZMessage2Standard();
        m->AddRef();
        m->SetType(message);
        m->SetData1(oldValue);
        m->SetData2(newValue);
        m->SetData3(buildingType);
        m->SetData4(static_cast<std::uint32_t>(wealth));
        m->SetIGZUnknown(object);
        // Posted, as cSC4Lot::SetState / SetCondition do (i386 0x001210a8: spMS2 vslot 0x10, MessagePost): sent at once, the
        // tutorial's lot task finished inside the demolish tool's mouse-up and removed the tool under it. The street styles need
        // it too: ClearLot, ExplodeLot and ReoccupyBuilding change the lot's building or wealth after SetState, and the network
        // lot manager reads the city's lot, not this copy, when the message arrives.
        SL::spMS2->MessagePost(m, false);
        m->Release();
        object->Release();
    }
    // cSC4Lot::SetFlags (Windows 0x006bf220): the terrain view levels the cell at the lot's altitude, or stops levelling it.
    void SetLotHighlight(int x, int z, bool on, float altitude) override {
        if (cSC4ModelMaker* maker = CityModelMaker()) maker->LotCellLocked(x, z);
        if (!g_terrainView) return;
        if (on) g_terrainView->LevelCell(x, z, altitude);
        else g_terrainView->RemoveCellLevelling(x, z);
    }
    // The lot's destination capacity (property 0x8a0b4100 through the traffic simulator's slots 19 / 20).
    std::int32_t TrafficJobs(const cSC4Lot& lot, int kind) override {
        return static_cast<std::int32_t>(cSC4TrafficSimulator::GetMaxTripCapacity(&const_cast<cSC4Lot&>(lot).Properties(), std::uint32_t(kind)));
    }
    void SetTrafficJobs(const cSC4Lot& lot, int kind, std::int32_t jobs) override {
        cSC4TrafficSimulator::SetMaxTripCapacity(&const_cast<cSC4Lot&>(lot).Properties(), std::uint32_t(kind), std::uint32_t(jobs));
    }
    bool FailedFirst() override { return (NativeSpareRules() & native::kFailedFirst) != 0; }
    int SpareLimit() override { return native::NativeSpareLimit(); }
    bool ModsChangeJobs() override {
        auto* demand = Component<cSC4DemandSimulator>(CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
        return NativeModsChangePairs() || (demand && demand->ModShareWasTakenOff());
    }
    float ResidentialTravelFactor(int x, int z) override { return NativeResidentialWorkforcePercent(x, z); }   // residential slot 30
    float TravelVolumeFactor() override { return NativeTrafficFreightScaling(); }                             // traffic slot 27
    void TravelDistribution(int kind, float out[3]) override { NativeTrafficStrategyPercentages(kind, out); }  // traffic slot 26
    // cSC4Lot::GetJobs (i386 0x0011dec4): a grown building's jobs per occupant from the demand simulator (slot 8,
    // CalculateJobsPerUnitOfDemand(developer type + 1, mode 0)); otherwise the building exemplar's (resource, count) pairs
    // 0x27812841 for 0x2010 / 0x2020 / 0x2030, with the optional float counts 0x27812843 in their place.
    void JobsPerOccupant(float out[4], int developerType) override {
        auto* demand = Component<cSC4DemandSimulator>(CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
        if (demand) demand->CalculateJobsPerUnitOfDemand(out, static_cast<std::uint32_t>(developerType), 0);
        static const bool trace = std::getenv("SC4_LOTDEBUG") != nullptr;
        static std::set<int> shown;
        if (trace && shown.insert(developerType).second)
            std::fprintf(stderr, "lot jobs: resource %04x per occupant %.3f/%.3f/%.3f\n", developerType, out[1], out[2], out[3]);
    }
    void ExemplarJobs(const cSC4Lot& lot, float out[4]) override {
        auto* building = dynamic_cast<cSC4BuildingOccupant*>(static_cast<cISC4BuildingOccupant*>(FindBuildingOccupant(lot)));
        cISCPropertyHolder* holder = building ? building->AsPropertyHolder() : nullptr;
        std::vector<std::uint32_t> pairs;
        if (!holder || !cSCPropertyHelp::GetPropertyValue(holder, 0x27812841, pairs)) return;
        std::vector<float> counts;
        const bool floats = cSCPropertyHelp::GetPropertyValue(holder, 0x27812843, counts);
        for (std::size_t i = 0; i + 1 < pairs.size(); i += 2) {
            float value = static_cast<float>(pairs[i + 1]);
            if (floats && (i + 1) / 2 < counts.size()) value = counts[(i + 1) / 2];
            if (pairs[i] == 0x2010) out[1] = value;
            else if (pairs[i] == 0x2020) out[2] = value;
            else if (pairs[i] == 0x2030) out[3] = value;
        }
    }
    // the building's property (cSC4Lot::UpdateNeedsPower, i386 0x0011e68e: building -> property holder GetProperty(id))
    bool ExemplarProperty(const cSC4Lot& lot, std::uint32_t id, std::int32_t& value) override {
        sc4::cISCPropertyHolder* holder = BuildingProperties(lot);
        std::uint32_t raw = 0;
        if (!holder || !cSCPropertyHelp::GetPropertyValue(holder, id, raw)) return false;
        value = static_cast<std::int32_t>(raw);
        return true;
    }
    // UpdateNeedsPower: the developer of the building's purpose and wealth (BDS vslot 0x80) against the lot configuration
    // (lot vslot 0x24): a stage above the developer's power supply cap (vslot 0x4c) needs power; either missing = unavailable.
    bool PowerRequirementExceeded(const cSC4Lot& lot, const LotBuildingProfile& profile, bool& available) override {
        available = false;
        cSC4GrowthDeveloper* developer = GrowthDeveloperOfType(NativeDeveloperType(profile.purpose, static_cast<std::int32_t>(profile.wealth)));
        cSC4LotConfiguration* configuration = NativeLotConfiguration(lot.GetLotConfiguration());
        if (!developer || !configuration) return false;
        available = true;
        return configuration->GetGrowthStage() > developer->GetPowerSupplyCap();
    }
    bool TrafficHasJobAccess(const cSC4Lot& lot, int kind) override {   // traffic vslot 0x130 (Mac i386 cSC4Lot::HasJobAccess)
        return NativeTrafficConnectedDestinationCount(&const_cast<cSC4Lot&>(lot).Properties(), kind) != 0;
    }
    bool AwaitsNetworkNumber(const cSC4Lot& lot) override {
        if (!(NativeSpareRules() & native::kUnnumbered)) return false;
        std::int32_t r[4];
        lot.GetBoundingRect(r);
        return NativeTrafficAwaitsNumber(&const_cast<cSC4Lot&>(lot).Properties(), r);
    }
    // lot manager vslot 0x20 GetLotsSurroundingLot(lot, list, side flag), appending (Mac i386 cSC4Lot::CalculateOrganicRoadAccess);
    // the pointers are borrowed (the zone developer keeps the lots)
    void NeighborLots(const cSC4Lot& lot, int direction, std::vector<cSC4Lot*>& out) override {
        cSC4ZoneDeveloper* developer = Developer();
        if (!developer) return;
        std::list<cRZAutoRefCount<cSC4Lot>> found;
        developer->GetLotsSurroundingLot(&lot, found, direction);
        for (const auto& neighbor : found)
            if (neighbor && std::find(out.begin(), out.end(), neighbor.get()) == out.end()) out.push_back(neighbor.get());
    }
    // Lot slot 49 (0x006bff70, lot-records.md §3.1): the occupant manager's occupants of any type over the lot's cells, through an
    // "inside the lot" filter (here: the position lies in the lot's rectangle). The pointers are borrowed (the manager holds them).
    void GetLotOccupants(const cSC4Lot& lot, std::vector<cIGZUnknown*>& out) override {
        cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return;
        std::int32_t r[4] = {};
        lot.GetBoundingRect(r);
        const int a[2] = {r[0], r[1]}, b[2] = {r[2], r[3]};
        OccupantList found;
        if (occupants->GetOccupantsByStandardCityCells(found, a, b, 0u, 0xffffffffu)) {
            const float x0 = static_cast<float>(r[0]) * 16.0f, z0 = static_cast<float>(r[1]) * 16.0f;
            const float x1 = static_cast<float>(r[2] + 1) * 16.0f, z1 = static_cast<float>(r[3] + 1) * 16.0f;
            for (cISC4Occupant* occupant : found) {   // cSC4InsideLotOccupantFilter: inside the lot, default + realistic filters
                float p[3] = {};
                occupant->GetPosition(p);
                if (x0 <= p[0] && p[0] <= x1 && z0 <= p[2] && p[2] <= z1 && NativeRealisticOccupant(occupant)) out.push_back(occupant);
            }
        }
        occupants->ReleaseOccupantList(found);
    }
    // cSC4Lot::CalculateRoadAccess's scan (0x100181c62): the cells along one edge of the lot (the zone developer's
    // GetNeighborCellsAtEdgeOfLot, edge mask 1 << rotation) hold a network occupant of a road type (mask 0x449: road, street,
    // avenue, one-way road; NAM.dll's dirt road access adds the dirt road).
    bool RoadAccessCells(const cSC4Lot& lot, int rotation) override {
        cSC4ZoneDeveloper* developer = Developer();
        if (!developer) return false;
        std::int32_t rect[4];
        lot.GetBoundingRect(rect);
        SC4Rect<int> edge;
        const bool hasEdge = developer->GetNeighborCellsAtEdgeOfLot(SC4Rect<int>{rect[0], rect[1], rect[2], rect[3]}, 1 << rotation, edge);
        bool found = false;
        std::uint32_t seen = 0;
        const std::uint32_t roadTypes = native::MotorizedNetworkMask();
        if (hasEdge)
            for (int x = edge.x0; x <= edge.x1 && !found; ++x)
                for (int z = edge.z0; z <= edge.z1 && !found; ++z) {
                    const std::uint32_t types = NativeNetworkTypesAt(x, z);
                    seen |= types;
                    found = (types & roadTypes) != 0;
                }
        if (std::getenv("SC4_SIMDEBUG"))
            std::fprintf(stderr, "lot road access: rect (%d,%d)-(%d,%d) rotation %d edge %d (%d,%d)-(%d,%d) types %x -> %d\n", rect[0], rect[1],
                         rect[2], rect[3], rotation, hasEdge, edge.x0, edge.z0, edge.x1, edge.z1, seen, found);
        return found;
    }
    // cSC4Lot::CalculateRoadAccess (i386 0x0011ea0c): the building's occupant is in group 0x1304
    bool IsFerryTerminal(const cSC4Lot& lot) override {
        cIGZUnknown* building = const_cast<cSC4Lot&>(lot).GetBuilding();
        void* raw = nullptr;
        if (!building || !building->QueryInterface(kGZIID_cISC4Occupant, &raw) || !raw) return false;
        auto* occupant = static_cast<cISC4Occupant*>(raw);
        const bool terminal = occupant->IsOccupantGroup(0x1304);
        occupant->Release();
        return terminal;
    }
    // cSC4Lot::CalculateFerryTerminalRoadAccess (i386 0x0011e81a): true unless the lot holds a dock prop (types 0x2c520000 /
    // 0x2c530000); then the last such prop decides: true when a cell beside its own (kDX / kDZ) has a road-type network
    // occupant (traffic map FindNetworkOccupant(x, z, 0x449, true)) without network flag 0x200000.
    bool FerryTerminalRoadAccess(const cSC4Lot& lot) override {
        static constexpr int kDX[4] = {-1, 0, 1, 0}, kDZ[4] = {0, -1, 0, 1};
        cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return true;
        std::int32_t r[4] = {};
        lot.GetBoundingRect(r);
        const int a[2] = {r[0], r[1]}, b[2] = {r[2], r[3]};
        OccupantList found;
        occupants->GetOccupantsByStandardCityCells(found, a, b, 0xa823821eu, 0xffffffffu);
        cSC4City* city = CurrentCity();
        cIGZUnknown* mapObject = city ? city->GetComponent(CityComponent::TrafficNetwork) : nullptr;
        auto* map = mapObject ? dynamic_cast<cSC4TrafficNetworkMap*>(mapObject) : nullptr;
        bool access = true;
        for (cISC4Occupant* occupant : found) {
            void* raw = nullptr;
            if (!occupant->QueryInterface(kGZIID_cISC4PropOccupant, &raw) || !raw) continue;
            auto* prop = static_cast<cISC4PropOccupant*>(raw);
            const std::uint32_t type = prop->GetPropType();
            if (type == 0x2c520000u || type == 0x2c530000u) {
                float p[3] = {};
                occupant->GetPosition(p);
                int cx = 0, cz = 0;
                if (city) city->PositionToCell(p[0], p[2], cx, cz);
                access = false;
                for (int i = 0; i < 4; ++i) {
                    ITrafficNetworkMapOccupant* road = map ? map->FindNetworkOccupant(cx + kDX[i], cz + kDZ[i], native::MotorizedNetworkMask(), true) : nullptr;
                    if (road && !road->HasNetworkFlag(0x200000u)) access = true;
                }
            }
            prop->Release();
        }
        occupants->ReleaseOccupantList(found);
        return access;
    }
    // cSC4Lot::GetBuilding (vslot 0x180): the building occupant standing on one of the lot's cells (borrowed; the occupant
    // manager keeps it), as its cISC4BuildingOccupant view.
    cIGZUnknown* FindBuildingOccupant(const cSC4Lot& lot) override {
        cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return nullptr;
        std::int32_t rect[4];
        lot.GetBoundingRect(rect);
        for (int x = rect[0]; x <= rect[2]; ++x)
            for (int z = rect[1]; z <= rect[3]; ++z) {
                cISC4Occupant* occupant = nullptr;
                if (!occupants->GetFirstOccupantByStandardCityCell(occupant, x, z, kOccupantTypeBuilding) || !occupant) continue;
                auto* building = dynamic_cast<cSC4BuildingOccupant*>(occupant);
                occupant->Release();
                if (building) return static_cast<cISC4BuildingOccupant*>(building);
            }
        return nullptr;
    }
    void WriteSerializable(cIGZOStream& stream, cIGZUnknown* object) override { SC4WriteGZSerializable(stream, object); }
    cIGZUnknown* ReadSerializable(cIGZIStream& stream, std::uint32_t clsid) override { void* out = nullptr; SC4ReadGZSerializable(stream, clsid, &out, false); return static_cast<cIGZUnknown*>(out); }
    cIGZUnknown* LotSerializable(cSC4Lot* lot) override { return native::LotSerializable(lot); }
} g_lotHost;

// The zone manager's host (cSC4ZoneManager, created by the GZCOM creator from gzcom::GetSimHosts().zoneManager).
class ZoneManagerHost final : public IZoneManagerHost {
public:
    // Init (i386 0x0013165e): SL::spCity vslots 0x174 / 0x178 CellCountX / CellCountZ.
    int CityCellsX() override { cSC4City* city = CurrentCity(); return city ? city->CellCountX() : 0; }
    int CityCellsZ() override { cSC4City* city = CurrentCity(); return city ? city->CellCountZ() : 0; }
    // ReadSimulatorTunableValues (i386 0x0012fd68): SL::spRM vslot 0xc GetResource(key, 0xa52160f5) -> the exemplar's
    // property holder (vslot 0x18). The original releases the exemplar once the values are copied; the manager takes them
    // out in the same call, so the host keeps the one reference until the next ask.
    cISCPropertyHolder* GetTunables(const cGZPersistResourceKey& key) override {
        if (held_) { held_->Release(); held_ = nullptr; }
        void* raw = nullptr;
        if (!SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        held_ = static_cast<cISCResExemplar*>(raw);
        if (std::getenv("SC4_ZONEDEBUG")) std::fprintf(stderr, "zone manager: tunables %08x read\n", key.instance);
        return held_->AsISCPropertyHolder();
    }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }   // Init: kSC4MessageInsertOccupant 0x99ef1142
    // DoMessage: QueryInterface(0xa821ef94) as cISC4NetworkOccupant, slot 9 HasAnyNetworkFlag.
    int NetworkOccupantHasAnyFlag(cISC4Occupant* occupant, std::uint32_t flags) override {
        auto* network = dynamic_cast<cSC4NetworkOccupant*>(occupant);
        return network ? (network->HasAnyNetworkFlag(flags) ? 1 : 0) : -1;
    }
    // Write (i386 0x00130b..): the references Init took (+0x1c city, +0x20 occupant manager, +0x24 terrain, +0x28 pollution
    // simulator, +0x2c budget simulator), each through SC4WriteGZSerializable.
    cIGZUnknown* GetServiceForStream(int index) override {
        cSC4City* city = CurrentCity();
        if (!city) return nullptr;
        switch (index) {
        case 0: return static_cast<cISC4City*>(city);
        case 1: return city->GetComponent(CityComponent::OccupantManager);
        case 2: return city->GetComponent(CityComponent::Terrain);
        case 3: return city->GetComponent(CityComponent::PollutionSimulator);
        case 4: return city->GetComponent(CityComponent::BudgetSimulator);
        default: return nullptr;
        }
    }
    // SetZoneDisplayAlpha (i386 0x00130122), after storing the new alpha: SL::spBuildingDevelopmentSim vslot 0x90 GetLotDeveloper;
    // SL::spLotManager vslot 0x1c GetLotsInCellRect(list, 0, 0, CellCountX, CellCountZ, false); every lot whose vslot 0x84
    // GetState() is 1 gets the lot developer's vslot 0xac SetEmptyLotBaseTexture (its zone colour at the new alpha).
    void OnZoneDisplayAlphaChanged() override {
        cSC4LotDeveloper* developer = LotDeveloper();
        cSC4ZoneDeveloper* lots = Developer();
        cSC4City* city = CurrentCity();
        if (!developer || !lots || !city) return;
        std::list<cRZAutoRefCount<cSC4Lot>> found;
        lots->GetLotsInCellRect(found, 0, 0, city->CellCountX(), city->CellCountZ(), false);
        int relit = 0;
        for (const cRZAutoRefCount<cSC4Lot>& lot : found) {
            if (lot->GetState() != 1) continue;
            developer->SetEmptyLotBaseTexture(lot.get());
            ++relit;
        }
        if (std::getenv("SC4_ZONEDEBUG")) {
            cSC4ZoneManager* zones = Zones();
            std::printf("zone manager: display alpha %d, %d of %zu lots relit\n", zones ? int(zones->GetZoneDisplayAlpha()) : -1, relit, found.size());
        }
    }
private:
    cISCResExemplar* held_ = nullptr;
} g_zoneManagerHost;

}  // namespace

sc4::IZoneManagerHost* NativeZoneManagerHost() { return &g_zoneManagerHost; }

// Every network occupant of the cell counts (a pipe or power line can share the cell with the road; Mac i386
// cSC4Lot::CalculateRoadAccess walks all of them).
std::uint32_t NativeNetworkTypesAt(int x, int z) {
    cISC4OccupantManager* occupants = Occupants();
    if (!occupants) return 0;
    const int a[2] = {x, z}, b[2] = {x, z};
    OccupantList found;
    if (!occupants->GetOccupantsByStandardCityCells(found, a, b, 0xc772bf98, 0xffffffffu)) return 0;
    std::uint32_t types = 0;
    for (cISC4Occupant* occupant : found)
        if (auto* network = dynamic_cast<cSC4NetworkOccupant*>(occupant))
            for (std::uint32_t type = 0; type < 13; ++type)
                if (network->IsOfType(type)) types |= 1u << type;
    occupants->ReleaseOccupantList(found);
    return types;
}

void NativeDeleteLot(cSC4Lot* lot) {
    if (cSC4ZoneDeveloper* d = Developer()) d->DeleteLot(lot);
}

sc4::cSC4Lot* NativeLotAtCell(int x, int z, bool exactCell) {
    cSC4ZoneDeveloper* developer = Developer();
    return developer ? developer->GetLot(x, z, exactCell) : nullptr;
}

bool NativeLotSavvyAltitude(float x, float z, float& altitude, bool& onLot) {
    onLot = false;
    cSC4ZoneDeveloper* developer = Developer();
    if (!developer) return false;
    altitude = developer->GetLotSavvyTerrainAltitude(x, z, &onLot);
    return true;
}

bool NativeForceEmptyLotBaseTextures() {
    cSC4LotDeveloper* developer = LotDeveloper();
    return developer && developer->GetForceEmptyLotBaseTextures();
}

float NativeAreaSlope(const std::int32_t rect[4], bool includeWater) {
    cSC4LotDeveloper* developer = LotDeveloper();
    return developer ? developer->GetAreaSlope(LotCellRect{rect[0], rect[1], rect[2], rect[3]}, includeWater) : 0.0f;
}

// The zone developer's and the lots' services, as the original's globals: in place before cSC4City::Init initializes the zone
// developer (installed after it, the component pass initialized the developer against the generated stub host, and the real
// services never reached it: no streets in a zone drag, no road access).
void InstallZoneDeveloperServices() {
    sc4::SetZoneDeveloperHost(&g_host);
    sc4::SetLotHost(&g_lotHost);
    sc4::cSC4LotDeveloper::SetBaseTextureServices(&g_baseTextures);
    cSC4LotDeveloper::SetLotListProvider(+[]() -> const std::list<cSC4Lot*>* {   // the lot developer's lots are the zone developer's
        cSC4ZoneDeveloper* zones = Developer();
        return zones ? &zones->Lots() : nullptr;
    });
}

bool InstallZoneDeveloperHost(sc4::cSC4City* city) {
    // Once per city: the city view brings the lot manager up before the model maker builds the loaded occupants (the retaining
    // walls look their lots up), and the zone tool asks again later.
    static sc4::cSC4City* installedFor = nullptr;
    static bool installedOk = false;
    if (city && city == installedFor && installedOk) return true;
    installedFor = city;
    installedOk = false;
    InstallZoneDeveloperServices();
    // The city's component pass has initialized the developer with these services; Init again only answers whether it is up.
    cSC4ZoneDeveloper* developer = Developer();
    const bool ok = developer && developer->Init();
    cSC4LotDeveloper* lots = LotDeveloper();
    std::printf("city view: zone developer %s (lot developer %s)\n", ok ? "up" : "NOT initialised",
                lots ? (lots->IsInitialized() ? "up" : "NOT initialised") : "MISSING");
    installedOk = ok;
    return ok;
}

void NativeConstructionModShare(float& changed, float& whole) {
    cSC4ZoneDeveloper* developer = Developer();
    if (!developer || !NativeModsChangeCapacities()) return;
    for (const cSC4Lot* lot : developer->Lots()) {
        const std::uint32_t type = lot->GetState() == kLotStateUnderConstruction ? lot->GetBuildingType(false) : 0;
        const BuildingProfile* profile = type ? NativeBuildingProfile(type) : nullptr;
        if (!profile || profile->purpose == 0) continue;   // such a lot gives nothing back (Lot.cpp SetState)
        whole += profile->capacity;
        cGZPersistResourceKey key;
        std::vector<std::uint32_t> pairs;
        if (!NativeBuildingKeyFromType(type, key) || !NativePairsWithoutMods(key, 0x27812834, pairs)) continue;
        const std::uint32_t own = NativeDeveloperType(profile->purpose, static_cast<std::int32_t>(profile->wealth));
        changed += profile->capacity;
        for (std::size_t i = 0; i + 1 < pairs.size(); i += 2)
            if (pairs[i] == own) changed -= static_cast<float>(pairs[i + 1]);
    }
}

// The builders' ledger and the growth developers' capacity maps are saved sums of buildings' numbers. A developer's map is counted again
// where a mod changes capacities now (the Industry Jobs Multiplier too), or did when the city was saved: then its demand's supply bears the
// mark (DemandSimulator.h). A mod that changes only placed buildings' jobs marks other demands, and no map is touched.
void ModsPostCityInit() {
    NativeAddConstructionModShare();
    auto* demand = Component<cSC4DemandSimulator>(CityComponent::DemandSimulator, kGZCLSID_cSC4DemandSimulator);
    cSC4ZoneDeveloper* developer = Developer();
    if (!developer) return;
    for (void* each : AllGrowthDevelopers()) {
        auto* growth = static_cast<cSC4GrowthDeveloper*>(each);
        if (NativeModsChangeCapacities() || (demand && demand->ModShareWasTakenOff(static_cast<std::uint32_t>(growth->GetSubType()))))
            growth->RecountCapacity(developer->Lots());
        // the zones' largest capacities too, with the slider on (the city may have had the Industry Jobs Multiplier or another amount) and
        // where it was on when the city was saved
        if (NativeSliderOn() || (demand && demand->FoundedWithSlider())) growth->UpdateMaxCapacity({0, 0, 0x7fff, 0x7fff});
    }
}

bool NativeRealisticOccupant(sc4::cISC4Occupant* occupant) {
    using namespace sc4;
    if (!occupant) return false;
    const auto answers = [occupant](std::uint32_t iid) {
        void* raw = nullptr;
        if (!occupant->QueryInterface(iid, &raw) || !raw) return false;
        static_cast<cIGZUnknown*>(raw)->Release();
        return true;
    };
    // the default filter
    if (answers(0x4a10afc2) || answers(0x8a139184)) return false;
    for (std::uint32_t group : {0x4217u, 0x4208u, 0x421du})
        if (occupant->IsOccupantGroup(group)) return false;
    // the realistic filter (0x005e9990)
    if (occupant->IsOccupantGroup(0x5001)) return false;
    const std::uint32_t type = occupant->GetType();
    if (type == 0x497f6d9d && answers(kGZIID_cISC4LotBaseTextureOccupant)) {
        float p[3] = {};
        occupant->GetPosition(p);
        cSC4Lot* lot = CurrentCity() ? NativeLotAtCell(int(p[0] / 16.0f), int(p[2] / 16.0f), false) : nullptr;
        if (lot && lot->GetState() == 1) return false;
    }
    if (type == 0xa823821e && (answers(0x4b44fbe2) || answers(0x2b3b7d86))) return false;
    return true;
}

}  // namespace native
