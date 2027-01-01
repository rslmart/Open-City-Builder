#include "app/NativeBoot.h"
#include "platform/SimClock.h"
#include "rz/LanguageManager.h"
#include "gz/RZServices.h"
#include "app/NativeHeightField.h"
#include "app/NativeHugeTiles.h"
#include "app/NativeMods.h"
#include "app/NativeSnapshot.h"
#include "app/NativeRegionScreen.h"
#include "app/NativeUi.h"
#include "platform/Unwired.h"
#include "app/NativeRegion.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "gz/cIGZMessage2.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZRandom.h"
#include "sc4/App.h"
#include "sc4/DBSegment.h"
#include "rz/PathUtils.h"
#include "sc4/SaveGame.h"
#include "sc4/AppPreferences.h"
#include "sc4/cSC4City.h"
#include "sc4/ServiceLocator.h"
#include "sc4/NeighborConnection.h"
#include "sc4/NeighborDeal.h"
#include "sc4/BudgetSimulator.h"
#include "app/NativeCity.h"
#include "sc4/BusinessFeature.h"
#include "sc4/NeighborsSimulator.h"
#include "sc4/PowerPoleOccupant.h"
#include "sc4/AirportDeveloper.h"
#include "sc4/AuraSimulator.h"
#include "sc4/DemandSimulator.h"
#include "sc4/Lot.h"
#include "sc4/ResidentialSimulator.h"
#include "sc4/SeaportDeveloper.h"
#include "sc4/TutorialSystem.h"
#include "sc4/Simulator.h"
#include "sc4/Region.h"
#include "sc4/RegionalCity.h"
#include "sc4/HistoryWarehouse.h"
#include "sc4/cSTETerrain.h"
#include "sc4/PropOccupant.h"
#include "sc4/PropManager.h"
#include "app/NativeDemolition.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/cSC4ZoneManager.h"
#include "sc4/TrafficNetworkMap.h"
#include "sc4/OccupantManager.h"
#include "sc4/OccupantFilters2.h"
#include "sc4/NetworkTool.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/Demolition.h"
#include "sc4/PlumbingSimulator.h"
#include "sc4/PollutionSimulator.h"
#include "sc4/PowerSimulator.h"
#include "sc4/SC4UI.h"
#include "sc4/SLString.h"
#include "gz/cGZPersistResourceManager.h"

