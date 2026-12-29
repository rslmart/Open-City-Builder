// The civic building menus and the place-lot tool's services on the native application.
#pragma once
#include <string>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <unordered_set>
#include <vector>

class cIGZUnknown;
namespace sc4 { class cISCResExemplar; class cSC4View3DWin; class IPlaceLotChooser; class IPlaceLotFilter; struct BuildingRow; struct Picked; struct SearchRead; }
namespace sc4::submenus { struct Request; }

namespace native {

// cSC4View3DWin::AddBuildingsToItemList (Mac i386 0x5228aa): one catalog item per plopped building type whose occupant groups
// meet `include` and miss `exclude`, here as its values (the view makes the items). `rewardsUnlocked` is the view's +0x456 byte (the reward
// cheat). With the city.
std::vector<sc4::BuildingRow> BuildingRows(const std::set<std::uint32_t>& include, const std::set<std::uint32_t>& exclude, bool rewardsUnlocked,
                                           const sc4::submenus::Request& request);

// Ours, "Search": the next part, about 10 ms' worth, of what the building menus together list (sc4::kBuildingMenus, and every submenu of
// memo.submenus), each building once. `ordinanceOn`: whether an ordinance that leaves buildings out of a menu is on. With the city.
void SearchRows(sc4::SearchRead& read, bool rewardsUnlocked, const std::function<bool(std::uint32_t)>& ordinanceOn);
// ... and of one building type: its row as they have it now, none when they leave it out (the "Pick" key; type 0: none).
std::vector<sc4::BuildingRow> RowOfBuilding(std::uint32_t type, bool rewardsUnlocked, const std::function<bool(std::uint32_t)>& ordinanceOn);

// cSC4View3DWin::AddAutomataToItemList (Mac i386 0x0052108e): one catalog item (id = exemplar instance), here as its values, per
// exemplar record of `manager` (a city's vehicle / aircraft / watercraft manager component) that carries property 0x8bbd735e
// and has a name. Its icon depends on whether the city situation manager offers the record's group; it is enabled while a
// building of the group stands (enabled items have no description). Nothing without a city situation manager. With the city.
std::vector<sc4::BuildingRow> VehicleRows(cIGZUnknown* manager);
// Ours, the "Pick" key (NativeQuery.cpp): the query tool's look-up at this place of the city view, and a lot's row of the menus. The city's owner.
sc4::Picked PickedAt(int x, int y, bool rewardsUnlocked, const std::function<bool(std::uint32_t)>& ordinanceOn);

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
