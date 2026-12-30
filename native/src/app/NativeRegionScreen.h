// The host of the region screen (IRegionScreenHost) and the view host of the region map (IRegionViewHost) for the native
// application: the screen's services over the real nation / region / regional-city objects (NativeRegion), the region screen's
// renderer (the regional terrain view and the map's tiled canvas), and the adapters between the three descriptions of a city the recovered classes use
// (the screen's IRegionalCity, the view's IRegionCityView and the record cSC4RegionalCity).
#pragma once
#include "platform/Hook.h"
#include <functional>
#include <string>

#include "rz/cRZAutoRefCount.h"
#include "sc4/ISC4RegionalCity.h"

#include "app/NativeGraphics.h"
#include "sc4/WinRegionScreen.h"
#include "sc4/WinRegionView.h"
#include "sc4/TutorialRegistry.h"

class cSC4App;

class cISCLua;
namespace native {

struct RegionScreenServices {
    cSC4App* app = nullptr;
    Graphics* graphics = nullptr;
    gd::cIGZGDriver* driver = nullptr;   // the region renderer's driver (the graphic system's)
    cIGZWin* (*createWindowFromScript)(const cGZPersistResourceKey&, cIGZWin*, std::uint32_t) = nullptr;
    platform::Hook<"RegionScreenServices::loadBitmap", cGZBuffer*(std::uint32_t group, std::uint32_t instance)> loadBitmap;
    platform::Hook<"RegionScreenServices::loadCity", bool(const std::string& path, cRZAutoRefCount<cISC4RegionalCity>* holder)> loadCity;   // loads a city file and enters it
    // A tile with no city file yet (a region made from config.bmp alone, or a new 512x512 tile): a new flat city for the regional
    // city (cSC4App::RequestNewCity), entered.
    platform::Hook<"RegionScreenServices::newCity", bool(cRZAutoRefCount<cISC4RegionalCity>* holder)> newCity;

};

// Installs both hosts (sc4::SetRegionScreenHost / SetRegionViewHost).
void InstallRegionScreenHost(const RegionScreenServices& services);

// Logs which region is open: its name, how many of its cities are founded, their airports and seaports (platform::LogStep).
void LogActiveRegion();

// The tutorial registry (SL::spSC4 vslot 0x178), read from tutorial_registry.lua on first use with the app's Lua; the finished
// tutorials come from the preferences (+0xf34). Null when the script cannot be run.
sc4::cSC4TutorialRegistry* TutorialRegistry();
// cSC4TutorialRegistry::SetLua: the registry read again from `lua` (a city's scripts); false when nothing changed.
bool SetTutorialRegistryLua(cISCLua* lua);
// cSC4TutorialRegistry::SetActive plus the preferences save the original does after it (spSC4 vslot 0x44).
void SetTutorialActive(int guid, bool active);

}  // namespace native