namespace native {
void NativeLandfillUsage(int& used, int& capacity);   // app/NativeLandfill.cpp
sc4::cSC4NetworkTool* NativeManagerNetworkTool(std::uint32_t type);   // app/NativeNetworkManager.cpp
bool NativeDriveSideFlag();   // app/NativeTrafficAutomata.cpp

namespace {

cSC4App* g_app = nullptr;
RegionCallbacks g_callbacks;

cSC4RegionalCity* Concrete(const cISC4RegionalCity* city) { return static_cast<cSC4RegionalCity*>(const_cast<cISC4RegionalCity*>(city)); }

// SC4CreateSavePathForCity(name, serial, out) (i386 0x00163c8a): in the active region's folder (the nation's region
// directory joined with the region's directory name).
void ActiveRegionSavePathForCity(const cIGZString& cityName, std::uint32_t serial, cRZString& out) {
    cRZString directory(cSC4Nation::msRegionDirectory);
    cISC4Nation* nation = g_app ? g_app->GetNation() : nullptr;
    if (cISC4Region* region = nation ? nation->GetActiveRegion() : nullptr) {
        const cRZString name(region->GetDirectoryName()->ToChar());
        ResolvePath(directory, name, &directory);
    }
    sc4::SC4CreateSavePathForCity(directory, cityName, serial, out);
}

// Reads the regional city record of a city file (the region's view of the city: place, size, name, population).
bool ReadRegionalCityFile(const cIGZString& path, cISC4RegionalCity*& out) {
    out = nullptr;
    cIGZPersistDBSegment* segment = sc4::SC4OpenSaveGame(path, false, true);
    if (!segment) { if (std::getenv("SC4_DEBUG")) std::printf("region: cannot open %s\n", path.ToChar()); return false; }
    cRZAutoRefCount<cISC4RegionalCity> city;
    const bool ok = sc4::SC4ReadRegionalCity(segment, city);
    if (!ok && std::getenv("SC4_DEBUG")) std::printf("region: no regional city record in %s\n", path.ToChar());
    sc4::SC4CloseSaveGame(segment);
    if (!ok || !city) return false;
    out = city.get();
    out->AddRef();
    if (std::getenv("SC4_DEBUG")) {
        int x = 0, z = 0, w = 0, h = 0;
        Concrete(out)->GetPosition(x, z);
        Concrete(out)->GetCitySize(w, h);
        std::printf("region: city at (%d,%d) size %dx%d from %s\n", x, z, w, h, path.ToChar());
    }
    return true;
}

// ---- cSC4RegionalCity -----------------------------------------------------------------------------------------------------
// The live city (name, mayor, difficulty, serial, established, save path) is the app's open city: on the save-started message
// the application's regional city refreshes itself from it (UpdateCityCache) before cSC4App::Write stores it, including what the
// city's simulators know (rating, taxes, connections, populations, jobs, ports), through the city's component slots as the original.
sc4::cSC4City* LiveCity(const cISC4City* city) { return dynamic_cast<sc4::cSC4City*>(const_cast<cISC4City*>(city)); }

// The city's component `c` as its recovered class (city vslots 0xcc aura, 0xd0 budget, 0xe0 demand, 0xf8 neighbors, 0x110
// residential, 0x148 tutorial system); null when the city has no such component or it is not that class.
template <class T> T* CityPart(const cISC4City* city, sc4::CityComponent c) {
    sc4::cSC4City* live = LiveCity(city);
    cIGZUnknown* object = live ? live->GetComponent(c) : nullptr;
    if (!object) return nullptr;
    if (T* direct = dynamic_cast<T*>(object)) return direct;
    void* raw = nullptr;
    if (!object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;   // cIGZSerializable: the component's own object
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* concrete = dynamic_cast<T*>(serializable);
    serializable->Release();
    return concrete;
}

// SL::spAirportDeveloper / spSeaportDeveloper vslot 0x20 GetAllPortLots: every lot in its livable state adds its centre
// (lot vslots 0x94 IsInLivableState, 0x3c GetCenter); each lot's reference is released (vslot 8).
template <class Developer> void PortPointsOfInterest(cIGZUnknown* service, std::vector<cISC4RegionalCity::PointOfInterest>& out) {
    auto* developer = dynamic_cast<Developer*>(service);
    if (!developer) return;
    std::vector<sc4::cSC4Lot*> lots;
    developer->GetAllPortLots(lots);
    if (std::getenv("SC4_REGIONDEBUG"))
        for (sc4::cSC4Lot* lot : lots)
            std::printf("region record: port lot state %d condition %d livable %d\n", int(lot->GetState()), int(lot->GetCondition()),
                        lot->IsInLivableState() ? 1 : 0);
    for (sc4::cSC4Lot* lot : lots) {
        if (lot->IsInLivableState()) {
            float xyz[3] = {0.0f, 0.0f, 0.0f};
            lot->GetCenter(xyz);
            out.push_back(cISC4RegionalCity::PointOfInterest{xyz[0], xyz[1], xyz[2]});
        }
        lot->Release();
    }
}

cISC4RegionalCity* RegionCity(int x, int z);
// SL::spNeighborsSim: the city's neighbours simulator, bound before the simulators' Init (SL::OnCityInit).
sc4::cSC4NeighborsSimulator* NeighborsSim() { return dynamic_cast<sc4::cSC4NeighborsSimulator*>(SL::spNeighborsSim); }

class CityHost final : public IRegionalCityHost {
public:
    // SL::spPreferences + 0x46c (the last difficulty the player chose; cSC4RegionalCity constructor)
    std::uint32_t DefaultDifficultyLevel() override {
        std::uint32_t level = 0;
        if (const std::uint8_t* prefs = g_app ? g_app->GetPreferences() : nullptr) std::memcpy(&level, prefs + sc4::prefs::kDifficultyLevel, sizeof level);
        return level;
    }
    void AddNotification(cIGZMessageTarget2* target, std::uint32_t type) override { if (SL::spMS2) SL::spMS2->AddNotification(target, type); }
    void RemoveNotification(cIGZMessageTarget2* target, std::uint32_t type) override { if (SL::spMS2) SL::spMS2->RemoveNotification(target, type); }
    void SendMessage(std::uint32_t type) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        SL::spMS2->MessageSend(message);
        message->Release();
    }
    cISC4RegionalCity* CurrentRegionalCity() override { return g_app ? g_app->GetRegionalCity() : nullptr; }
    cISC4City* CurrentCity() override { return g_app ? g_app->GetCity() : nullptr; }
    cISC4RegionalCity* RegionCityAt(int x, int z) override { return RegionCity(x, z); }
    void ConvertConnectionCellToNeighborCell(int x, int z, int& neighborX, int& neighborZ, cISC4RegionalCity*& city, int& cellX, int& cellZ) override {
        sc4::cSC4NeighborsSimulator::ConvertConnectionCellToNeighborCell(x, z, neighborX, neighborZ, &city, cellX, cellZ);
    }
    void ConvertNeighborCellToConnectionCell(cISC4RegionalCity* city, int x, int z, int& outX, int& outZ) override {
        sc4::cSC4NeighborsSimulator::ConvertNeighborCellToConnectionCell(city, x, z, outX, outZ);
    }
    bool HasNeighborsSimulator() override { return NeighborsSim() != nullptr; }
    cISC4RegionalCity* FindCityOnOtherSideOfConnection(int x, int z) override {
        const sc4::cSC4NeighborsSimulator* neighbors = NeighborsSim();
        return neighbors ? neighbors->FindCityOnOtherSideOfConnection(x, z) : nullptr;
    }
    bool RegionalCityEstablished(const cISC4RegionalCity* city) override { return Concrete(city)->GetEstablished(); }
    void RegionalCityConnections(const cISC4RegionalCity* city, NeighborConnectionList& out) override { Concrete(city)->GetAllConnections(out); }
    void GetAdjacentCities(std::list<cRZAutoRefCount<cISC4RegionalCity>>& out, bool includeUnestablished) override {
        if (const sc4::cSC4NeighborsSimulator* neighbors = NeighborsSim()) neighbors->GetAdjacentCities(out, includeUnestablished);
    }
    void CreateSavePathForCity(const cIGZString& cityName, std::uint32_t serial, cRZString& out) override {
        ActiveRegionSavePathForCity(cityName, serial, out);
    }
    int TutorialGUIDFromStoredValue(int value) override { return sc4::TutorialGUIDFromStored(value); }   // Windows 0x004ac7f0
    // RZ::LM() vslot 0x38 GetCurrentLanguage: the instance of the saved name records (1 = English; the saves hold 1..0x23)
    int UILanguage() override { cIGZLanguageManager* lm = RZ::LM(); return lm ? static_cast<int>(lm->GetCurrentLanguage()) : 1; }
    bool ReadStringRecord(cIGZPersistDBSegment* segment, std::uint32_t group, std::uint32_t instance, cIGZString& out) override {
        return segment && sc4::SC4ReadStringRecord(segment, group, instance, out);
    }
    // SC4LoadString: an unestablished city's default name, which the name record of the UI language then replaces (cSC4RegionalCity::Read)
    bool LoadString(std::uint32_t group, std::uint32_t instance, cIGZString& out) override { return LoadLocalizedString(group, instance, out); }
    void CityName(const cISC4City* city, cIGZString& out) override { if (auto* live = LiveCity(city)) live->GetCityName(out); else out.AssignFromCString(""); }
    void CityMayorName(const cISC4City* city, cIGZString& out) override { if (auto* live = LiveCity(city)) live->GetMayorName(out); else out.AssignFromCString(""); }
    void SetCityName(cISC4City* city, const cIGZString& name) override { if (auto* live = LiveCity(city)) live->SetCityName(name); }
    void SetCityMayorName(cISC4City* city, const cIGZString& name) override { if (auto* live = LiveCity(city)) live->SetMayorName(name); }
    std::uint32_t CityDifficulty(const cISC4City* city) override { auto* live = LiveCity(city); return live ? std::uint32_t(live->GetDifficultyLevel()) : 0; }
    void SetCityDifficulty(cISC4City* city, std::uint32_t level) override { if (auto* live = LiveCity(city)) live->SetDifficultyLevel(sc4::cSC4City::DifficultyLevel(level)); }
    // city vslot 0x2c0 SetSize: a city made from the region (NewCity, e.g. after an obliteration) takes the tile's size here
    void SetCitySize(cISC4City* city, float sizeX, float sizeZ) override { if (auto* live = LiveCity(city)) live->SetSize(sizeX, sizeZ); }
    std::uint32_t CitySerialNumber(const cISC4City* city) override { auto* live = LiveCity(city); return live ? live->GetCitySerialNumber() : 0; }
    bool CityEstablished(const cISC4City* city) override { auto* live = LiveCity(city); return live && live->GetEstablished(); }
    // city vslot 0xcc -> aura simulator vslot 0x20 GetMayorRating
    int CityMayorRating(const cISC4City* city) override {
        if (auto* aura = CityPart<sc4::cSC4AuraSimulator>(city, sc4::CityComponent::AuraSimulator)) return aura->GetMayorRating();
        cISC4RegionalCity* current = CurrentRegionalCity();
        return current ? Concrete(current)->GetMayorRating() : 0;
    }
    // city vslot 0xd0 -> budget simulator vslot 0x90 GetTaxRate(i) for the twelve tax types
    void CityTaxRates(const cISC4City* city, float (&rates)[12]) override {
        auto* budget = CityPart<sc4::cSC4BudgetSimulator>(city, sc4::CityComponent::BudgetSimulator);
        if (!budget) return;
        for (int i = 0; i < 12; ++i) rates[i] = budget->GetTaxRate(i);
    }
    // city vslot 0xf8 -> neighbors simulator vslot 0x40 GetAllConnections / vslot 0x88 UpdateCommodityStats
    void CityConnections(const cISC4City* city, NeighborConnectionList& out) override {
        if (auto* neighbors = CityPart<sc4::cSC4NeighborsSimulator>(city, sc4::CityComponent::NeighborsSimulator)) neighbors->GetAllConnections(out);
    }
    void CityUpdateCommodityStats(cISC4City* city) override {
        if (auto* neighbors = CityPart<sc4::cSC4NeighborsSimulator>(city, sc4::CityComponent::NeighborsSimulator)) neighbors->UpdateCommodityStats(city);
    }
    // city vslot 0x148 -> tutorial system vslot 0x30 GetTutorialGUID (no tutorial system: nothing)
    bool CityTutorialGUID(const cISC4City* city, int& guid) override {
        auto* tutorials = CityPart<sc4::cSC4TutorialSystem>(city, sc4::CityComponent::TutorialSystem);
        if (!tutorials) return false;
        guid = tutorials->GetTutorialGUID();
        return true;
    }
    // city vslot 0x110 -> residential simulator vslot 0x40 GetPopulation and vslot 0x7c GetGlobalWorkforcePercent
    bool CityPopulationStats(const cISC4City* city, int& population, float& workforce) override {
        auto* residential = CityPart<sc4::cSC4ResidentialSimulator>(city, sc4::CityComponent::ResidentialSimulator);
        if (!residential) return false;
        population = residential->GetPopulation();
        workforce = residential->GetGlobalWorkforcePercent();
        return true;
    }
    // city vslot 0xe0 -> demand simulator vslot 0x2c GetLocalPopulationSummary / vslot 0x20 CalculateJobsPerUnitOfDemand(units, id, 0)
    void CityLocalPopulationSummary(const cISC4City* city, std::map<std::uint32_t, int>& out) override {
        if (auto* demand = CityPart<sc4::cSC4DemandSimulator>(city, sc4::CityComponent::DemandSimulator)) demand->GetLocalPopulationSummary(out);
    }
    void CityJobsPerUnitOfDemand(const cISC4City* city, float* units, std::uint32_t purpose) override {
        if (auto* demand = CityPart<sc4::cSC4DemandSimulator>(city, sc4::CityComponent::DemandSimulator)) demand->CalculateJobsPerUnitOfDemand(units, purpose, 0);
    }
    void AirportPointsOfInterest(std::vector<cISC4RegionalCity::PointOfInterest>& out) override { PortPointsOfInterest<sc4::cSC4AirportDeveloper>(SL::spAirportDeveloper, out); }
    void SeaportPointsOfInterest(std::vector<cISC4RegionalCity::PointOfInterest>& out) override { PortPointsOfInterest<sc4::cSC4SeaportDeveloper>(SL::spSeaportDeveloper, out); }

    // ---- CreateSymmetricConnections (sc4/RegionalCity.cpp) ----
    void CityCellCounts(int& x, int& z) override {
        sc4::cSC4City* city = HostCity();
        x = city ? city->CellCountX() : 0;
        z = city ? city->CellCountZ() : 0;
    }
    bool DriveSideFlag() override { return NativeDriveSideFlag(); }
    sc4::cSC4NeighborsSimulator* Neighbors() { return CityPart<sc4::cSC4NeighborsSimulator>(HostCity(), sc4::CityComponent::NeighborsSimulator); }
    bool NeighborsHasConnection(std::uint32_t type, int x, int z) override { auto* n = Neighbors(); return n && n->FindConnection(type, x, z) != nullptr; }
    void NeighborsCreateConnection(std::uint32_t type, int x, int z, bool flag) override { if (auto* n = Neighbors()) n->CreateConnection(type, x, z, flag); }
    void NeighborsDeleteConnection(std::uint32_t type, int x, int z) override { if (auto* n = Neighbors()) n->DeleteConnection(type, x, z); }
    bool BeginNetworkTool(std::uint32_t network) override {
        tool_ = NativeManagerNetworkTool(network);
        if (tool_) tool_->AddRef();
        return tool_ != nullptr;
    }
    void InitNetworkTool() override { if (tool_) tool_->Init(); }
    void PlaceToolOccupants(int x0, int z0, int x1, int z1) override { if (tool_) tool_->PlaceNetworkOccupants(x0, z0, x1, z1, 0, nullptr, true, -1); }
    void EndNetworkTool() override {
        if (!tool_) return;
        tool_->Shutdown();
        tool_->Release();
        tool_ = nullptr;
    }
    static sc4::cISC4OccupantManager* OccupantManager() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
        auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
        manager->Release();
        return manager;
    }
    bool CellHasOccupantOfType(int x, int z, std::uint32_t type) override {
        sc4::cISC4OccupantManager* manager = OccupantManager();
        sc4::cISC4Occupant* found = nullptr;
        if (!manager || !manager->GetFirstOccupantByStandardCityCell(found, x, z, type) || !found) return false;
        found->Release();
        return true;
    }
    bool TrafficMapCellOccupied(int x, int z) override {
        sc4::cSC4City* city = HostCity();
        auto* map = city ? dynamic_cast<sc4::cSC4TrafficNetworkMap*>(city->GetComponent(sc4::CityComponent::TrafficNetwork)) : nullptr;
        return map && map->FindNetworkOccupant(x, z) != nullptr;
    }
    // the view-level occupant filter of the original (layer in +0x14) as the demolition utility asks it
    struct LayerFilter final : sc4::IDemolishFilter {
        sc4::cSC4ViewLevelOccupantFilter filter;
        bool IsOccupantIncluded(sc4::IDemolishable* d) override { sc4::cISC4Occupant* o = DemolitionOccupant(d); return o && filter.IsOccupantIncluded(o); }
        bool IsOccupantTypeIncluded(std::uint32_t) override { return true; }
    };
    static sc4::DemolitionRegion RegionOf(const std::vector<std::pair<int, int>>& cells, sc4::DemolitionCellRect& box) {
        box = sc4::DemolitionCellRect{cells[0].first, cells[0].second, cells[0].first, cells[0].second};
        for (const auto& c : cells) {
            box.x0 = std::min(box.x0, c.first); box.x1 = std::max(box.x1, c.first);
            box.z0 = std::min(box.z0, c.second); box.z1 = std::max(box.z1, c.second);
        }
        sc4::DemolitionRegion region;
        region.bounds = box;
        region.mask.assign(std::size_t(box.x1 - box.x0 + 1), std::vector<bool>(std::size_t(box.z1 - box.z0 + 1), false));
        for (const auto& c : cells) region.mask[std::size_t(c.first - box.x0)][std::size_t(c.second - box.z0)] = true;
        return region;
    }
    void DemolishCellsOnLayer(const std::vector<std::pair<int, int>>& cells, std::uint8_t layer) override {
        if (cells.empty()) return;
        sc4::DemolitionCellRect box;
        const sc4::DemolitionRegion region = RegionOf(cells, box);
        LayerFilter filter;
        filter.filter.SetViewLevel(layer);
        DemolishRegion(true, region, 0, 1, false, nullptr, nullptr, 0, 0, &filter);
    }
    void DezoneCells(const std::vector<std::pair<int, int>>& cells) override {
        if (cells.empty()) return;
        auto* zones = CityPart<sc4::cSC4ZoneManager>(HostCity(), sc4::CityComponent::ZoneManager);
        if (!zones) return;
        sc4::DemolitionCellRect box;
        RegionOf(cells, box);
        auto region = sc4::SC4CellRegion<int>::Make(sc4::SC4Rect<int>{box.x0, box.z0, box.x1, box.z1}, false);
        for (const auto& c : cells) region.SetBit(c.first, c.second);
        zones->PlaceZone(region, 0, true, true, false, true, false, nullptr, nullptr, nullptr);
    }
    int NetworkOccupantsAt(int x, int z, std::uint32_t type, int network, std::vector<void*>& out) override {
        out.clear();
        sc4::cISC4OccupantManager* manager = OccupantManager();
        if (!manager) return 0;
        sc4::OccupantList list;
        const int cell[2] = {x, z};
        manager->GetOccupantsByStandardCityCells(list, cell, cell, type, 0xffffffffu);
        for (sc4::cISC4Occupant* o : list) {
            if (network < 0) { out.push_back(o); continue; }
            // cSC4NetworkOccupant does not answer QI 0xa821ef94 natively; its class stands for the interface
            auto* piece = dynamic_cast<sc4::cSC4NetworkOccupant*>(o);
            if (piece && piece->IsOfType(static_cast<std::uint32_t>(network))) out.push_back(piece);
        }
        manager->ReleaseOccupantList(list);
        return static_cast<int>(out.size());
    }
    std::uint32_t EdgeWord(void* occupant, int network) override { return static_cast<sc4::cSC4NetworkOccupant*>(occupant)->GetEdgeTypesFlag(std::uint8_t(network)); }
    void SetEdgeWord(void* occupant, int network, std::uint32_t word) override { static_cast<sc4::cSC4NetworkOccupant*>(occupant)->SetEdgeTypesFlag(std::uint8_t(network), word); }

private:
    sc4::cSC4NetworkTool* tool_ = nullptr;
} g_cityHost;

// ---- cSC4Region -----------------------------------------------------------------------------------------------------------
class RegionHost final : public IRegionHost {
public:
    void GetRegionDirectory(cRZString& out) override { out = cSC4Nation::msRegionDirectory; }
    void GetRegionDownloadDirectory(cRZString& out) override { out = cSC4Nation::msRegionDownloadDirectory; }
    bool ReadRegionalCity(const cIGZString& path, cISC4RegionalCity** out) override { return ReadRegionalCityFile(path, *out); }
    // SC4WriteRegionalCity(path, city): MoveCity writes the moved city's new serial and position into its file (i386 cSC4Region::MoveCity)
    bool WriteRegionalCity(const cIGZString& path, cISC4RegionalCity* city) override {
        const bool ok = city && sc4::SC4WriteRegionalCity(path, city);
        if (!ok) std::fprintf(stderr, "region: the record of the moved city %s could not be written\n", path.ToChar());
        else if (std::getenv("SC4_DEBUG")) std::printf("region: moved city record %s written\n", path.ToChar());
        return ok;
    }
    void CreateSavePathForCity(const cIGZString& directory, const cIGZString& cityName, std::uint32_t serial, cRZString& out) override {
        sc4::SC4CreateSavePathForCity(directory, cityName, serial, out);
    }
    std::uint32_t CreateCitySerialNumber() override { return sc4::SC4CreateCitySerialNumber(); }
    // SC4ReadBinaryRecord(key, path): ResetTutorialCity copies the tutorial city back out of the data; a new region its bitmap
    int ReadBinaryRecordToFile(const cGZPersistResourceKey& key, const cIGZString& path) override { return static_cast<int>(sc4::SC4ReadBinaryRecord(key, path)); }
    bool HasResource(const cGZPersistResourceKey& key) override { cGZPersistResourceKey copy = key; return SL::spRM && SL::spRM->TestForKey(copy); }
    std::uint32_t RandomUint32UniformBelow(std::uint32_t range) override {
        static cRZRandom random(platform::LaunchSeed(0xac357af9u));   // Windows 0x00a71f2b
        return random.RandomUint32Uniform(range);
    }
    void SetTutorialActive(int guid, bool active) override { native::SetTutorialActive(guid, active); }
    void SettleCombinedTiles(const cRZString& directory, cISC4Region& region) override {
        std::vector<cISC4Region::cLocation> locations;
        region.GetCityLocations(locations);
        native::SettleHugeTiles(directory.ToChar(), locations);
    }
    void GetCityPosition(const cISC4RegionalCity* city, int& x, int& z) override { Concrete(city)->GetPosition(x, z); }
    void GetCitySize(const cISC4RegionalCity* city, int& w, int& h) override { Concrete(city)->GetCitySize(w, h); }
    void SetCityPosition(cISC4RegionalCity* city, int x, int z, bool fromImport) override { Concrete(city)->SetPosition(x, z, fromImport); }
    std::uint32_t GetCitySerialNumber(const cISC4RegionalCity* city) override { return Concrete(city)->GetCitySerialNumber(); }
    void SetCitySerialNumber(cISC4RegionalCity* city, std::uint32_t serial) override { Concrete(city)->SetCitySerialNumber(serial); }
    void GetCitySaveFilePath(const cISC4RegionalCity* city, cRZString& out) override {
        cRZString path;
        Concrete(city)->GetCitySaveFilePath(path);
        out = path;
    }
    void SetCitySaveFilePath(cISC4RegionalCity* city, const cIGZString& path) override { Concrete(city)->SetCitySaveFilePath(path); }
    void GetCityName(const cISC4RegionalCity* city, cRZString& out) override {
        cRZString name;
        Concrete(city)->GetCityName(name);
        out = name;
    }
    std::uint32_t GetTutorialGUID(const cISC4RegionalCity* city) override { return static_cast<std::uint32_t>(Concrete(city)->GetTutorialGUID()); }
    void SetTutorialGUID(cISC4RegionalCity* city, std::uint32_t guid) override { Concrete(city)->SetTutorialGUID(static_cast<int>(guid)); }
} g_regionHost;

// ---- cSC4Nation -----------------------------------------------------------------------------------------------------------
class NationHost final : public INationHost {
    static sc4::cSC4Simulator* CitySimulator() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Simulator) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0x8695664e, &raw) || !raw) return nullptr;
        auto* simulator = static_cast<sc4::cSC4Simulator*>(static_cast<sc4::cISC4Simulator*>(raw));
        simulator->Release();   // the city keeps it
        return simulator;
    }
