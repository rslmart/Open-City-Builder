// ModRules — the rule engine behind the built-in mods (phase 11). A rule names the records it applies to (one key, a list
// of instances, or every record of a type in a group that carries a given property) and one property, and either sets
// the property's values or scales some of its list positions. A mod with an amount (a slider in the Mods window) maps
// the amount to a strength t: 0 = the shipped value, 1 = the value the mod is known for; set rules move from the
// shipped value toward their target by t, scale rules scale by 1 + (factor - 1) * t.
//
// Records are the game's binary exemplars ("EQZB1###") and cohorts ("CQZB1###"): a 20-byte head (signature and parent
// cohort key), a property count, then each property as id / value type / key type / unused byte / (count) / values.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace native::mods {

constexpr std::uint32_t kExemplarType = 0x6534284a;
constexpr std::uint32_t kCohortType = 0x05342861;

// value types as the game stores them
enum ValueType : std::uint16_t {
    kUint8 = 0x100, kUint16 = 0x200, kUint32 = 0x300, kSint32 = 0x700, kSint64 = 0x800, kFloat = 0x900, kBool = 0xb00,
};

using Key = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>;   // type, group, instance

struct Selector {
    std::uint32_t type = kExemplarType;
    std::uint32_t group = 0;
    std::vector<std::uint32_t> instances;   // empty: every record of the type in the group ...
    std::uint32_t having = 0;               // ... that has this property (0: any) ...
    std::uint32_t topPair = 0;              // ... with this as the highest id of its (id, count) pairs (0: any): a building's own wealth
};

struct Rule {
    // Remove: the record loses the property (as a mod's record without it). SetPairs: of a list of (key, value) pairs,
    // `values` being pairs too: those keys get those values, added where missing, and every other pair stays.
    enum Op { Set, Scale, Remove, SetPairs };
    Selector select;
    std::uint32_t property = 0;
    Op op = Set;
    std::uint16_t valueType = kUint32;      // for a property the record does not have yet
    bool list = false;                      // likewise
    std::vector<double> values;             // Set: the target values
    double factor = 1.0;                    // Scale: the factor at full strength
    int first = 0, stride = 1, count = -1;  // Scale: the list positions scaled (count -1: to the end)
    bool followsAmount = true;              // false: the rule ignores the amount (always full strength)
    bool upToModded = false;                // the strength stops at 1: a slider past the mod's amount adds nothing
    bool proportional = false;              // Set: the targets times amount / the mod's amount (a cost that follows a size)
    double minStrength = 0.0;               // the rule applies only at this strength or more
    bool onlyIfPresent = false;             // Scale: skip records that lack the property (Set adds it)
};

// A mod's slider: the range the player may pick from, where it starts, and the two amounts that mean "as shipped"
// (strength 0) and "as the mod" (strength 1). `scale` turns the amount into the slider's whole steps.
struct Amount {
    double min = 0, max = 0, def = 0, step = 1;
    double shipped = 0, modded = 0;
    double scale = 1;
    const char* label = "";                 // "Jobs per building"
    const char* format = "%.0f";            // the amount as shown beside the slider ("x%.1f", "%.0f%%")
    bool thousands = false;                 // 10000 -> "10,000"
    bool Present() const { return max > min; }
    double Clamp(double v) const;
    double Strength(double v) const { return Present() && modded != shipped ? (Clamp(v) - shipped) / (modded - shipped) : 1.0; }
    std::string Text(double v) const;
};

// The records a set of rules reads: by key, and the instances of a type in a group.
struct RecordSource {
    std::function<bool(const Key&, std::vector<std::uint8_t>&)> load;
    std::function<std::vector<std::uint32_t>(std::uint32_t type, std::uint32_t group)> list;
};

// A parsed record: its head and its properties in their stored order.
struct Property {
    std::uint32_t id = 0;
    std::uint16_t type = 0;
    bool list = false;
    std::vector<double> values;
};
struct Record {
    std::vector<std::uint8_t> head;   // 20 bytes
    std::vector<Property> properties;
    Property* Find(std::uint32_t id);
};

bool Parse(const std::vector<std::uint8_t>& bytes, Record& out);
std::vector<std::uint8_t> Encode(const Record& record);

// Applies the rules at the given strength to the records in `records` (already patched by earlier mods) or, for keys
// not there yet, to the source's records. A record a rule names but the source does not hold is reported in `missing`.
// `ratio` is the amount over the mod's own amount, for proportional rules.
void Apply(const std::vector<Rule>& rules, double strength, const RecordSource& source, std::map<Key, Record>& records,
           std::vector<Key>* missing = nullptr, double ratio = 1.0);

}  // namespace native::mods
