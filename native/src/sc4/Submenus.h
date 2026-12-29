// Submenus — memo.submenus.dll (2.1.2, LGPL-3.0 source read, not copied) written natively (phase 11c): with the DLL file at the
// top of a Plugins folder, a catalog item exemplar whose Item Button Class (0x8a2602cc) is 1 becomes a submenu button inside the
// menu named by its Item Submenu Parent ID (0x8a2602ca); clicking it opens a catalog of the buildings, networks and flora that
// name the submenu (or that its rules sort into it), and the menu's toolbar button walks back up. The DLL also drops duplicate
// catalog items and replaces a missing building icon with the "missing thumb" icon. On Windows each piece is a patch inside the
// city view's menu functions; here those functions ask this module (cSC4View3DWin, nSC4UI::CreateCatalogItemList,
// cSC4WinCatalogView, the building catalog list).
#pragma once

#include <cstdint>
#include <set>

#include "sc4/DllMods.h"

class cIGZWin;

namespace sc4 {

class cISCPropertyHolder;

namespace submenus {

constexpr std::uint32_t kSubmenuItemType = 0x9ab38dac;          // a submenu button's catalog item type
constexpr std::uint32_t kVirtualSubmenuButton = 0x9a6c1235;     // the button id a submenu click is sent as
constexpr std::uint32_t kTransportExtraMin = 0x9a6c1200, kTransportExtraMax = 0x9a6c12ff;   // sent on to DoTransportMenu
constexpr std::uint32_t kItemButtonClassProp = 0x8a2602cc;
constexpr std::uint32_t kItemSubmenuParentProp = 0x8a2602ca;
constexpr std::uint32_t kItemButtonIdProp = 0x8a2602bb;
constexpr std::uint32_t kClassSubmenu = 1, kClassNetwork = 2, kClassFlora = 4, kClassBuildingUnhide = 8;
constexpr std::uint32_t kToolPlopNetwork = 0x4a2b2467, kToolPlopFlora = 0xea5ad08d;
constexpr std::uint32_t kMiscCatalogGroup = 0x2a3858e4, kFloraGroup = 0xe83e0437;
constexpr std::uint32_t kFloraButton = 0x4a22ea06, kRewardButton = 0x34;

inline bool On() { return native::DllModsOn().submenus; }   // memo.submenus.dll in a Plugins folder

// The city's submenus (the DLL's PostCityInit): every submenu button and network / flora item exemplar, then (NoteBuilding for
// each building type) the buildings, then which submenus are reachable from a toolbar button and which are empty.
void BeginCityInit(bool tutorial);
void NoteBuilding(cISCPropertyHolder* building);
void FinishCityInit();

// The menu state the DLL keeps in globals.
struct State {
    cIGZWin* lastTarget = nullptr;          // the window of the last toolbar button a catalog was opened from
    std::uint32_t lastPhysicalButton = 0;   // that button
    std::uint32_t lastVirtualButton = 0;    // the last menu button (or kVirtualSubmenuButton)
    std::uint32_t occupantGroup = 0;        // the open submenu
    std::uint32_t buttonForCreateMenu = 0;  // the button the next building / catalog menu adds submenu buttons for
};
inline State& Current() {
    static State state;
    return state;
}
inline bool Nested() { return Current().lastVirtualButton == kVirtualSubmenuButton; }   // the menu being built is a submenu

// What a building menu's list needs of the state, by value, as it stands at the click: the list of buildings may be made elsewhere and later
// (built-in mod "simthread"), and reads none of the state then.
struct Request {
    std::uint32_t menu = 0;     // the menu the buildings are asked about: the open submenu, else the menu's button
    bool nested = false;        // it is a submenu
    std::uint32_t group = 0;    // the open submenu, whose flora and network items a submenu's list has
    std::uint32_t button = 0;   // the toolbar button it was opened from
    std::uint32_t parent = 0;   // the menu whose submenu buttons the list gets; 0: none
};
Request TakeRequest();   // takes State::buttonForCreateMenu; empty with the mod off

// HandleButtonActivated's reopen: a toolbar button press is turned into the submenu it last showed (or its parent while that
// submenu is open). Returns the submenu to open, or 0 to keep the press as it is.
std::uint32_t ReopenLayer(std::uint32_t openMenu, std::uint32_t button);
// DoTransportMenu's submenu branch: the submenu becomes the newest layer of its toolbar button.
void StoreMenuLayer(std::uint32_t button, std::uint32_t group);
// The menu frame image of a submenu opened from that toolbar button (submenu-essentials.dat's colored frames when present).
std::uint32_t FrameImageFor(std::uint32_t physicalButton);
// The toolbar buttons whose submenus list network items.
bool IsTransportButton(std::uint32_t button);

// AddBuildingsToItemList: 0 = not in this menu, 1 = in it, 2 = the menu's own occupant-group rules decide.
int BuildingInMenu(cISCPropertyHolder* building, const Request& request);
// Ours (the "Pick" and "Search" keys): a menu or submenu lists it by the mod's own rules, whatever its vanilla occupant groups are.
bool InAnyMenu(cISCPropertyHolder* building, bool submenusOnly = false);
// A locked reward building marked Item Button Class 8 is shown in a submenu.
bool UnhideInSubmenu(cISCPropertyHolder* building, const Request& request);
// The building's icon, or the missing-thumb icon when the icon image does not exist.
std::uint32_t IconOrMissing(std::uint32_t icon);

// CreateCatalogItemList: whether this exemplar instance is left out (a duplicate of one the list has seen, or an empty submenu's
// button); whether a flora item sits in a submenu no toolbar button reaches (it stays in the top menu).
bool DiscardItem(std::uint32_t instance, std::set<std::uint32_t>& seen);
bool NonReachableFlora(cISCPropertyHolder* item);

}  // namespace submenus
}  // namespace sc4