public:
    bool ApplicationPresent() override { return g_app != nullptr; }
    void RegionsDirectory(cIGZString& out) override { g_app->GetRegionsDirectory(out); }
    std::uint8_t* Preferences() override { return g_app->GetPreferences(); }
    bool IsRunFirstTimeAfterInstall() override { cSC4App* app = BootApplication(); return app && app->IsRunFirstTimeAfterInstall(); }   // SL::spSC4 [48]
    int CurrentExpansionPack() override {
        cIGZUnknown* object = g_app ? g_app->GetFeatureManager() : nullptr;   // the app keeps the cISC4FeatureManager view
        return object ? static_cast<sc4::cISC4FeatureManager*>(object)->GetCurrentExpansionPack() : 0;
    }
    // cSC4TutorialRegistry::GetRegionDirNames (i386 0x004525c0): every region directory the registry lists.
    void TutorialRegionDirectoryNames(std::list<cRZString>& out) override {
        if (sc4::cSC4TutorialRegistry* registry = native::TutorialRegistry())
            for (const auto& entry : registry->Items()) out.emplace_back(entry.first.c_str());
    }
    cRZString TutorialRegionDefaultDirName(int id) override {   // the tutorial registry's default region (a first start opens it)
        sc4::cSC4TutorialRegistry* registry = native::TutorialRegistry();
        return cRZString(registry ? registry->GetTutorialRegionDefaultDirName(id).c_str() : "");
    }
    // cSC4TutorialRegistry::GetItems (i386 0x0045262c): the region's items by its lower-cased directory name (every item
    // without a region).
    void TutorialItems(std::list<NationTutorialItem>& out, cISC4Region* region) override {
        sc4::cSC4TutorialRegistry* registry = native::TutorialRegistry();
        if (!registry) return;
        const auto add = [&](const std::list<sc4::cSC4TutorialRegistry::Item>& items) {
            for (const auto& item : items) { NationTutorialItem entry; entry.guid = item.guid; out.push_back(entry); }
        };
        if (!region) {
            for (const auto& entry : registry->Items()) add(entry.second);
            return;
        }
        const cIGZString* name = region->GetDirectoryName();
        cRZString lower(name ? name->ToChar() : "");
        lower.MakeLower();
        auto it = registry->Items().find(lower.ToChar());
        if (it != registry->Items().end()) add(it->second);
    }
    void SetTutorialActive(std::int32_t guid, bool active) override { native::SetTutorialActive(guid, active); }
    bool IsRegionScreenCurrent() override { return g_callbacks.isRegionScreenCurrent && g_callbacks.isRegionScreenCurrent(); }
    void DestroyCurrentScreen() override { if (g_callbacks.destroyCurrentScreen) g_callbacks.destroyCurrentScreen(); }
    void CreateRegionScreen() override { if (g_callbacks.createRegionScreen) g_callbacks.createRegionScreen(); }
    // cSC4Nation::GetEconomyModifier (i386 0x001e25ae): the simulator's start date and current date give the months the
    // economy curve reads, and a present city adds the tunable of its difficulty level.
    void SimStartDate(cIGZDate& out) override { sc4::cSC4Simulator::GetSimStartDateStatic(out); }
    cIGZDate* SimDate() override {
        sc4::cSC4Simulator* simulator = CitySimulator();
        return simulator ? const_cast<cGZDate*>(&simulator->GetSimDate()) : nullptr;
    }
    bool CityPresent() override { return HostCity() != nullptr; }
    int CityDifficultyLevel() override { sc4::cSC4City* city = HostCity(); return city ? static_cast<int>(city->GetDifficultyLevel()) : 0; }
    // ReadSimulatorTunableValues (i386 0x001e26ec): SL::spRM GetResource(key, cISCResExemplar 0xa52160f5) -> its property holder
    // (the economy curves per demand type and the difficulty tunables); one reference until ReleaseExemplar.
    sc4::cISCPropertyHolder* LoadExemplar(const cGZPersistResourceKey& key) override {
        void* raw = nullptr;
        if (!SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        auto* exemplar = static_cast<sc4::cISCResExemplar*>(raw);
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
    void AddNotification(cIGZMessageTarget2* target, std::uint32_t message) override { if (SL::spMS2) SL::spMS2->AddNotification(target, message); }
    void RemoveNotification(cIGZMessageTarget2* target, std::uint32_t message) override { if (SL::spMS2) SL::spMS2->RemoveNotification(target, message); }
    void DataDirectory(cIGZString& out) override { out.AssignFromCString(g_callbacks.dataDirectory.c_str()); }
    bool LanguageDirectoryName(cIGZString& out, std::uint32_t language) override { cIGZLanguageManager* lm = RZ::LM(); return lm && lm->GetLanguageDirectoryName(out, language); }   // RZ::LM() [15]
    // SC4ReadBinaryRecord(key, path): the tutorial city record copied out of the game's data to `path`; -1 when missing.
    int ReadBinaryRecord(const cGZPersistResourceKey& key, const cIGZString& path) override {
        return static_cast<int>(sc4::SC4ReadBinaryRecord(key, path));
    }
    bool ReadRegionalCity(const cIGZString& path, cISC4RegionalCity*& out) override { return ReadRegionalCityFile(path, out); }
    void CityPosition(cISC4RegionalCity* city, int& x, int& z) override { Concrete(city)->GetPosition(x, z); }
    void SetCitySaveFilePath(cISC4RegionalCity* city, const cIGZString& path) override { Concrete(city)->SetCitySaveFilePath(path); }
    std::int32_t CityTutorialGUID(cISC4RegionalCity* city) override { return Concrete(city)->GetTutorialGUID(); }
private:
    std::multimap<sc4::cISCPropertyHolder*, sc4::cISCResExemplar*> held_;   // one entry per acquire: the same exemplar may be held twice
} g_nationHost;


// ---- the neighbours simulator and its connections -----------------------------------------------------------------------------
// The region side of the city's border connections: the cities around this one (the region's cities by region cell), their saved
// connections and the cell conversions, so the neighbours simulator and the traffic simulator find the city and the connection on
// the other side. PARTIAL: the deal pass (power / water / garbage trades) runs on the simulator agent the neighbours simulator
// registers, but every budget / utility seam below answers neutrally, and no connection occupants are created or moved.
cISC4RegionalCity* RegionCity(int x, int z) {
    cISC4Region* region = g_app ? g_app->GetRegion() : nullptr;
    cRZAutoRefCount<cISC4RegionalCity>* entry = region ? region->GetCity(x, z) : nullptr;
    return entry ? entry->get() : nullptr;
}
int CurrentCellsX() { cISC4City* city = g_app ? g_app->GetCity() : nullptr; auto* live = LiveCity(city); return live ? live->CellCountX() : 0; }
int CurrentCellsZ() { cISC4City* city = g_app ? g_app->GetCity() : nullptr; auto* live = LiveCity(city); return live ? live->CellCountZ() : 0; }

class NeighborsHost final : public sc4::INeighborsHost {
    // the open city's component `c` as its recovered class (null when missing)
    template <class T> static T* Part(sc4::CityComponent c) { return CityPart<T>(HostCity(), c); }
    static sc4::cSC4Simulator* Simulator() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Simulator) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0x8695664e, &raw) || !raw) return nullptr;
        auto* simulator = static_cast<sc4::cSC4Simulator*>(static_cast<sc4::cISC4Simulator*>(raw));
        simulator->Release();   // the city keeps it
        return simulator;
    }

