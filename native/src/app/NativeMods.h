// NativeMods — the built-in mods (phase 11): fixes the community made as plugin files, offered as check boxes in a Mods
// window reached from the Play Options dialog. Not game code: the window is the Play Options dialog's own script, re-laid
// at run time from the player's game data, and each mod is the same set of exemplar properties its plugin file changes,
// written into a packed file of our own that is registered before the plugin folders (a player's own plugins still win).
// Out of the box every mod is off: the game is the shipped one.
#pragma once

#include <cstdint>

#include "gz/cGZPersistResourceKey.h"

namespace sc4 { class cSCPropertyHolder; }

namespace native {

// Installs the UI script hook (the Play Options dialog's Mods button, the Mods window's script) and the resource hook
// (the packed file of the mods that are on). Call before the app sets up its resources.
void InstallBuiltinMods();

// Runs the Mods window (modal), from the Play Options dialog's Mods button.
void RunModsDialog();

// Whether the player turned a built-in mod on (and the mod it needs, if any), for the mods that change the game's code
// rather than its exemplars. Read from mods.conf once, again after the Mods window saves.
bool BuiltinModOn(const char* key);

// The two cheats the simulation asks about for every lot and cell, kept as flags like the original's own cheat flags. Read again
// after the Mods window saves.
struct BuildingCheats {
    bool read = false;
    bool noWater = false;
    bool noPower = false;
};
const BuildingCheats& ChosenBuildingCheats();

// A building exemplar's numbers that go into saved totals (mods::kCountedNumbers) as they are without the built-in mods that change
// them. False: no such mod changes this building (none is on, or a player's plugin supplies its numbers). NativeModsChangeCounts:
// whether any does.
bool NativeExemplarWithoutMods(const cGZPersistResourceKey& key, sc4::cSCPropertyHolder& out);
bool NativeModsChangeCounts();

// Kit verb exemplarprop GROUP INSTANCE PROPERTY: the values the game reads (prints "absent" or "no record").
void NativeExemplarPropertyReport(std::uint32_t group, std::uint32_t instance, std::uint32_t property);

}  // namespace native
