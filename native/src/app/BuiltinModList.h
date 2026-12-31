// BuiltinModList — the built-in mods (phase 11): each one our own rules (app/ModRules.h) for a change the community made
// as a plugin file, grouped by the Mods window's categories. Retail is the default: every mod starts off,
// but for one that is on by itself in the largest cities (onAbove).
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "app/ModRules.h"

namespace native::mods {

enum Category { kFixes, kCity, kTransportation, kCheats, kCam, kCategoryCount };
const char* CategoryName(Category category);

struct BuiltinMod {
    const char* key;        // in mods.conf
    const char* name;       // the row's caption
    const char* tip;        // the check box's tooltip
    Category category;
    Amount amount;          // a slider when Present()
    std::vector<Rule> rules;
    const char* with = nullptr;   // another mod this one shares the amount of, and needs on to have any effect
    bool code = false;            // changes the game's code rather than exemplars (no rules; a mod with both has rules and no flag)
    bool counted = false;         // a city's saved totals follow the switch: they count buildings by pairs it changes (PairChanges)
    int onAbove = 0;              // with no choice made, on in cities more than this many cells wide (0: never)
};

const std::vector<BuiltinMod>& BuiltinMods();
const BuiltinMod* FindBuiltinMod(const std::string& key);

// A mod's fixed number for the Mods window's control ids, in the order the mods were added (a row added between others
// keeps every other row's ids); -1 for an unknown key.
int ModSlot(const std::string& key);

// The player's choices: the mods turned on and off, and the amounts picked on the sliders. A mod in neither was never chosen.
struct Choices {
    std::set<std::string> on, off;
    std::map<std::string, double> amounts;
    double AmountOf(const BuiltinMod& mod) const;   // the saved amount, clamped, or the mod's default
};
Choices ParseChoices(const std::string& text);
std::string FormatChoices(const Choices& choices);

// Whether `mod` is on in a city `cells` wide (0: no city open): as the player chose, else by its default for that size. Also what
// the Mods window's check box shows.
bool ModOnIn(const Choices& choices, const BuiltinMod& mod, int cells);
// Takes that check box into `choices` when the window is accepted. A mod with a default by size stays unchosen when it was, and
// its box is left as it was shown.
void TakeBox(Choices& choices, const Choices& saved, const BuiltinMod& mod, bool checked, int cells);

// The records the mods that are on change, patched in the list's order.
std::map<Key, Record> BuildRecords(const Choices& choices, const RecordSource& source, std::vector<std::string>* log = nullptr);

// By record and property, the (id, value) pairs a city's saved totals count that the counted mods change in `records` (BuildRecords for
// the same choices): capacities, and a placed building's supply and jobs. (No mod changes the last two's float tables, 0x27812842 / 43.)
struct PairChange { std::vector<double> without, with; };   // the values without those mods and with them
std::map<std::pair<Key, std::uint32_t>, PairChange> PairChanges(const Choices& choices, const RecordSource& source, std::map<Key, Record>& records);

// The records of `records` the demand simulator reads once, as it reads the game's own: all but those a CAM mod patches, whose halved
// links are meant for two readings.
std::set<Key> ReadOnce(const Choices& choices, const RecordSource& source, const std::map<Key, Record>& records);

}  // namespace native::mods