public:
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    cISC4City* City() override { return g_app ? g_app->GetCity() : nullptr; }
    cISC4RegionalCity* CurrentRegionalCity() override { return g_app ? g_app->GetRegionalCity() : nullptr; }
    sc4::cISCResExemplar* TuningExemplar() override {
        void* raw = nullptr;
        const cGZPersistResourceKey key{0x6534284a, 0x7a4a8458, 0x6a469021};
        return SL::spRM && SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) ? static_cast<sc4::cISCResExemplar*>(raw) : nullptr;
    }
    // neighbors.md 11.2: the month, day and idle agents, flags 2 (an established city only)
    void AddSimulatorAgent(cIGZMessageTarget2* agent, int interval, const char* name) override { AddCitySimulatorAgent(agent, interval, name, 2); }
    void RemoveSimulatorAgent(cIGZMessageTarget2* agent) override { RemoveCitySimulatorAgent(agent); }
    void SimDate(cIGZDate& out) override {
        if (sc4::cSC4Simulator* simulator = Simulator()) out.Copy(simulator->GetSimDate());
    }
    void PostMessage(std::uint32_t type, std::uint32_t data1, std::uint32_t data2, std::uint32_t data3, std::uint32_t data4,
                     cIGZUnknown* unknown) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetData1(data1);
        message->SetData2(data2);
        message->SetData3(data3);
        message->SetData4(data4);
        message->SetIGZUnknown(unknown);
        SL::spMS2->MessagePost(message, false);
        message->Release();
    }
    // a status report (neighbors.md 5.3): data1 = the status, the deal as the message object
    void PostDealStatusMessage(std::uint32_t status, cIGZUnknown* deal) override { PostMessage(sc4::kNeighborsMessageDealStatus, status, 0, 0, 0, deal); }
    cISC4RegionalCity* RegionCityAt(int x, int z) override { return RegionCity(x, z); }
    // the region (SL::spSC4 vslot 0x118) vslot 0x58 GetCity(x, z) then vslot 0x78 ReloadCity: the adjacent city's record is read
    // again from its save
    void ReloadCityAt(int x, int z) override {
        cISC4Region* region = g_app ? g_app->GetRegion() : nullptr;
        cRZAutoRefCount<cISC4RegionalCity>* entry = region ? region->GetCity(x, z) : nullptr;
        if (entry) region->ReloadCity(entry);
    }
    int CityCellCountX() override { return CurrentCellsX(); }
    int CityCellCountZ() override { return CurrentCellsZ(); }
    void CityCellCenterToPosition(int x, int z, float& outX, float& outZ) override { outX = (float(x) + 0.5f) * 16.0f; outZ = (float(z) + 0.5f) * 16.0f; }
    void CityPositionToCell(float x, float z, int& outX, int& outZ) override { outX = int(std::floor(x / 16.0f)); outZ = int(std::floor(z / 16.0f)); }
    // SL::spTerrain: GetMaxSurfaceLevel(cell) (the marker's height after a terrain change), GetAltitude(x, z) (at creation)
    static sc4::cSTETerrain* Terrain() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Terrain) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        serializable->Release();
        return static_cast<sc4::cSTETerrain*>(serializable);
    }
    float TerrainAltitudeAtCell(int x, int z) override {
        sc4::cSTETerrain* t = Terrain();
        return t && x >= 0 && z >= 0 ? t->GetMaxSurfaceLevel(std::uint32_t(x), std::uint32_t(z)) : 0.0f;
    }
    float TerrainAltitudeAtPosition(float x, float z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    // city 0x100 -> the history warehouse's RecordHistoryData
    void RecordHistory(std::uint32_t series, int value) override {
        if (auto* history = Part<sc4::cSC4HistoryWarehouse>(sc4::CityComponent::HistoryWarehouse)) history->RecordHistoryData(series, value);
    }
    // The budget simulator (i386 0x20 GetTotalFunds, 0x48 GetTotalMonthlyIncome; a department's 0x44 GetTotalExpenses; its line
    // item's 0x30 GetFullExpenses): false when the department (line item) does not exist.
    double BudgetTotal() override { auto* b = Part<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator); return b ? double(b->GetTotalFunds()) : 0.0; }
    double BudgetIncome() override { auto* b = Part<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator); return b ? double(b->GetTotalMonthlyIncome()) : 0.0; }
    bool BudgetLineItemAmount(std::uint32_t department, double& out) override {
        auto* b = Part<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator);
        sc4::cSC4DepartmentBudget* d = b ? b->GetDepartmentBudget(department) : nullptr;
        if (!d) return false;
        out = double(d->GetTotalExpenses());
        return true;
    }
    bool BudgetSubLineItemAmount(std::uint32_t department, std::uint32_t line, double& out) override {
        auto* b = Part<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator);
        sc4::cSC4DepartmentBudget* d = b ? b->GetDepartmentBudget(department) : nullptr;
        sc4::cSC4LineItem* item = d ? d->GetLineItem(line) : nullptr;
        if (!item) return false;
        out = double(item->GetFullExpenses());
        return true;
    }
    // power i386 0x38 GetMonthlyProduction / 0x34 (Windows 0x2c) the need of every consumer; plumbing 0x40 GetWaterProductionCapacity / GetWaterDemand
    int PowerCapacity() override { auto* p = Part<sc4::cSC4PowerSimulator>(sc4::CityComponent::PowerSimulator); return p ? int(p->GetMonthlyProduction()) : 0; }
    int PowerDemand() override { auto* p = Part<sc4::cSC4PowerSimulator>(sc4::CityComponent::PowerSimulator); return p ? int(p->GetPowerRequirement()) : 0; }
    int WaterCapacity() override { auto* p = Part<sc4::cSC4PlumbingSimulator>(sc4::CityComponent::PlumbingSimulator); return p ? int(p->GetWaterProductionCapacity()) : 0; }
    int WaterDemand() override { auto* p = Part<sc4::cSC4PlumbingSimulator>(sc4::CityComponent::PlumbingSimulator); return p ? int(p->GetWaterDemand()) : 0; }
    // the landfill developer's GetLandfillUsage (used, capacity): the deal pass reads capacity - used as the free space
    void LandfillRange(int& start, int& end) override { NativeLandfillUsage(start, end); }
    // pollution i386 0x84 incinerator capacity, 0x88 waste-to-energy capacity, 0xa0 recycled, 0x90 abducted, 0x94 produced
    int PollutionValue(int which) override {
        auto* p = Part<sc4::cSC4PollutionSimulator>(sc4::CityComponent::PollutionSimulator);
        if (!p) return 0;
        switch (which) {
            case 0: return int(p->GetMonthlyIncineratorCapacity());
            case 1: return int(p->GetMonthlyWasteToEnergyCapacity());
            case 2: return int(p->GetGarbageRecycledPrevMonth());
            case 3: return int(p->GetGarbageAbductedPrevMonth());
            case 4: return int(p->GetGarbageProducedPrevMonth());
            default: return 0;
        }
    }
    // The connection markers (spec neighbors.md 6.3 / 6.4; i386 0x00051e3c): the prop manager's CreateProp (i386 0x44), the
    // occupant's SetPosition, the prop's SetOrientation, bool properties, AddCityProp (0x58); GetCityProps (0x4c) and RemovePropA
    // (0x7c) find and remove them; the occupant manager's MoveOccupant (0x68) re-files a moved one.
    static sc4::cSC4PropManager* Props() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::PropManager) : nullptr;
        void* raw = nullptr;
        return object && object->QueryInterface(sc4::kGZIID_PlainObject, &raw) ? static_cast<sc4::cSC4PropManager*>(raw) : nullptr;
    }
    void OccupantsInRect(int x0, int z0, int x1, int z1, std::vector<sc4::cISC4Occupant*>& out) override {
        out.clear();
        sc4::cSC4PropManager* props = Props();
        if (!props) return;
        sc4::OccupantList list;
        const int rect[4] = {x0, z0, x1, z1};
        props->GetCityProps(list, rect);
        out.assign(list.begin(), list.end());   // each holds the reference GetCityProps took
    }
    void DeleteProp(sc4::cISC4Occupant* occupant) override { if (sc4::cSC4PropManager* props = Props(); props && occupant) props->RemovePropA(occupant); }
    bool CreateProp(std::uint32_t type, void** out) override {
        if (out) *out = nullptr;
        sc4::cSC4PropManager* props = Props();
        sc4::cSC4PropOccupant* prop = nullptr;
        if (!out || !props || !props->CreateProp(type, prop) || !prop) return false;
        *out = prop;
        return true;
    }
    void FinishProp(void* prop) override {
        sc4::cSC4PropManager* props = Props();
        if (!props || !prop) return;
        auto* marker = static_cast<sc4::cSC4PropOccupant*>(prop);
        const bool added = props->AddCityProp(marker);
        static const bool trace = std::getenv("SC4_NEIGHBORDEBUG") != nullptr;
        if (trace) {
            float p[3] = {0.0f, 0.0f, 0.0f};
            marker->GetPosition(p);
            std::fprintf(stderr, "neighbors: marker prop %08x at %.1f,%.1f,%.1f orientation %d %s\n", marker->GetType(), p[0], p[1], p[2],
                         marker->GetOrientation(), added ? "added" : "NOT ADDED");
        }
    }
    void SetPropPosition(void* prop, const float xyz[3]) override { static_cast<sc4::cSC4PropOccupant*>(prop)->SetPosition(xyz); }
    void SetPropEdgeFlags(void* prop, std::uint32_t flags) override { static_cast<sc4::cSC4PropOccupant*>(prop)->SetOrientation(static_cast<std::int32_t>(flags)); }
    // holder slot 0x30 AddProperty(id, uint32 1, false): 0xcaa46595 on every marker; pipes add 0xcaa45670 / 0xcaa45672, subways 0xcaa45670 / 0xcaa45671
    void AddPropConnectionProperties(void* prop, std::uint32_t type) override {
        sc4::cISCPropertyHolder* holder = static_cast<sc4::cSC4PropOccupant*>(prop)->AsPropertyHolder();
        if (!holder) return;
        holder->AddProperty(0xcaa46595, std::uint32_t{1}, false);
        if (type == 5 || type == 6) {
            holder->AddProperty(0xcaa45670, std::uint32_t{1}, false);
            holder->AddProperty(type == 5 ? 0xcaa45672 : 0xcaa45671, std::uint32_t{1}, false);
        }
    }
    void ReleaseProp(void* prop) override { if (prop) static_cast<sc4::cSC4PropOccupant*>(prop)->Release(); }
    void ReleaseOccupantList(std::vector<sc4::cISC4Occupant*>& list) override {
        for (sc4::cISC4Occupant* o : list) if (o) o->Release();
        list.clear();
    }
    void DeactivateOccupant(sc4::cISC4Occupant* occupant) override {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!occupant || !object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return;
        auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
        manager->MoveOccupant(occupant, true);
        manager->Release();
    }
    const sc4::cISCPropertyHolder* OccupantProperties(sc4::cISC4Occupant* occupant) override { return occupant ? occupant->AsPropertyHolder() : nullptr; }
    void OccupantPosition(sc4::cISC4Occupant* occupant, float& x, float& z) override {
        float p[3] = {0.0f, 0.0f, 0.0f};
        if (occupant) occupant->GetPosition(p);
        x = p[0];
        z = p[2];
    }
    void SetOccupantPosition(sc4::cISC4Occupant* occupant, const float xyz[3]) override { if (occupant) occupant->SetPosition(xyz); }
    std::uint32_t OccupantType(sc4::cISC4Occupant* occupant) override { return occupant ? occupant->GetType() : 0; }
    bool OccupantHasNetworkType(sc4::cISC4Occupant* occupant, std::uint32_t network) override {
        auto* piece = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
        return piece && piece->IsOfType(network);
    }
    bool OccupantIsPreview(sc4::cISC4Occupant* occupant) override {
        auto* pole = dynamic_cast<sc4::cSC4PowerPoleOccupant*>(occupant);
        return pole && pole->IsPreview();
    }
    void CityPosition(const cISC4RegionalCity* city, int& x, int& z) override { Concrete(city)->GetPosition(x, z); }
    void CitySize(const cISC4RegionalCity* city, int& w, int& h) override { Concrete(city)->GetCitySize(w, h); }
    bool CityEstablished(const cISC4RegionalCity* city) override { return Concrete(city)->GetEstablished(); }
    void CityName(const cISC4RegionalCity* city, cIGZString& out) override {
        cRZString name;
        Concrete(city)->GetCityName(name);
        out.AssignFromCString(name.ToChar());
    }
    double CityGetBudget(const cISC4RegionalCity* city) override { return Concrete(city)->GetBudget(); }
    void CitySetBudget(cISC4RegionalCity* city, double value) override { Concrete(city)->SetBudget(value); }
    void CitySetIncome(cISC4RegionalCity* city, double value) override { Concrete(city)->SetIncome(value); }
    sc4::cISC4NeighborConnection* CityFindConnection(const cISC4RegionalCity* city, int type, int x, int z) override {
        sc4::cISC4NeighborConnection* found = Concrete(city)->FindConnection(type, x, z);
        static const bool trace = std::getenv("SC4_TRAFFICDEBUG") != nullptr;
        if (trace) {
            NeighborConnectionList all;
            Concrete(city)->GetAllConnections(all);
            std::fprintf(stderr, "neighbours: other city has %zu connections; type %d at (%d,%d): %s", all.size(), type, x, z, found ? "found" : "none");
            for (auto& ref : all) {
                int cx = 0, cz = 0;
                ref->GetConnectionCell(cx, cz);
                std::fprintf(stderr, " [%u (%d,%d)]", ref->GetType(), cx, cz);
            }
            std::fprintf(stderr, "\n");
        }
        return found;
    }
    void CityAllConnections(const cISC4RegionalCity* city, sc4::ConnectionList& out) override { Concrete(city)->GetAllConnections(out); }
    void CityChangeSymmetricConnection(cISC4RegionalCity* city, sc4::cISC4NeighborConnection* connection, bool add) override {
        if (city) Concrete(city)->ChangeSymmetricConnection(connection, add);
    }
    // The region city's own deal list (cSC4RegionalCity vslots 0x220 / 0x228 / 0x230).
    void CityUpdateLocalDeals(cISC4RegionalCity* city) override { if (city) Concrete(city)->UpdateLocalDeals(); }
    void CitySetLocalDeals(cISC4RegionalCity* city, const sc4::DealList& deals) override {
        if (!city) return;
        NeighborDealList copy(deals.begin(), deals.end());
        Concrete(city)->SetLocalDeals(copy);
    }
    void CityGetLocalDeals(cISC4RegionalCity* city, sc4::DealList& out) override {
        if (!city) return;
        NeighborDealList deals;
        Concrete(city)->GetLocalDeals(deals);
        out.assign(deals.begin(), deals.end());
    }
    // The regional city's commodity record (cSC4RegionalCity vslots 0x1b0..0x1f8) and its import / export pass (0x238).
    void CityUpdateImportExport(cISC4RegionalCity* city) override { if (city) Concrete(city)->UpdateImportExport(); }
    double CityGetExported(const cISC4RegionalCity* city, int c) override { return Concrete(city)->GetExported(c); }
    void CitySetExported(cISC4RegionalCity* city, int c, double v) override { Concrete(city)->SetExported(c, v); }
    double CityGetImported(const cISC4RegionalCity* city, int c) override { return Concrete(city)->GetImported(c); }
    void CitySetImported(cISC4RegionalCity* city, int c, double v) override { Concrete(city)->SetImported(c, v); }
    double CityGetProduced(const cISC4RegionalCity* city, int c) override { return Concrete(city)->GetProduced(c); }
    void CitySetProduced(cISC4RegionalCity* city, int c, double v) override { Concrete(city)->SetProduced(c, v); }
    double CityGetDemanded(const cISC4RegionalCity* city, int c) override { return Concrete(city)->GetDemanded(c); }
    void CitySetDemanded(cISC4RegionalCity* city, int c, double v) override { Concrete(city)->SetDemanded(c, v); }
    double CityGetCostPerUnit(const cISC4RegionalCity* city, int c) override { return Concrete(city)->GetCostPerUnit(c); }
    void CitySetCostPerUnit(cISC4RegionalCity* city, int c, double v) override { Concrete(city)->SetCostPerUnit(c, v); }
    // i386 0x0004ce32: title, the format Sprintf'd with the neighbor's name (else the default name string), no OK / cancel text
    bool ConfirmationDialog(std::uint32_t titleId, std::uint32_t formatId, std::uint32_t defaultNameId, const cIGZString* name) override {
        sc4::cSLString title(0x6a231eaa, titleId, true), format(0x6a231eaa, formatId, true), fallback(0x6a231eaa, defaultNameId, true);
        cRZString text;
        text.Sprintf(format.ToChar(), name ? name->ToChar() : fallback.ToChar());
        return nSC4UI::GenericConfirmationDialog(title, text, nullptr, nullptr);
    }
} g_neighborsHost;

