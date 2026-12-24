// The civic building menus and the place-lot tool's services on the native application.
#pragma once
#include <string>
#include <cstdint>
#include <map>
#include <set>
#include <unordered_set>
#include <vector>

class cIGZUnknown;
namespace sc4 { class cISCResExemplar; class cISC4CatalogItem; class cSC4View3DWin; class IPlaceLotChooser; class IPlaceLotFilter; struct BuildingRow; }
namespace sc4::submenus { struct Request; }

namespace native {

// cSC4View3DWin::AddBuildingsToItemList (Mac i386 0x5228aa): one catalog item per plopped building type whose occupant groups
// meet `include` and miss `exclude`, here as its values (the view makes the items). `rewardsUnlocked` is the view's +0x456 byte (the reward
// cheat). With the city.
std::vector<sc4::BuildingRow> BuildingRows(const std::set<std::uint32_t>& include, const std::set<std::uint32_t>& exclude, bool rewardsUnlocked,
                                           const sc4::submenus::Request& request);

// cSC4View3DWin::AddAutomataToItemList (Mac i386 0x0052108e): one catalog item (type 0x0bb2e43e, id = exemplar instance) per
// exemplar record of `manager` (a city's vehicle / aircraft / watercraft manager component) that carries property 0x8bbd735e
// and has a name. Its icon depends on whether the city situation manager offers the record's group; it is enabled while a
// building of the group stands (enabled items have no description). Nothing without a city situation manager.
void AddAutomataToItemList(cIGZUnknown* manager, std::multimap<int, sc4::cISC4CatalogItem*>& items);

// The exemplar records of an automata manager component (cSC4AutomataManager vslot 0x70 GetExemplarData), each with its default
// group and the manager's GetSourceBuildingCountForAutomataGroup (vslot 0x94) for it; false when `manager` is not one
// (NativeAutomataManagerHost.cpp). The exemplars are borrowed.
struct NativeAutomataRecord {
    sc4::cISCResExemplar* exemplar = nullptr;
    std::uint32_t defaultGroup = 0;
    std::uint32_t sourceBuildings = 0;
};
bool NativeAutomataRecordsOf(cIGZUnknown* manager, std::vector<NativeAutomataRecord>& out);

// Kit verb placelot: the place-lot tool of a lot configuration (or, given "b:ID", the first lot configuration holding that
// building type) made current on the view, then its own CanPlaceLot and PlaceLot at the cell's centre with a facing. No input
// events; prints the outcome.
void NativePlaceLotAt(const std::string& id, int x, int z, int facing, int x1 = -1, int z1 = -1);   // x1, z1: search to there

// The IPlaceLotHost the place-lot tool runs on (replaces the city-load stub).
void InstallPlaceLotHost(sc4::cSC4View3DWin& view);

// The LotPlop / BuildingPlop cheats' pieces of the place-lot tool (NativePlaceLotChooser.cpp): the two modal pick dialogs, the
// two lot configuration filters Init builds (cSC4LotConfigurationFilterMonopoly when no building type is given, else
// cSC4LotConfigurationFilterByBuildingType; one reference) and the manager's GetLotConfigurationIDsByFilter through them.
sc4::IPlaceLotChooser* NativePlaceLotChooser();
sc4::IPlaceLotFilter* NativeCreatePlopFilter(bool isReward, std::uint32_t buildingType);
int NativeLotConfigurationIDsByFilter(std::unordered_set<std::uint32_t>& out, sc4::IPlaceLotFilter* filter);

}  // namespace native
