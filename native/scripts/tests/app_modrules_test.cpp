// The built-in mods' rule engine (app/ModRules) and list (app/BuiltinModList): binary exemplars and cohorts parsed and
// written back byte for byte; set rules at full and partial strength; scale rules over chosen list positions with integer
// rounding; group selectors with a required property; rules that ignore the amount or need a minimum strength; the
// slider amounts (clamped to the range and step, shown with their format); the player's choices file; and a mod that
// shares another's amount and needs it on.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "app/BuiltinModList.h"
#include "app/ModRules.h"
#include "dbpf/DBPFReader.h"
#include "sc4/SC4UI.h"

using namespace native::mods;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

void Put(std::vector<std::uint8_t>& out, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

// A record as the game stores it: signature, parent cohort key, then the properties.
std::vector<std::uint8_t> MakeRecord(const char* signature, const std::vector<Property>& properties) {
    std::vector<std::uint8_t> out(signature, signature + 8);
    const std::uint32_t parent[3] = {0x05342861, 0x11, 0x22};
    Put(out, parent, 12);
    const auto count = static_cast<std::uint32_t>(properties.size());
    Put(out, &count, 4);
    for (const Property& p : properties) {
        const std::uint16_t keyType = p.list ? 0x80 : 0;
        Put(out, &p.id, 4);
        Put(out, &p.type, 2);
        Put(out, &keyType, 2);
        out.push_back(0);
        if (p.list) {
            const auto n = static_cast<std::uint32_t>(p.values.size());
            Put(out, &n, 4);
        }
        for (double v : p.values) {
            if (p.type == kFloat) { const float f = static_cast<float>(v); Put(out, &f, 4); }
            else if (p.type == kSint64) { const auto i = static_cast<std::int64_t>(v); Put(out, &i, 8); }
            else if (p.type == kBool || p.type == kUint8 || p.type == 0xc00) out.push_back(static_cast<std::uint8_t>(v));
            else if (p.type == kUint16) { const auto i = static_cast<std::uint16_t>(v); Put(out, &i, 2); }
            else { const auto i = static_cast<std::uint32_t>(static_cast<std::int64_t>(v)); Put(out, &i, 4); }
        }
    }
    return out;
}

struct FakeData {
    std::map<Key, std::vector<std::uint8_t>> records;
    RecordSource Source() {
        RecordSource s;
        s.load = [this](const Key& key, std::vector<std::uint8_t>& bytes) {
            auto it = records.find(key);
            if (it == records.end()) return false;
            bytes = it->second;
            return true;
        };
        s.list = [this](std::uint32_t type, std::uint32_t group) {
            std::vector<std::uint32_t> out;
            for (const auto& [key, bytes] : records)
                if (std::get<0>(key) == type && std::get<1>(key) == group) out.push_back(std::get<2>(key));
            return out;
        };
        return s;
    }
};

std::vector<double> Values(std::map<Key, Record>& records, const Key& key, std::uint32_t property) {
    auto it = records.find(key);
    if (it == records.end()) return {};
    const Property* p = it->second.Find(property);
    return p ? p->values : std::vector<double>{};
}

}  // namespace

namespace {
// ---- the data maps' colours (built-in mod "mapcolours"): the rule of MODERN_UI_PLAN 1.2. Sight after Machado, Oliveira and Fernandes
// 2009 at full strength in linear RGB (0 normal, 1 protan, 2 deutan, 3 tritan); distance CIE76 in Lab (D65), the smallest of all pairs.
std::array<double, 3> SeenLab(std::uint32_t colour, int sight) {
    static const double kSight[3][3][3] = {{{0.152286, 1.052583, -0.204868}, {0.114503, 0.786281, 0.099216}, {-0.003882, -0.048116, 1.051998}},
                                           {{0.367322, 0.860646, -0.227968}, {0.280085, 0.672501, 0.047413}, {-0.011820, 0.042940, 0.968881}},
                                           {{1.255528, -0.076749, -0.178779}, {-0.078411, 0.930809, 0.147602}, {0.004733, 0.691367, 0.303900}}};
    double l[3], v[3];
    for (int i = 0; i < 3; ++i) {
        const double c = ((colour >> (16 - 8 * i)) & 255) / 255.0;
        l[i] = v[i] = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    for (int i = 0; sight && i < 3; ++i)
        v[i] = std::clamp(kSight[sight - 1][i][0] * l[0] + kSight[sight - 1][i][1] * l[1] + kSight[sight - 1][i][2] * l[2], 0.0, 1.0);
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116; };
    const double x = f((0.4124564 * v[0] + 0.3575761 * v[1] + 0.1804375 * v[2]) / 0.95047), y = f(0.2126729 * v[0] + 0.7151522 * v[1] + 0.0721750 * v[2]),
                 z = f((0.0193339 * v[0] + 0.1191920 * v[1] + 0.9503041 * v[2]) / 1.08883);
    return {116 * y - 16, 500 * (x - y), 200 * (y - z)};
}
double Apart(const std::vector<std::uint32_t>& colours, int sight) {
    double least = 1e9;
    for (std::size_t a = 0; a < colours.size(); ++a)
        for (std::size_t b = a + 1; b < colours.size(); ++b) {
            const auto p = SeenLab(colours[a], sight), q = SeenLab(colours[b], sight);
            least = std::min(least, std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2])));
        }
    return least;
}
// A map's colours: the legend's (zeros left out, no alpha) and the scale's stops that are not zero
struct MapColours { std::vector<std::uint32_t> legend, scale; };
MapColours ColoursOf(Record& record) {
    MapColours out;
    if (const Property* p = record.Find(0x4a0b47f2))
        for (double v : p->values) if (v != 0) out.legend.push_back(static_cast<std::uint32_t>(v) & 0xffffff);
    if (const Property* p = record.Find(0x4a0b47e4))
        for (std::size_t i = 0; i + 1 < p->values.size(); i += 2)
            if (p->values[i + 1] != 0) out.scale.push_back(static_cast<std::uint32_t>(p->values[i + 1]));
    return out;
}
}  // namespace