class ConnectionHost final : public sc4::INeighborConnectionHost {
public:
    int CityCellsX() override { return CurrentCellsX(); }
    int CityCellsZ() override { return CurrentCellsZ(); }
    bool CityEntryAtCell(int x, int z, void*& city) override {
        city = RegionCity(x, z);
        return city != nullptr;
    }
    void ConvertConnectionCell(int x, int z, int& outX, int& outZ, void* regionalCity) override {
        sc4::cSC4NeighborsSimulator::ConvertConnectionCellToNeighboringRegionCell(x, z, outX, outZ, static_cast<cISC4RegionalCity*>(regionalCity));
    }
    sc4::cISCPropertyHolder* OtherSideProperties(sc4::cISC4NeighborConnection* connection) override {
        auto* neighbors = CityPart<sc4::cSC4NeighborsSimulator>(HostCity(), sc4::CityComponent::NeighborsSimulator);
        sc4::cISC4NeighborConnection* other = neighbors ? neighbors->FindConnectionOnOtherSide(connection) : nullptr;
        auto* concrete = other ? dynamic_cast<sc4::cSC4NeighborConnection*>(other) : nullptr;
        return concrete ? static_cast<sc4::cISCPropertyHolder*>(static_cast<sc4::cSCPropertyHolder*>(concrete)) : nullptr;
    }
} g_connectionHost;

