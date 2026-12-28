// BuiltinModList — the built-in mods (phase 11): each one our own rules (app/ModRules.h) for a change the community made
// as a plugin file, grouped by the Mods window's categories. Retail is the default: every mod starts off.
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
    bool code = false;            // changes the game's code rather than exemplars (no rules; the code asks BuiltinModOn)
    bool counted = false;         // changes numbers of buildings that the city keeps in saved totals: they follow the switch (CountedChanges)
};

const std::vector<BuiltinMod>& BuiltinMods();
const BuiltinMod* FindBuiltinMod(const std::string& key);

// A mod's fixed number for the Mods window's control ids, in the order the mods were added (a row added between others
// keeps every other row's ids); -1 for an unknown key.
int ModSlot(const std::string& key);

// The player's choices: the mods that are on, and the amounts picked on the sliders.
struct Choices {
    std::set<std::string> on;
    std::map<std::string, double> amounts;
    double AmountOf(const BuiltinMod& mod) const;   // the saved amount, clamped, or the mod's default
};
Choices ParseChoices(const std::string& text);
std::string FormatChoices(const Choices& choices);

// The records the mods that are on change, patched in the list's order.
std::map<Key, Record> BuildRecords(const Choices& choices, const RecordSource& source, std::vector<std::string>* log = nullptr);

// The building numbers a city adds to saved totals (capacities, and the demand and supply a building brings with their factors)
// that the counted mods change in `records` (BuildRecords for the same choices): each value without those mods and with them.
constexpr std::uint32_t kCountedNumbers[] = {0x27812834, 0x27812840, 0x27812841, 0x27812842, 0x27812843};
struct CountedChange { std::vector<double> without, with; };
std::map<Key, std::map<std::uint32_t, CountedChange>> CountedChanges(const Choices& choices, const RecordSource& source,
                                                                     std::map<Key, Record>& records);

}  // namespace native::mods
