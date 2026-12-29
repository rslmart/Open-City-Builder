// memo.submenus.dll written natively (sc4/Submenus.cpp): a toolbar button's submenu layers, the duplicate / hidden item filter
// and the building sorting of the top-level menus.
#include <cstdio>
#include <set>
#include <vector>

#include "sc4/DllMods.h"
#include "sc4/Exemplar.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/Submenus.h"

using namespace sc4;

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

cSCResExemplar* Building(std::vector<std::uint32_t> groups) {
    auto* exemplar = new cSCResExemplar();
    exemplar->AddRef();
    cSCPropertyHelp::SetPropertyValue(exemplar->AsISCPropertyHolder(), 0xaa1dd396, groups);
    return exemplar;
}
}  // namespace

int main() {
    static native::DllMods mods;
    mods.submenus = true;
    native::g_dllModsHook = +[] { return static_cast<const native::DllMods*>(&mods); };
    CHECK(submenus::On());
    submenus::BeginCityInit(false);   // no resource manager: only the toolbar buttons are reachable
    submenus::FinishCityInit();

    // ---- getMenuLayer: the toolbar button walks back up its submenu layers ------------------------------------------------
    constexpr std::uint32_t kPolice = 0x37, kA = 0x11111111, kB = 0x22222222;
    CHECK(submenus::ReopenLayer(0, kPolice) == kPolice);           // nothing stored: the toolbar menu itself
    submenus::StoreMenuLayer(kPolice, kA);
    submenus::StoreMenuLayer(kPolice, kB);
    submenus::StoreMenuLayer(kPolice, kB);                         // the same top is not stored twice
    CHECK(submenus::ReopenLayer(0, kPolice) == kB);                // closed menu: the newest layer again
    CHECK(submenus::ReopenLayer(kB, kPolice) == kA);               // that layer open: its parent
    CHECK(submenus::ReopenLayer(kA, kPolice) == kPolice);          // then the toolbar menu
    CHECK(submenus::ReopenLayer(kPolice, kPolice) == 0);           // the toolbar menu open: close it
    CHECK(submenus::ReopenLayer(0x35, 0x40) == 0x40);              // another tree: the button as pressed

    // ---- the item filter: a second exemplar with the same instance is left out, except NAM's controller marker -------------
    std::set<std::uint32_t> seen, next;
    CHECK(!submenus::DiscardItem(0x1234, seen));
    CHECK(submenus::DiscardItem(0x1234, seen));
    CHECK(!submenus::DiscardItem(0x6a47ffff, seen) && !submenus::DiscardItem(0x6a47ffff, seen));
    CHECK(!submenus::DiscardItem(0x1234, next));                   // each list starts empty

    // ---- the top-level sorting (no submenus installed): power and reward by rule, garbage by the occupant groups ----------
    cSCResExemplar* plant = Building({0x1400});
    cSCResExemplar* park = Building({0x1006});
    const auto inMenu = [](cSCResExemplar* b) { return submenus::BuildingInMenu(b->AsISCPropertyHolder(), submenus::TakeRequest()); };
    const auto unhidden = [&] { return submenus::UnhideInSubmenu(park->AsISCPropertyHolder(), submenus::TakeRequest()); };
    submenus::Current().lastVirtualButton = 0x35;
    CHECK(inMenu(plant) == 1);
    CHECK(inMenu(park) == 0);
    submenus::Current().lastVirtualButton = 0x40;
    CHECK(inMenu(plant) == 2);
    submenus::Current().lastVirtualButton = 0x3;
    CHECK(inMenu(park) == 1);
    // a submenu no toolbar button reaches holds nothing
    submenus::Current().lastVirtualButton = submenus::kVirtualSubmenuButton;
    submenus::Current().occupantGroup = 0x4b465151;   // dirty energy
    CHECK(inMenu(plant) == 0);
    // a locked reward marked Item Button Class 8 is shown inside a submenu only
    cSCPropertyHelp::SetPropertyValue(park->AsISCPropertyHolder(), submenus::kItemButtonClassProp, submenus::kClassBuildingUnhide);
    CHECK(unhidden());
    submenus::Current().lastVirtualButton = 0x3;
    CHECK(!unhidden());
    // a list made later answers for the state at the click: a later click's is not read, and its submenu buttons are its own
    submenus::Current().lastVirtualButton = 0x35;
    submenus::Current().buttonForCreateMenu = 0x35;
    const submenus::Request asked = submenus::TakeRequest();
    CHECK(asked.parent == 0x35 && submenus::Current().buttonForCreateMenu == 0);
    submenus::Current().lastVirtualButton = submenus::kVirtualSubmenuButton;
    submenus::Current().occupantGroup = 0x3;
    CHECK(submenus::BuildingInMenu(plant->AsISCPropertyHolder(), asked) == 1 && !submenus::UnhideInSubmenu(park->AsISCPropertyHolder(), asked));
    submenus::Current().buttonForCreateMenu = submenus::kVirtualSubmenuButton;
    const submenus::Request nested = submenus::TakeRequest();   // a submenu's: the open one is its menu, group and buttons' parent
    CHECK(nested.nested && nested.menu == 0x3 && nested.group == 0x3 && nested.parent == 0x3);
    // ours (the "Pick" key): in some menu by the mod's rules: a toolbar's, or the one that the building names; else its groups are left to say
    cSCResExemplar* own = Building({0x9999});
    CHECK(submenus::InAnyMenu(plant->AsISCPropertyHolder()) && !submenus::InAnyMenu(own->AsISCPropertyHolder()));
    cSCPropertyHelp::SetPropertyValue(own->AsISCPropertyHolder(), 0xaa1dd399, std::vector<std::uint32_t>{0x35});
    CHECK(submenus::InAnyMenu(own->AsISCPropertyHolder()));
    own->Release();
    plant->Release();
    park->Release();

    native::g_dllModsHook = nullptr;
    CHECK(!submenus::On());
    std::printf(failures == 0 ? "sc4_submenus_test: ok\n" : "sc4_submenus_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