// cSC4NeighborDeal's services: which city a region cell holds (a deal finds the city on each side of it this way; a clone whose cells
// hold no city is cancelled), the current regional city and the city's funds.
class DealHost final : public sc4::INeighborDealHost {
public:
    bool CityHasBudget() override { return Budget() != nullptr; }
    // cSC4NeighborDeal::UpdateCost: the CURRENT city's neighbors simulator prices the deal (neighbors.md 8.1, vslot 0x118
    // GetDealCost(type, amount, the city on the other side)). Without a city or simulator the original crashes; 0 here (the deal
    // then costs 1).
    double DealCost(double amount, std::uint32_t type, void* otherCity) override {
        sc4::cSC4City* city = HostCity();
        auto* neighbors = city ? dynamic_cast<sc4::cSC4NeighborsSimulator*>(city->GetComponent(sc4::CityComponent::NeighborsSimulator)) : nullptr;
        return neighbors ? neighbors->GetDealCost(type, amount, static_cast<const cISC4RegionalCity*>(otherCity)) : 0.0;
    }
    bool CityEntryAtCell(int x, int z, void*& city) override {
        city = RegionCity(x, z);
        return city != nullptr;
    }
    void* CurrentCity() override { return NativeCurrentRegionalCity(); }
    double CurrentCityFunds() override { sc4::cSC4BudgetSimulator* b = Budget(); return b ? double(b->GetTotalFunds()) : 0.0; }
    // sReportDealStatus<cSC4NeighborDeal>(post, status, deal) (Windows 0x006cf5c0): 0xea418d8f with data1 = status, 0 from all
    // three setters, and the deal as its object. SetAmount (0x006cf960) sends it at once; UpdateCost (0x006cf9c0) and
    // SetFlags (0x006cfa50) post it.
    void ReportDealStatus(bool post, sc4::cSC4NeighborDeal* deal) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(sc4::kNeighborsMessageDealStatus);
        message->SetData1(0);
        message->SetIGZUnknown(static_cast<cIGZUnknown*>(static_cast<sc4::cISC4NeighborDeal*>(deal)));
        if (post) SL::spMS2->MessagePost(message, false);
        else SL::spMS2->MessageSend(message);
        message->Release();
    }
    double CurrentRegionalCityBudget() override {
        cISC4RegionalCity* city = NativeCurrentRegionalCity();
        return city ? Concrete(city)->GetBudget() : 0.0;
    }
    bool HasSuitableConnection(std::uint32_t type, void* city) override {
        sc4::cSC4NeighborsSimulator* neighbors = NeighborsSim();
        return neighbors && neighbors->FindConnectionSuitableForDeal(type, static_cast<const cISC4RegionalCity*>(city)) != nullptr;
    }
