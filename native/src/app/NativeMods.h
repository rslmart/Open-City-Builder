// NativeMods — the built-in mods (phase 11): fixes the community made as plugin files, offered as check boxes in a Mods
// window reached from the Play Options dialog. Not game code: the window is the Play Options dialog's own script, re-laid
// at run time from the player's game data, and each mod is the same set of exemplar properties its plugin file changes,
// written into a packed file of our own that is registered before the plugin folders (a player's own plugins still win).
// Out of the box every mod is off: the game is the shipped one.
#pragma once

#include <cstdint>
#include <vector>

#include "gz/cGZPersistResourceKey.h"

namespace native {

// Installs the UI script hook (the Play Options dialog's Mods button, the Mods window's script) and the resource hook
// (the packed file of the mods that are on). Call before the app sets up its resources.
void InstallBuiltinMods();

// Runs the Mods window (modal), from the Play Options dialog's Mods button.
void RunModsDialog();

// Whether the player turned a built-in mod on (and the mod it needs, if any), for the mods that change the game's code
// rather than its exemplars. Read from mods.conf once, again after the Mods window saves. `cells`: the city's width, for a mod
// that is on by itself in large cities.
bool BuiltinModOn(const char* key, int cells = 0);
bool ModernBaseOn();   // "modernbase=1" in mods.conf, as it was at the start: not in the Mods window yet, whose save drops it

// The two cheats the simulation asks about for every lot and cell, kept as flags like the original's own cheat flags. Read again
// after the Mods window saves.
struct BuildingCheats {
    bool read = false;
    bool noWater = false;
    bool noPower = false;
};
const BuildingCheats& ChosenBuildingCheats();

// Whether a built-in mod that is on changes the pairs a city's saved totals count buildings by (mods::PairChanges); and those of
// one property of a building exemplar without such mods.
// False: none changes this building (a player's plugin may supply its numbers). Known limit: a player's plugin for a building that is
// added, exchanged or removed between two loads leaves the building's old contribution in the totals.
bool NativeModsChangePairs();
// Realistic City's slider, as the game started with it. A city founded without it keeps the game's capacities and gets only the slider's
// demand links; which one the open city is, is settled before its components' Init (NativeDemandHost.cpp). True: the answer changed.
bool NativeSliderOn();
bool NativeKeepsGameCapacities();
bool NativeSetOldCity(bool foundedWithoutSlider);
bool NativeCountLowerOn();   // Realistic City's setting realistic.countlower (sc4/TrafficSimulator.h CountLowerJobs)
float NativeTruckWeight();   // realistic.truckweight, road load per truck
float NativeParkingMinutes();   // its setting realistic.parking=MINUTES (sc4/Parking.h); 0: none
float NativeShoppers();      // realistic.shoppers, shopping trips for ten drivers; 0: none
int NativeShopGroups();      // realistic.shopgroups; 0: by the city's size
int NativeSpareLimit();      // Realistic City's setting realistic.sparelimit, percent (sc4/Lot.h ILotHost::SpareLimit)
float NativeSlowCarFloor();   // its settings realistic.slowcars and realistic.slowfloor: the least share of its speed a car keeps; < 0: not slowed
// Its further rules for those homes, each on unless its setting is 0, and only with a spare limit above 0
enum SpareRule : unsigned { kSecondSearch = 1, kFailedFirst = 2, kUnnumbered = 4 };
unsigned NativeSpareRules();
bool NativeEmptyBuildingsOn();   // Realistic City: abandoned buildings make the blocks around them less wanted (sc4/EmptyBuildings.h)
bool NativeModsReadOnce(const cGZPersistResourceKey& key);   // our packed file's record is one to read once (mods::ReadOnce)
bool NativeModsChangeCapacities();   // of zoned buildings (0x27812834) among them
bool NativePairsWithoutMods(const cGZPersistResourceKey& key, std::uint32_t property, std::vector<std::uint32_t>& pairs);

// Kit verb exemplarprop GROUP INSTANCE PROPERTY: the values the game reads (prints "absent" or "no record").
void NativeExemplarPropertyReport(std::uint32_t group, std::uint32_t instance, std::uint32_t property);

}  // namespace native
