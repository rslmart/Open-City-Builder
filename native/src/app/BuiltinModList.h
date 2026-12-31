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

// The records of `records` (BuildRecords for the same choices) the demand simulator reads once, as it reads the game's own: all
// but those a CAM mod patches, whose halved links are meant for two readings.
std::set<Key> ReadOnce(const Choices& choices, const RecordSource& source, const std::map<Key, Record>& records);

}  // namespace native::mods