private:
    static sc4::cSC4BudgetSimulator* Budget() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::BudgetSimulator) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        serializable->Release();
        return serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4BudgetSimulator ? static_cast<sc4::cSC4BudgetSimulator*>(serializable) : nullptr;
    }
} g_dealHost;

}  // namespace

cISC4RegionalCity* NativeCurrentRegionalCity() { return g_app ? g_app->GetRegionalCity() : nullptr; }

// SL::spNeighborsSim vslot 0x7c MarkDealsDirty: the simulators that change what the neighbor deals carry ask for a recount.
void NativeMarkNeighborDealsDirty() {
    if (sc4::cSC4NeighborsSimulator* neighbors = NeighborsSim()) neighbors->MarkDealsDirty();
}

void InstallNeighborHosts() {
    sc4::SetNeighborsHost(&g_neighborsHost);
    sc4::SetNeighborConnectionHost(&g_connectionHost);
    sc4::SetNeighborDealHost(&g_dealHost);
}

namespace {
}  // namespace

void InstallRegionServices(cSC4App& app, const RegionCallbacks& callbacks) {
    g_app = &app;
    // cSC4App::GetRegion (i386 0x005ee07a): the nation's active region (nation slot 8).
    app.SetNationRegionSource(+[](cISC4Nation* nation) -> cISC4Region* { return nation ? nation->GetActiveRegion() : nullptr; });
    g_callbacks = callbacks;
    SetNationHost(&g_nationHost);
    SetRegionHost(&g_regionHost);
    SetRegionalCityHost(&g_cityHost);
    // The connections' cell conversion is cSC4NeighborsSimulator's static in the original, needed on the region screen too
    // (an imported city's SetPosition repairs its connections), not only once a city's simulators are up.
    sc4::SetNeighborConnectionHost(&g_connectionHost);
    // The snapshot frame and album: the region screen's snapshot button needs them before any city has loaded.
    InstallSnapshotHost();
    InstallLoadHeightFieldHost(&app);   // the load-height-field dialog (MakeWholeRegion, the establish dialog's button)
    auto& services = sc4::GetSaveGameServices();
    services.createCitySegment = []() -> cIGZPersistDBSegment* {
        auto* segment = new sc4::cSC4DBSegment();
        segment->AddRef();
        return segment->AsIGZPersistDBSegment();
    };
    services.createRegionalCity = []() -> cISC4RegionalCity* {
        auto* city = new cSC4RegionalCity(&g_cityHost);
        city->AddRef();
        return city;
    };
}