int main() {
    // ---- parse and encode: every value type, a list, a string, an exemplar and a cohort, byte for byte
    {
        const std::vector<Property> props = {{0x20, 0xc00, true, {'N', 'a', 'm', 'e'}},
                                             {0x27812834, kUint32, true, {16896, 9, 17152, 3}},
                                             {0x27812851, kSint32, true, {-1, 4, 0, 0}},
                                             {0x691b42b3, kFloat, false, {512.5}},
                                             {0xea54d286, kSint64, true, {6875}},
                                             {0x47e2c540, kBool, false, {1}},
                                             {0x12345678, kUint16, false, {77}},
                                             {0x12345679, kUint8, false, {200}}};
        for (const char* signature : {"EQZB1###", "CQZB1###"}) {
            const std::vector<std::uint8_t> bytes = MakeRecord(signature, props);
            Record r;
            CHECK(Parse(bytes, r));
            CHECK(r.properties.size() == props.size());
            CHECK(Encode(r) == bytes);
            CHECK(r.Find(0x27812851) && r.Find(0x27812851)->values[0] == -1);
            CHECK(r.Find(0x691b42b3) && r.Find(0x691b42b3)->values[0] == 512.5);
        }
        Record r;
        std::vector<std::uint8_t> text = MakeRecord("EQZT1###", props);
        CHECK(!Parse(text, r));                                       // a text exemplar is not read as binary
        std::vector<std::uint8_t> cut = MakeRecord("EQZB1###", props);
        cut.resize(cut.size() - 3);
        CHECK(!Parse(cut, r));                                        // a cut record is refused, not overread
    }

    FakeData data;
    const Key opera{kExemplarType, 0x8a3858d8, 0x032b0000};
    data.records[opera] = MakeRecord("EQZB1###", {{0x8922041b, kUint32, false, {1200}}, {0x691b42b3, kFloat, false, {512}}});
    const Key factoryA{kExemplarType, 0xa7bddf17, 1}, factoryB{kExemplarType, 0xa7bddf17, 2}, field{kExemplarType, 0xa7bddf17, 3};
    data.records[factoryA] = MakeRecord("EQZB1###", {{0x27812834, kUint32, true, {16896, 9, 17152, 3}}});
    data.records[factoryB] = MakeRecord("EQZB1###", {{0x27812834, kUint32, true, {16896, 5}}, {0x27812851, kSint32, true, {-1, 4, 7, 0}}});
    data.records[field] = MakeRecord("EQZB1###", {{0x27812851, kSint32, true, {-1, 4, 0, 0}}});
    const Key cohort{kCohortType, 0xa7bddf17, 0x80000001};
    data.records[cohort] = MakeRecord("CQZB1###", {{0x27812854, kUint32, false, {5}}, {0xe91a0b5f, kUint32, false, {396}}});
    const RecordSource source = data.Source();

    // ---- remove rules: the record loses the property, the rest stays in order; a property it lacks is no error
    {
        Rule gone;
        gone.op = Rule::Remove;
        gone.select.group = 0x8a3858d8;
        gone.select.instances = {0x032b0000};
        gone.property = 0x8922041b;
        Rule absent = gone;
        absent.property = 0x12345678;
        std::map<Key, Record> out;
        Apply({gone, absent}, 1.0, source, out);
        CHECK(out.count(opera) && !out[opera].Find(0x8922041b));
        CHECK(out[opera].properties.size() == 1 && Values(out, opera, 0x691b42b3) == std::vector<double>{512});
        Record back;
        CHECK(Parse(Encode(out[opera]), back) && back.properties.size() == 1 && !back.Find(0x8922041b));
    }

    // ---- set rules: full strength = the target; half strength = halfway from the shipped value; a new property is added
    {
        Rule capacity;
        capacity.select.group = 0x8a3858d8;
        capacity.select.instances = {0x032b0000};
        capacity.property = 0x8922041b;
        capacity.values = {25000};
        Rule added = capacity;
        added.property = 0xea54d286;
        added.valueType = kSint64;
        added.list = true;
        added.values = {6875};
        std::map<Key, Record> out;
        Apply({capacity, added}, 1.0, source, out);
        CHECK(Values(out, opera, 0x8922041b) == std::vector<double>{25000});
        CHECK(Values(out, opera, 0xea54d286) == std::vector<double>{6875});
        CHECK(out[opera].Find(0xea54d286)->type == kSint64 && out[opera].Find(0xea54d286)->list);
        CHECK(Values(out, opera, 0x691b42b3) == std::vector<double>{512});   // untouched
        std::map<Key, Record> half;
        Apply({capacity}, 0.5, source, half);
        CHECK(Values(half, opera, 0x8922041b) == std::vector<double>{13100});
        // a rule that ignores the amount stays at its target
        Rule reach = capacity;
        reach.property = 0x691b42b3;
        reach.valueType = kFloat;
        reach.values = {896};
        reach.followsAmount = false;
        std::map<Key, Record> fixed;
        Apply({reach}, 0.25, source, fixed);
        CHECK(Values(fixed, opera, 0x691b42b3) == std::vector<double>{896});
        // a minimum strength
        Rule texture = reach;
        texture.minStrength = 0.5;
        std::map<Key, Record> low;
        Apply({texture}, 0.4, source, low);
        CHECK(low.empty());
        Apply({texture}, 0.6, source, low);
        CHECK(Values(low, opera, 0x691b42b3) == std::vector<double>{896});
        // a proportional rule: the targets times the amount's ratio, rounded for whole types
        Rule cost = capacity;
        cost.property = 0xea54d286;
        cost.valueType = kSint64;
        cost.list = true;
        cost.values = {400, 140};
        cost.proportional = true;
        std::map<Key, Record> scaled;
        Apply({cost}, 0.1, source, scaled, nullptr, 0.4);
        CHECK(Values(scaled, opera, 0xea54d286) == (std::vector<double>{160, 56}));
        std::map<Key, Record> unscaled;
        Apply({cost}, 0.1, source, unscaled);   // no ratio given: the targets
        CHECK(Values(unscaled, opera, 0xea54d286) == (std::vector<double>{400, 140}));
        // a key the data does not hold is reported
        Rule lost = capacity;
        lost.select.instances = {0x99};
        std::vector<Key> missing;
        std::map<Key, Record> none;
        Apply({lost}, 1.0, source, none, &missing);
        CHECK(missing.size() == 1 && std::get<2>(missing[0]) == 0x99 && none.empty());
    }

    // ---- scale rules: the counts of (purpose, count) pairs, records that have the property, the first two positions
    {
        Rule jobs;
        jobs.op = Rule::Scale;
        jobs.select.group = 0xa7bddf17;
        jobs.select.having = 0x27812834;
        jobs.property = 0x27812834;
        jobs.factor = 2.0;
        jobs.first = 1;
        jobs.stride = 2;
        jobs.onlyIfPresent = true;
        Rule pollution;
        pollution.op = Rule::Scale;
        pollution.select.group = 0xa7bddf17;
        pollution.property = 0x27812851;
        pollution.factor = 2.0;
        pollution.count = 2;
        pollution.onlyIfPresent = true;
        Rule power;
        power.op = Rule::Scale;
        power.select.type = kCohortType;
        power.select.group = 0xa7bddf17;
        power.property = 0x27812854;
        power.factor = 2.0;
        power.onlyIfPresent = true;
        std::map<Key, Record> out;
        Apply({jobs, pollution, power}, 1.0, source, out);
        CHECK(Values(out, factoryA, 0x27812834) == (std::vector<double>{16896, 18, 17152, 6}));
        CHECK(Values(out, factoryB, 0x27812834) == (std::vector<double>{16896, 10}));
        CHECK(Values(out, factoryB, 0x27812851) == (std::vector<double>{-2, 8, 7, 0}));   // only air and water
        CHECK(Values(out, field, 0x27812851) == (std::vector<double>{-2, 8, 0, 0}));
        CHECK(!out[field].Find(0x27812834));                                             // the selector did not add it
        CHECK(Values(out, cohort, 0x27812854) == std::vector<double>{10});
        CHECK(Values(out, cohort, 0xe91a0b5f) == std::vector<double>{396});
        // x1.5 (strength 0.5 of a doubling) rounds to whole jobs
        std::map<Key, Record> half;
        Apply({jobs}, 0.5, source, half);
        CHECK(Values(half, factoryA, 0x27812834) == (std::vector<double>{16896, 14, 17152, 5}));
        CHECK(half.count(field) == 0);                                                   // no capacities: not selected
        // a second mod patches the first one's result, not the shipped record
        Apply({jobs}, 1.0, source, out);
        CHECK(Values(out, factoryA, 0x27812834) == (std::vector<double>{16896, 36, 17152, 12}));
    }

    // ---- amounts
    {
        Amount a;
        a.min = 2000; a.max = 20000; a.step = 1000; a.def = 10000; a.shipped = 1000; a.modded = 10000; a.thousands = true;
        CHECK(a.Clamp(25000) == 20000 && a.Clamp(-5) == 2000 && a.Clamp(4400) == 4000);
        CHECK(a.Strength(10000) == 1.0 && std::fabs(a.Strength(4000) - 1.0 / 3) < 1e-12 && a.Strength(5500) == a.Strength(6000));
        CHECK(a.Text(10000) == "10,000" && a.Text(2000) == "2,000" && a.Text(1e9) == "20,000");
        Amount b;
        b.min = 0; b.max = 100; b.step = 10; b.def = 0; b.shipped = 100; b.modded = 0; b.format = "%.0f%%";
        CHECK(b.Text(40) == "40%" && b.Strength(40) == 0.6);
        Amount none;
        CHECK(!none.Present() && none.Strength(3) == 1.0);
    }

    // ---- the choices file
    {
        Choices c = ParseChoices("operahouse=1\ncrime=0\nprivateschool=1\nprivateschool.amount=5000\nlowbridges.amount=junk\nbad line\n");
        CHECK(c.on.count("operahouse") && !c.on.count("crime") && c.on.count("privateschool"));
        CHECK(c.amounts.count("privateschool") && c.amounts["privateschool"] == 5000 && !c.amounts.count("lowbridges"));
        const BuiltinMod* school = FindBuiltinMod("privateschool");
        const BuiltinMod* bridges = FindBuiltinMod("lowbridges");
        CHECK(school && bridges);
        if (school && bridges) {
            CHECK(c.AmountOf(*school) == 5000 && c.AmountOf(*bridges) == bridges->amount.def);
            c.amounts["privateschool"] = 999999;   // a hand-edited file is clamped
            CHECK(c.AmountOf(*school) == school->amount.max);
        }
        const Choices back = ParseChoices(FormatChoices(c));
        CHECK(back.on == c.on);
        CHECK(school && back.amounts.at("privateschool") == school->amount.max);
        CHECK(FormatChoices(back) == FormatChoices(c));
    }

    // ---- "Faster Far Views": off by default, and a save of the window keeps it (each row's box is taken as it was shown)
    if (const BuiltinMod* far = FindBuiltinMod("modernbase")) {
        CHECK(far->code && !ModOnIn(Choices{}, *far, 1024));
        const Choices saved = ParseChoices("modernbase=1\n");
        Choices window;
        for (const BuiltinMod& mod : BuiltinMods()) TakeBox(window, saved, mod, ModOnIn(saved, mod, 256), 256);
        CHECK(ModOnIn(ParseChoices(FormatChoices(window)), *far, 256));
    } else {
        CHECK(false);
    }

    // ---- a mod on by itself in the largest cities: by the city's width and the player's choice, which the window keeps apart
    if (const BuiltinMod* traffic = FindBuiltinMod("routebatches")) {
        const Choices none, on = ParseChoices("routebatches=1\n"), off = ParseChoices("routebatches=0\n");
        CHECK(!ModOnIn(none, *traffic, 512) && ModOnIn(none, *traffic, 1024) && !ModOnIn(none, *traffic, 0));
        CHECK(ModOnIn(on, *traffic, 256) && !ModOnIn(off, *traffic, 1024));
        Choices left, unticked;
        TakeBox(left, none, *traffic, true, 1024);   // shown on in a large city and left so
        CHECK(FormatChoices(left).find("routebatches") == std::string::npos);
        TakeBox(unticked, none, *traffic, false, 1024);
        CHECK(FormatChoices(unticked).find("routebatches=0\n") != std::string::npos);
    } else {
        CHECK(false);
    }

    // ---- the list: unique keys, an amount whose default is in range, a "with" mod that needs its partner
    {
        std::map<std::string, int> keys;
        for (const BuiltinMod& mod : BuiltinMods()) {
            ++keys[mod.key];
            CHECK(mod.code ? mod.rules.empty() : !mod.rules.empty());   // a code mod has no rules, every other mod has some
            CHECK(mod.category >= 0 && mod.category < kCategoryCount);
            if (mod.amount.Present()) {
                CHECK(mod.amount.Clamp(mod.amount.def) == mod.amount.def);
                CHECK(mod.amount.modded != mod.amount.shipped);
            }
            if (mod.with) CHECK(FindBuiltinMod(mod.with) != nullptr);
        }
        for (const auto& [key, n] : keys) CHECK(n == 1);
        const BuiltinMod* thread = FindBuiltinMod("simthread");   // its text says what is so: where it is off, and what still waits
        const std::string told = thread ? thread->tip : "";
        for (const char* so : {"picture goes on while the city is simulated", "stands a second or two", "At cheetah speed with Faster Cheetah",
                               "keeps running while you move the view", "neither Auto Save nor Save City stops the picture", "more memory", "when you leave it",
                               "Smoother Frames does nothing", "tutorial cities", "Experimental", "macOS and Windows", "off with the Vulkan"})
            CHECK(told.find(so) != std::string::npos);
        const BuiltinMod* moving = FindBuiltinMod("viewmovesim");   // ... and what this one is still for
        CHECK(moving && std::string(moving->tip).find("this adds nothing") != std::string::npos);
        std::map<int, int> slots;   // every mod has its own fixed slot for the window's control ids
        for (const BuiltinMod& mod : BuiltinMods()) {
            CHECK(ModSlot(mod.key) >= 0);
            ++slots[ModSlot(mod.key)];
        }
        for (const auto& [slot, n] : slots) CHECK(n == 1);
        CHECK(ModSlot("lowbridges") == 12 && ModSlot("nosuchmod") == -1);
        FakeData industry;
        industry.records[factoryB] = data.records[factoryB];
        Choices pollutionOnly;
        pollutionOnly.on = {"industrypollution"};
        CHECK(BuildRecords(pollutionOnly, industry.Source()).empty());   // nothing without the jobs multiplier
        Choices both;
        both.on = {"industryjobs", "industrypollution"};
        both.amounts["industryjobs"] = 3;
        std::map<Key, Record> out = BuildRecords(both, industry.Source());
        CHECK(Values(out, factoryB, 0x27812834) == (std::vector<double>{16896, 15}));
        CHECK(Values(out, factoryB, 0x27812851) == (std::vector<double>{-3, 12, 7, 0}));   // the shared amount: x3
        const auto changes = PairChanges(both, industry.Source(), out);   // what a city's saved totals must follow: the jobs
        CHECK(changes.size() == 1 && changes.at({factoryB, 0x27812834}).without == (std::vector<double>{16896, 5}) &&
              changes.at({factoryB, 0x27812834}).with == (std::vector<double>{16896, 15}));
        Choices none;
        CHECK(BuildRecords(none, source).empty());                         // retail: every mod off, nothing patched
        // the private school funding row takes its size from the Private School Fix's amount
        FakeData schools;
        const Key school{kExemplarType, 0x8a3858d8, 0x03180000};
        schools.records[school] = MakeRecord("EQZB1###", {{0x8922041b, kUint32, false, {1000}}, {0x27812841, kUint32, true, {8208, 10, 6160, 10}}});
        Choices funded;
        funded.on = {"privateschool", "privateschoolfunding"};
        funded.amounts["privateschool"] = 4000;
        std::map<Key, Record> sized = BuildRecords(funded, schools.Source());
        CHECK(Values(sized, school, 0x8922041b) == std::vector<double>{4000});
        CHECK(Values(sized, school, 0xea54d286) == (std::vector<double>{160, 56}));
        CHECK(Values(sized, school, 0x27812841) == (std::vector<double>{8208, 40, 6160, 40}));   // staff x4
        funded.on = {"privateschoolfunding"};
        CHECK(BuildRecords(funded, schools.Source()).empty());           // nothing without the fix
        // Faster Cheetah changes no exemplar: the simulator's pace table stays as shipped (the speed selector is code)
        FakeData pace;
        pace.records[Key{kExemplarType, 0xe7e2c2db, 0xe9590e52}] = MakeRecord("EQZB1###", {{0x89590e6d, kUint32, true, {2000, 1000, 50}}});
        Choices fast;
        fast.on = {"fastcheetah"};
        CHECK(BuildRecords(fast, pace.Source()).empty());
    }

    // ---- Busier Streets: x1 is the record as it was, byte for byte; x4 and x8 the limits, the curves, trains and boats stop at x4
    {
        FakeData automata;
        const Key tuning{kExemplarType, 0xa998d30b, 1};
        std::vector<Property> props = {{0x4998c89f, kUint32, false, {250}}, {0x4998c904, kUint32, false, {512}},
                                       {0x8a441c9c, kUint8, true, {3, 8}},    {0xea441c97, kUint8, true, {9, 15}},
                                       {0x4998c90b, kUint32, false, {20}}};
        for (std::uint32_t network = 0; network < 4; ++network) {
            props.push_back({0xcba5895b + network, kFloat, true, {0.4f, 0.3f, 0.4f, 0.3f}});
            props.push_back({0xcba58a5b + network, kFloat, true, {0, 0, 0.5f, 1, 2, 3}});
        }
        automata.records[tuning] = MakeRecord("EQZB1###", props);
        Choices busy;
        CHECK(BuildRecords(busy, automata.Source()).empty());   // off: no record of ours, the game's and a plugin's stand
        busy.on = {"busierstreets"};
        auto defaults = BuildRecords(busy, automata.Source());
        CHECK(Values(defaults, tuning, 0x4998c89f) == std::vector<double>{500});
        CHECK(Values(defaults, tuning, 0x4998c904) == std::vector<double>{1024});
        for (const int amount : {1, 4, 8}) {
            busy.amounts["busierstreets"] = amount;
            std::map<Key, Record> out = BuildRecords(busy, automata.Source());
            CHECK(out.size() == 1);
            if (amount == 1) { CHECK(Values(out, tuning, 0x4998c89f) == std::vector<double>{250}); continue; }
            CHECK(Values(out, tuning, 0x4998c89f) == std::vector<double>{amount * 250.0});
            CHECK(Values(out, tuning, 0x4998c904) == std::vector<double>{amount * 512.0});
            CHECK(Values(out, tuning, 0x8a441c9c) == (std::vector<double>{5, 15}));
            CHECK(Values(out, tuning, 0xea441c97) == (std::vector<double>{9, 25}));
            CHECK(Values(out, tuning, 0x4998c90b) == std::vector<double>{100});
            CHECK(Values(out, tuning, 0xcba58a5e) == (std::vector<double>{0, 0, 0.5, 2, 2, 6}));
            const std::vector<double> chance = Values(out, tuning, 0xcba5895e);
            CHECK(chance.size() == 4 && static_cast<float>(chance[0]) == 0.8f && static_cast<float>(chance[1]) == 0.6f &&
                  static_cast<float>(chance[2]) == 0.4f);
        }
    }

    // ---- Realistic City's workforces: the table's numbers in the job pairs (0x27812841), every other pair as shipped
    {
        constexpr std::uint32_t kJobs = 0x27812841;
        struct Building { std::uint32_t group, instance; double low, medium, high; };
        const Building five[] = {{0x07bddf1c, 0x03140000, 27, 34, 7},           // K-8 school
                                 {0x07bddf1c, 0x03130000, 300, 374, 75},        // large medical center
                                 {0x07bddf1c, 0x03880000, 2, 3, 1},             // police kiosk
                                 {0xc8dbccba, 0x1f4d0000, 116, 84, 10},         // coal power plant
                                 {0xca386e22, 0x04d40000, 1400, 4550, 1050}};   // Empire State Building
        FakeData placed;
        for (const Building& b : five)   // an amenity pair, $$ jobs before $ and no $$$ jobs as shipped
            placed.records[Key{kExemplarType, b.group, b.instance}] = MakeRecord(
                "EQZB1###", {{0x27812840, kUint32, true, {1, 2}}, {kJobs, kUint32, true, {6160, 40, 8224, 5, 8208, 9}}});
        const Key bare{kExemplarType, 0x07bddf1c, 0x03110000};   // a record with no list at all gets one
        placed.records[bare] = MakeRecord("EQZB1###", {{0x8922041b, kUint32, false, {100}}});
        Choices off, on;
        on.on = {"realistic"};
        on.amounts["realistic"] = 0;   // the placed buildings alone
        CHECK(BuildRecords(off, placed.Source()).empty());   // the mod off: nothing changed
        std::map<Key, Record> out = BuildRecords(on, placed.Source());
        for (const Building& b : five) {
            const Key key{kExemplarType, b.group, b.instance};
            CHECK(Values(out, key, kJobs) == (std::vector<double>{6160, 40, 8224, b.medium, 8208, b.low, 8240, b.high}));
            CHECK(Values(out, key, 0x27812840) == (std::vector<double>{1, 2}));
        }
        CHECK(Values(out, bare, kJobs) == (std::vector<double>{8208, 10, 8224, 13, 8240, 2}));
        CHECK(Values(out, bare, 0x8922041b) == std::vector<double>{100});
        const auto changes = PairChanges(on, placed.Source(), out);   // the saved totals follow the jobs of all six, the added list too
        CHECK(changes.size() == 6 && changes.at({bare, kJobs}).without.empty() && changes.at({bare, kJobs}).with.size() == 6 &&
              changes.at({Key{kExemplarType, five[0].group, five[0].instance}, kJobs}).without == (std::vector<double>{6160, 40, 8224, 5, 8208, 9}));
        for (const auto& [at, change] : changes) CHECK(at.second == kJobs);   // the slider at 0: jobs still count as changed, no capacity does
        // a private school keeps its staff by the funding sliders (33 jobs as shipped, 135 with this mod)
        FakeData school;
        const Key key{kExemplarType, 0x8a3858d8, 0x03180000};
        school.records[key] = MakeRecord("EQZB1###", {{0x8922041b, kUint32, false, {1000}},
                                                      {kJobs, kUint32, true, {8208, 10, 6160, 10, 8224, 19, 6176, 19, 8240, 4, 6192, 4}}});
        std::map<Key, Record> plain = BuildRecords(on, school.Source());
        CHECK(Values(plain, key, kJobs) == (std::vector<double>{8208, 41, 6160, 10, 8224, 78, 6176, 19, 8240, 16, 6192, 4}));
    }

    // ---- Realistic City's slider: a home, a shop, an office and a factory, every wealth level a building can hold in proportion
    {
        constexpr std::uint32_t kCapacity = 0x27812834, kPower = 0x27812854;
        const Key home{kExemplarType, 0x67bddf0c, 1}, shop{kExemplarType, 0x47bddf12, 2}, office{kExemplarType, 0x47bddf12, 3},
            factory{kExemplarType, 0xa7bddf17, 4}, cohort{kCohortType, 0xa7bddf17, 5};
        FakeData zoned;
        const auto add = [&zoned](const Key& key, std::vector<double> pairs) {
            zoned.records[key] = MakeRecord(std::get<0>(key) == kCohortType ? "CQZB1###" : "EQZB1###",
                                            {{kCapacity, kUint32, true, pairs}, {kPower, kUint32, false, {30}}});
        };
        add(home, {0x1010, 200, 0x1020, 100});
        add(shop, {0x3110, 60, 0x3120, 40, 0x3130, 20});
        add(office, {0x3320, 500, 0x3330, 200});
        add(factory, {0x4300, 50});
        add(cohort, {0x4400, 20});
        Choices choices;
        choices.on = {"realistic"};
        choices = ParseChoices(FormatChoices(ParseChoices("realistic=1\nrealistic.amount=0\n")));
        CHECK(choices.on.count("realistic") && choices.AmountOf(*FindBuiltinMod("realistic")) == 0);   // a stored amount stays, 0 too
        choices = {};
        choices.on = {"realistic"};
        CHECK(choices.AmountOf(*FindBuiltinMod("realistic")) == 100);   // it starts at 100
        choices.amounts["realistic"] = 0;
        CHECK(BuildRecords(choices, zoned.Source()).empty());   // no record is touched
        choices.amounts["realistic"] = 50;
        std::map<Key, Record> half = BuildRecords(choices, zoned.Source());
        CHECK(half.size() == 4 && Values(half, home, kCapacity) == (std::vector<double>{0x1010, 170, 0x1020, 85}));
        CHECK(Values(half, office, kCapacity) == (std::vector<double>{0x3320, 950, 0x3330, 380}));
        CHECK(Values(half, factory, kCapacity) == (std::vector<double>{0x4300, 70}) && Values(half, cohort, kCapacity) == (std::vector<double>{0x4400, 24}));
        choices.amounts["realistic"] = 100;
        std::map<Key, Record> full = BuildRecords(choices, zoned.Source());
        CHECK(full.size() == 4 && !full.count(shop));   // shops keep the game's numbers
        CHECK(Values(full, home, kCapacity) == (std::vector<double>{0x1010, 140, 0x1020, 70}));
        CHECK(Values(full, office, kCapacity) == (std::vector<double>{0x3320, 1400, 0x3330, 560}));
        CHECK(Values(full, factory, kCapacity) == (std::vector<double>{0x4300, 90}) && Values(full, factory, kPower) == std::vector<double>{30});
        CHECK(PairChanges(choices, zoned.Source(), full).size() == 4);   // the saved totals follow all of them
        // demand follows the slider: a worker asks for fewer jobs and a job for more residents, blended; the saved totals follow both
        const Key workers{kExemplarType, 0xc7bb4816, 0x22114}, jobsOf{kExemplarType, 0xc7bb4816, 0x22010}, census{kExemplarType, 0xc7bb4816, 0x3321},
            middleJobs{kExemplarType, 0xc7bb4816, 0x22020}, highJobs{kExemplarType, 0xc7bb4816, 0x22030};
        zoned.records[workers] = MakeRecord("EQZB1###", {{0x47bb3f30, kUint32, true, {0x23110, 22, 0x23120, 15, 0x23320, 67, 0x23330, 22, 0x24300, 22}}});
        zoned.records[jobsOf] = MakeRecord("EQZB1###", {{0x47bb3f32, kUint32, true, {0x21010, 200}}});
        zoned.records[middleJobs] = MakeRecord("EQZB1###", {{0x47bb3f32, kUint32, true, {0x21020, 200}}});
        zoned.records[highJobs] = MakeRecord("EQZB1###", {{0x47bb3f32, kUint32, true, {0x21030, 200}}});
        zoned.records[census] = MakeRecord("EQZB1###", {{0x47bb3f30, kUint32, true, {0x2010, 40, 0x2020, 50, 0x2030, 10}}});
        std::map<Key, Record> linked = BuildRecords(choices, zoned.Source());
        CHECK(Values(linked, workers, 0x47bb3f30) == (std::vector<double>{0x23110, 14, 0x23120, 10, 0x23320, 44, 0x23330, 14, 0x24300, 14}));   // 148 -> 96
        CHECK(Values(linked, jobsOf, 0x47bb3f32) == (std::vector<double>{0x21010, 220}) && !linked.count(census));
        CHECK(Values(linked, middleJobs, 0x47bb3f32) == (std::vector<double>{0x21020, 210}) && !linked.count(highJobs));   // high wealth keeps the game's 200
        CHECK(PairChanges(choices, zoned.Source(), linked).size() == 7);
        {   // read once: the slider's records and the High-Tech Jobs Fix's census, but not what CAM Demand patches
            const Key highTech{kExemplarType, 0xc7bb4816, 0x4401};
            zoned.records[highTech] = MakeRecord("EQZB1###", {{0x47bb3f30, kUint32, true, {0x2010, 10, 0x2020, 80, 0x2030, 10}}});
            Choices both = choices;
            both.on.insert("ihjobs");
            std::map<Key, Record> mixed = BuildRecords(both, zoned.Source());
            const std::set<Key> once = ReadOnce(both, zoned.Source(), mixed);
            CHECK(once.count(workers) && once.count(jobsOf) && once.count(highTech));
        }
        choices.amounts["realistic"] = 50;
        linked = BuildRecords(choices, zoned.Source());
        CHECK(Values(linked, workers, 0x47bb3f30)[5] == 55 && Values(linked, jobsOf, 0x47bb3f32)[1] == 210 && Values(linked, middleJobs, 0x47bb3f32)[1] == 205);
        choices.amounts["realistic"] = 0;
        CHECK(BuildRecords(choices, zoned.Source()).empty());
        choices.amounts["realistic"] = 100;
        zoned.records[office] = MakeRecord("EQZB1###", {{kCapacity, kUint32, true, {0x3320, 40000, 0x3330, 200}}});   // the game keeps 16 bits
        full = BuildRecords(choices, zoned.Source());
        CHECK(Values(full, office, kCapacity) == (std::vector<double>{0x3320, 65535, 0x3330, 560}));
        choices.on.insert({"industryjobs", "industrypollution"});   // with the multiplier too: the slider alone
        std::map<Key, Record> both = BuildRecords(choices, zoned.Source());
        CHECK(Values(both, factory, kCapacity) == (std::vector<double>{0x4300, 90}) && Values(both, cohort, kPower) == std::vector<double>{30});
        choices.on.erase("realistic");   // the mod off, its slider remembered: the multiplier alone, as before
        std::map<Key, Record> multiplied = BuildRecords(choices, zoned.Source());
        CHECK(multiplied.size() == 2 && Values(multiplied, factory, kCapacity) == (std::vector<double>{0x4300, 100}));
    }

    // ---- against the game's data, when it is there: every record the rules name exists, only job pairs differ, and the
    // simulator can use every number (it drops $$ and $$$ jobs within a tenth of the $ ones, sc4/Lot.cpp UpdateJobs)
    if (const char* dir = std::getenv("SC4_TEST_GAME_DIR")) {
        dbpf::Package package;
        CHECK(package.Open(std::string(dir) + "/SimCity_1.dat"));
        RecordSource game;
        game.load = [&package](const Key& key, std::vector<std::uint8_t>& bytes) {
            const dbpf::Entry* entry = package.Find(std::get<0>(key), std::get<1>(key), std::get<2>(key));
            return entry && package.Read(*entry, bytes);
        };
        Choices on;
        on.on = {"realistic"};
        on.amounts["realistic"] = 0;
        std::vector<std::string> log;
        std::map<Key, Record> out = BuildRecords(on, game, &log);
        CHECK(log.empty() && out.size() == 108);
        {   // the High-Tech Jobs Fix's census is read once, as the game reads its own; with CAM Demand on too it is read as CAM's
            const Key highTech{kExemplarType, 0xc7bb4816, 0x4401};
            Choices fix;
            fix.on = {"ihjobs"};
            CHECK(ReadOnce(fix, game, BuildRecords(fix, game)) == std::set<Key>{highTech});
            fix.on.insert("camdemand");
            const std::map<Key, Record> cam = BuildRecords(fix, game);
            CHECK(cam.count(highTech) && ReadOnce(fix, game, cam).empty());
        }
        const Key traffic{kExemplarType, 0xe7e2c2db, 0xc9133286};
        std::vector<std::uint8_t> trafficBytes;
        Record tuning, tuned;   // the traffic tuning: the curve kept for stations, lines and the map is the shipped one, the trip limit is 15 minutes, a trip of 7 counts as the longest, nothing else differs
        CHECK(game.load(traffic, trafficBytes) && Parse(trafficBytes, tuning));
        CHECK(Parse(Encode(out[traffic]), tuned) && tuned.Find(0x4f43b9b9) && tuning.Find(0xa92356b9));
        if (failures) return 1;
        CHECK(tuned.Find(0x4f43b9b9)->values == tuning.Find(0xa92356b9)->values);
        for (const Property& p : tuning.properties)
            CHECK(p.id == 0xa92356b9 || p.id == 0xa92356ba || tuned.Find(p.id)->values == p.values);
        CHECK(tuned.Find(0xa92356ba) && tuned.Find(0xa92356ba)->values == std::vector<double>{15});
        CHECK(tuned.Find(0x4f43b9ba) && tuned.Find(0x4f43b9ba)->values == std::vector<double>{7});
        for (auto& [key, record] : out) {
            if (key == traffic) continue;
            std::vector<std::uint8_t> bytes;
            Record shipped;
            CHECK(game.load(key, bytes) && Parse(bytes, shipped));
            std::map<double, double> before, after;
            if (const Property* p = shipped.Find(0x27812841))
                for (std::size_t i = 0; i + 1 < p->values.size(); i += 2) before[p->values[i]] = p->values[i + 1];
            const std::vector<double> pairs = Values(out, key, 0x27812841);
            for (std::size_t i = 0; i + 1 < pairs.size(); i += 2) after[pairs[i]] = pairs[i + 1];
            const double low = after[8208], medium = after[8224], high = after[8240];
            for (double other : {medium, high}) CHECK(other == 0 || std::abs(other - low) > 0.1 * std::max(other, low));
            CHECK(low > 0 && low + medium + high <= 7000);
            for (double kind : {8208.0, 8224.0, 8240.0}) { before.erase(kind); after.erase(kind); }
            CHECK(before == after);
            for (const Property& p : shipped.properties)
                if (p.id != 0x27812841) CHECK(record.Find(p.id) && record.Find(p.id)->values == p.values);
        }
        // the slider's records: found by the buildings' own wealth, each number at least 1 and one month's builders enough for the largest
        std::map<std::uint32_t, std::vector<std::uint32_t>> groups;
        for (const dbpf::Entry& entry : package.Entries())
            if (entry.id.type == kExemplarType || entry.id.type == kCohortType) groups[entry.id.type ^ entry.id.group].push_back(entry.id.instance);
        game.list = [&groups](std::uint32_t type, std::uint32_t group) { return groups[type ^ group]; };
        on.amounts["realistic"] = 100;
        std::map<double, int> buildings;
        double largestClaim = 0;   // a building claims builders for its own wealth's number
        int demandLinks = 0;       // the 12 kinds of worker, and low and middle jobs
        for (auto& [key, record] : BuildRecords(on, game)) {
            if (out.count(key)) continue;
            if (std::get<1>(key) == 0xc7bb4816) {   // a worker asks for just under one job outside the farms, a low job for 2.2 residents, a middle one for 2.1
                ++demandLinks;
                const Property* asks = record.Find(0x47bb3f30);
                const Property* residents = record.Find(0x47bb3f32);
                double jobs = 0;
                for (std::size_t i = 0; asks && i + 1 < asks->values.size(); i += 2) jobs += asks->values[i] == 0x24100 ? 0 : asks->values[i + 1];
                CHECK(asks ? jobs >= 95 && jobs <= 98 : residents && residents->values.size() == 2 && residents->values[1] == (std::get<2>(key) == 0x22010 ? 220 : 210));
                continue;
            }
            const Property* p = record.Find(0x27812834);
            CHECK(p && p->values.size() >= 2);
            if (!p || p->values.size() < 2) continue;
            std::map<double, double> numbers;
            for (std::size_t i = 0; i + 1 < p->values.size(); i += 2) numbers[p->values[i]] = p->values[i + 1];
            for (const auto& [id, count] : numbers) CHECK(count >= 1 && count <= 65535);
            largestClaim = std::max(largestClaim, numbers.rbegin()->second);
            ++buildings[numbers.rbegin()->first];
        }
        CHECK(largestClaim == 20009);   // of the 20,480 a month gives at most
        CHECK(demandLinks == 14);
        CHECK(buildings == (std::map<double, int>{{0x1010, 89}, {0x1020, 68}, {0x3320, 60}, {0x3330, 64}, {0x4200, 35}, {0x4300, 25}, {0x4400, 27}}));
        // ---- Clearer Map Colours: off, the maps are the game's own; on, 32 of the 48 maps change, in their scale and legend only
        CHECK(BuildRecords(Choices{}, game).empty());
        Choices colours;
        colours.on = {"mapcolours"};
        std::map<Key, Record> maps = BuildRecords(colours, game, &log);
        CHECK(log.empty() && maps.size() == 32);   // every map the rules name is there, and each is one of the list
        int views = 0, withTwo = 0, underBefore = 0, underAfter = 0;
        for (std::uint32_t instance : groups[kExemplarType ^ 0x690f693f]) {
            if (instance >> 8 != 0x4a0b68) continue;
            const Key key{kExemplarType, 0x690f693f, instance};
            std::vector<std::uint8_t> bytes;
            Record shipped;
            CHECK(game.load(key, bytes) && Parse(bytes, shipped));
            ++views;
            Record& now = maps.count(key) ? maps[key] : shipped;
            for (bool on : {false, true}) {   // under the limit: 10 apart or more in normal sight, less in a simulated one
                const MapColours c = ColoursOf(on ? now : shipped);
                const std::vector<std::uint32_t>& told = c.legend.size() >= 2 ? c.legend : c.scale;
                if (told.size() < 2) continue;
                const bool under = Apart(told, 0) >= 10 && std::min({Apart(told, 1), Apart(told, 2), Apart(told, 3)}) < 10;
                if (!on) ++withTwo, underBefore += under;
                else underAfter += under;
            }
            if (!maps.count(key)) continue;
            for (const Property& p : shipped.properties)
                if (p.id != 0x4a0b47e4 && p.id != 0x4a0b47f2) CHECK(now.Find(p.id) && now.Find(p.id)->values == p.values);
            CHECK(now.properties.size() == shipped.properties.size());
            // a pair: the scale's drawn colours, each once, are the legend's in its order
            const MapColours c = ColoursOf(now);
            std::vector<std::uint32_t> drawn;
            for (std::uint32_t v : c.scale)
                if (v >> 24 && (drawn.empty() || drawn.back() != (v & 0xffffff))) drawn.push_back(v & 0xffffff);
            CHECK(drawn == c.legend && c.legend.size() >= 5);
            // the legend stands for equal steps of the scale, from its first drawn place (from 0 when that is 0 or 1) to its last:
            // the game's own palette has the legend's colour at each. The ten volume maps are the one exception: they are in
            // bands, as the game's own are, and a band falls between two of those places
            const std::uint32_t view = instance - 0x4a0b6800;
            const bool volume = view >= 0x4c && view <= 0x55;
            const Property* scale = now.Find(0x4a0b47e4);
            if (!volume && scale) {
                const std::vector<std::uint32_t> stops(scale->values.begin(), scale->values.end());
                std::uint32_t palette[256];
                nSC4UI::InterpolateRampToPalette(palette, 256, stops.data(), static_cast<int>(stops.size()));
                std::size_t i = 0;
                while (i + 2 < stops.size() && !(stops[i + 1] >> 24)) i += 2;
                const double low = stops[i], high = stops[stops.size() - 2], first = low <= 1 ? 0 : low;
                for (std::size_t k = 0; k < c.legend.size(); ++k) {
                    const auto at = static_cast<int>(std::max(low, std::floor(first + k * (high - first) / (c.legend.size() - 1) + 0.5)));
                    CHECK(palette[at] >> 24 && (palette[at] & 0xffffff) == c.legend[k]);
                }
            }
            // much of it is bad in fire, air, traffic, water and garbage (a warm high end), good or neither in all others (blue)
            const bool bad = view == 0x05 || view == 0x08 || view == 0x09 || view == 0x18 || view == 0x19;
            CHECK(((c.legend.back() >> 16) > (c.legend.back() & 255)) == bad);
            if (volume || view == 0x09)   // drawn on roads: both ends stand off grey asphalt and a dark roof in every sight
                for (std::uint32_t end : {c.legend.front(), c.legend.back()})
                    for (std::uint32_t ground : {0x6e6e6eu, 0x3a332eu})
                        for (int sight = 0; sight < 4; ++sight) CHECK(Apart({end, ground}, sight) >= 45);
            for (int sight = 0; sight < 4; ++sight) CHECK(Apart(c.legend, sight) >= 15);   // the plan's mark for the new colours
        }
        CHECK(views == 48 && withTwo == 42 && underBefore == 32 && underAfter == 0);
    } else {
        std::printf("app_modrules: SC4_TEST_GAME_DIR not set, the rules were not checked against the game's data\n");
    }

    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("app_modrules: all checks passed\n");
    return failures ? 1 : 0;
}