// kit command `neighbors`: the open city's deals (type, amount, cost, flags) and its regional commodity record (power, water,
// garbage), after the neighbors simulator refreshed it (UpdateCommodityStats); with `propose`, the deals ProposeDeals would offer.
void NativeNeighborsReport(bool propose) {
    sc4::cSC4City* city = HostCity();
    auto* neighbors = city ? CityPart<sc4::cSC4NeighborsSimulator>(city, sc4::CityComponent::NeighborsSimulator) : nullptr;
    if (!neighbors) { std::printf("neighbors: no simulator\n"); return; }
    neighbors->UpdateCommodityStats(city);
    sc4::DealList deals;
    neighbors->FindDealsAll(deals);
    std::printf("neighbors: %zu deals\n", deals.size());
    for (auto& deal : deals)
        if (deal) std::printf("neighbors deal %08x amount %d cost %lld flags %08x\n", deal->GetType(), deal->GetAmount(),
                              static_cast<long long>(deal->GetCost()), deal->GetFlags());
    if (cISC4RegionalCity* current = g_app ? g_app->GetRegionalCity() : nullptr) {
        auto* r = Concrete(current);
        for (int c = 1; c <= 3; ++c)
            std::printf("neighbors commodity %d produced %.0f demanded %.0f imported %.0f exported %.0f price %g budget %.0f\n", c, r->GetProduced(c),
                        r->GetDemanded(c), r->GetImported(c), r->GetExported(c), r->GetCostPerUnit(c), r->GetBudget());
    }
    if (propose) {
        sc4::DealList offers;
        neighbors->ProposeDeals(offers, false);
        std::printf("neighbors: %zu proposals\n", offers.size());
        for (auto& deal : offers) if (deal) std::printf("neighbors proposal %08x cost %lld\n", deal->GetType(), static_cast<long long>(deal->GetCost()));
    }
}

cISC4Nation* CreateNation(cSC4App& app) {
    auto* nation = new cSC4Nation();
    nation->AddRef();
    app.SetNation(nation);   // before Init: the first start moves the tutorial cities, and their save path comes from the app's active region
    nation->Init();
    return nation;
}

}  // namespace native
