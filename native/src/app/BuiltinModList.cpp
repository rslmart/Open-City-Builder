#include "app/BuiltinModList.h"

#include "app/CamRules.h"
#include "app/RealisticRules.h"

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <sstream>

namespace native::mods {

namespace {

constexpr std::uint32_t kJobPairs = 0x27812841;        // building: jobs by wealth (purpose, count pairs)
constexpr std::uint32_t kSupplyPairs = 0x27812840;     // building: what it adds to supplies (purpose, count pairs)
constexpr std::uint32_t kCapacities = 0x27812834;      // building: capacity pairs (purpose, count)
constexpr std::uint32_t kPowerConsumed = 0x27812854;
constexpr std::uint32_t kWaterConsumed = 0xc8ed2d84;
constexpr std::uint32_t kAssessedValue = 0xe91a0b5f;   // the building value property taxes are figured from
constexpr std::uint32_t kPollutionAtCenter = 0x27812851;   // air, water, garbage, radiation
constexpr std::uint32_t kResidentialGroup = 0x67bddf0c;
constexpr std::uint32_t kCommercialGroup = 0x47bddf12;
constexpr std::uint32_t kIndustryGroup = 0xa7bddf17;
constexpr std::uint32_t kCivicGroup = 0x8a3858d8;
constexpr std::uint32_t kSimulatorGroup = 0xe7e2c2db, kTrafficTuning = 0xc9133286;
constexpr std::uint32_t kRoadCurve = 0xa92356b9;       // speed by load over capacity
constexpr std::uint32_t kKeptCurve = 0x4f43b9b9;       // our own property (sc4/TrafficSimulator.h kKeptCongestionCurve)
constexpr std::uint32_t kCommuteLimit = 0xa92356ba;    // the longest trip to work, in minutes
constexpr std::uint32_t kLongTrip = 0x4f43b9ba;        // our own property (sc4/TrafficSimulator.h)
constexpr std::uint32_t kPlacementGroup = 0x084344e0;  // the networks' placement tuning exemplars
constexpr std::uint32_t kBridgeGroup = 0xa82ca30f;
constexpr std::uint32_t kBridgeClearance = 0x482cb441;   // deck height over water

Rule Set(std::uint32_t group, std::uint32_t instance, std::uint32_t property, std::uint16_t type, bool list, std::vector<double> values) {
    Rule r;
    r.select.group = group;
    r.select.instances = {instance};
    r.property = property;
    r.valueType = type;
    r.list = list;
    r.values = std::move(values);
    return r;
}

Rule Fixed(Rule r) {
    r.followsAmount = false;
    return r;
}

Rule Scale(std::uint32_t type, std::uint32_t group, std::uint32_t having, std::uint32_t property, double factor, int first = 0,
           int stride = 1, int count = -1) {
    Rule r;
    r.op = Rule::Scale;
    r.select.type = type;
    r.select.group = group;
    r.select.having = having;
    r.property = property;
    r.factor = factor;
    r.first = first;
    r.stride = stride;
    r.count = count;
    r.onlyIfPresent = true;
    return r;
}

std::vector<Rule> OperaHouse() {
    return {Set(kCivicGroup, 0x032b0000, 0x2a499f85, kUint32, false, {303174145}),
            Set(kCivicGroup, 0x032b0000, 0x8922041b, kUint32, false, {25000}),
            Set(kCivicGroup, 0x032b0000, 0xea54d283, kUint32, true, {152604492}),
            Set(kCivicGroup, 0x032b0000, 0xea54d284, kUint32, true, {0}),
            Set(kCivicGroup, 0x032b0000, 0xea54d285, kUint32, true, {3931526326}),
            Set(kCivicGroup, 0x032b0000, 0xea54d286, kSint64, true, {6875})};
}

std::vector<Rule> LessAbandonment() {
    // the desirability a building's wealth level needs: $$ 50 -> 90, $$$ 50 -> 120 (Bones1's values at full strength)
    std::vector<Rule> rules;
    for (std::uint32_t instance : {0x1020u, 0x3120u, 0x3320u, 0x4400u})
        rules.push_back(Set(0x67cd5fa1, instance, 0x87cd6355, kSint32, false, {90}));
    for (std::uint32_t instance : {0x1030u, 0x3130u, 0x3330u})
        rules.push_back(Set(0x67cd5fa1, instance, 0x87cd6355, kSint32, false, {120}));
    return rules;
}

std::vector<Rule> PrivateSchools() {
    std::vector<Rule> rules;
    for (std::uint32_t instance : {0x03180000u, 0x03790000u, 0x037a0000u}) {
        rules.push_back(Set(kCivicGroup, instance, 0x8922041b, kUint32, false, {10000}));   // capacity
        rules.push_back(Set(kCivicGroup, instance, 0x4aa60ebc, kUint32, false, {10000}));   // capacity at full funding
        rules.push_back(Fixed(Set(kCivicGroup, instance, 0x691b42b3, kFloat, false, {896})));   // reach in meters
    }
    return rules;
}

std::vector<Rule> PrivateSchoolFunding() {
    // the shipped public schools' two budget items (school staff and school bus: the purposes the education simulator reads
    // a school's funding by) and their query window with both sliders (script 0x8a554483); the staff in proportion to the
    // students (x10 at 10,000) and a cost of 0.04 a student a month plus 140 for the buses at 10,000, both in proportion
    std::vector<Rule> rules;
    for (std::uint32_t instance : {0x03180000u, 0x03790000u, 0x037a0000u}) {
        rules.push_back(Fixed(Set(kCivicGroup, instance, 0xea54d283, kUint32, true, {152604492, 1246989510})));   // departments
        rules.push_back(Fixed(Set(kCivicGroup, instance, 0xea54d284, kUint32, true, {0, 1})));                   // line items
        rules.push_back(Fixed(Set(kCivicGroup, instance, 0xea54d285, kUint32, true, {3931526326, 1247171770})));   // purposes
        Rule cost = Set(kCivicGroup, instance, 0xea54d286, kSint64, true, {400, 140});
        cost.proportional = true;
        rules.push_back(cost);
        rules.push_back(Fixed(Set(kCivicGroup, instance, 0x2a499f85, kUint32, false, {2320843907})));   // the query window
        Rule staff;
        staff.op = Rule::Scale;
        staff.select.group = kCivicGroup;
        staff.select.instances = {instance};
        staff.property = kJobPairs;
        staff.factor = 10.0;
        staff.first = 1;
        staff.stride = 2;
        staff.onlyIfPresent = true;
        rules.push_back(staff);
    }
    return rules;
}

std::vector<Rule> IndustryJobs() {
    return {Scale(kExemplarType, kIndustryGroup, kCapacities, kCapacities, 2.0, 1, 2),   // the counts of the (purpose, count) pairs
            // the cohorts' own capacities too (the Jobs Doubler's files double only 00004100's; the others are overridden by
            // every building that uses them, but a plugin building that inherits one gets the scaled count)
            Scale(kCohortType, kIndustryGroup, kCapacities, kCapacities, 2.0, 1, 2),
            Scale(kCohortType, kIndustryGroup, 0, kPowerConsumed, 2.0),
            Scale(kCohortType, kIndustryGroup, 0, kWaterConsumed, 2.0),
            Scale(kCohortType, kIndustryGroup, 0, kAssessedValue, 2.0)};
}

// Realistic City: the workforces, and its slider's people and jobs of zoned buildings. A factor is the group's median box area per
// head as shipped (over all shipped buildings of that own wealth: 89, 68, 60, 64, 35, 25 and 26; base area x whole floors of 3.5 m, in
// industry 6 m) x 0.8 usable, over the real usable area per head. All wealth levels a building can hold are
// scaled alike: they are alternatives, and a lot's free room is figured from their shares (sc4/Lot.cpp GetAvailableCapacity).
// Homes: 37 m2 a person (English Housing Survey, Floor Space in English Homes, table 8.1: UK and France 37, Germany 35). Jobs:
// Homes and Communities Agency, Employment Density Guide, 3rd edition 2015. Left as shipped: R$$$ (roomy in life too), shops
// (inside the guide's range) and farms (their jobs go by land). Power, water, taxes, garbage and pollution stay per building: the
// building itself is no larger, and their totals are saved in the city. A plugin's building in another exemplar group keeps its own numbers.
std::vector<Rule> RealisticCity() {
    struct Group { std::uint32_t group, topPair; double factor; };
    const Group groups[] = {
        {kResidentialGroup, 0x1010, 0.35},   // R$: 16.0 m2 as shipped
        {kResidentialGroup, 0x1020, 0.7},    // R$$: 32.5
        {kCommercialGroup, 0x3320, 2.6},     // Co$$: 38.0, offices 12 m2 a job
        {kCommercialGroup, 0x3330, 2.8},     // Co$$$: 55.7, 12; held so that the largest tower (7,146 jobs) can still be built in a month
        {kIndustryGroup, 0x4200, 1.4},       // I-D: 62.4, industrial and manufacturing 36
        {kIndustryGroup, 0x4300, 1.8},       // I-M: 81.7, 36
        {kIndustryGroup, 0x4400, 1.35},      // I-HT: 79.4, light industrial 47
    };
    std::vector<Rule> rules = RealisticWorkforces();
    // Overfull roads: speed by load over capacity after the usual road formula, time = 1 + 0.15 x (load / capacity)^4 (US Bureau of Public
    // Roads, 1964), a little milder at three times. It is a formula for roads: the game's own curve (100, 65 and 30 % at 1, 2 and 3 times)
    // is kept beside it for stations, rail lines and the congestion map's colours.
    rules.push_back(Fixed(Set(kSimulatorGroup, kTrafficTuning, kRoadCurve, kFloat, true, {0, 1, 0.8, 1, 1, 0.87, 1.5, 0.57, 2, 0.29, 3, 0.12})));
    rules.push_back(Fixed(Set(kSimulatorGroup, kTrafficTuning, kKeptCurve, kFloat, true, {0, 1, 1, 1, 2, 0.65, 3, 0.3})));
    rules.push_back(Fixed(Set(kSimulatorGroup, kTrafficTuning, kCommuteLimit, kFloat, false, {15})));   // minutes, 6 as shipped: about 20 km, most of them on a highway
    rules.push_back(Fixed(Set(kSimulatorGroup, kTrafficTuning, kLongTrip, kFloat, false, {7})));   // and one of 7 minutes or more counts as long as can be
    for (const Group& g : groups)
        for (std::uint32_t type : {kExemplarType, kCohortType}) {
            Rule r = Scale(type, g.group, kCapacities, kCapacities, g.factor, 1, 2);
            r.select.topPair = g.topPair;
            r.minStrength = 0.001;   // the slider at 0: no record is touched
            rules.push_back(r);
        }
    // Demand, so that a city settles near one job per worker. As shipped a worker asks for 1.48 jobs (every education band's
    // percents add up to 147-149) and a job for 2 residents, of whom half work: cities end at 1.4-1.5 jobs per worker. Here a
    // worker asks for 0.96 job places and a job for 2.2, 2.1 or 2 home places by its wealth. Jobs ask for homes of their own wealth, and a
    // commuter takes only those (TrafficSimulator SetupTrip), so where homes fill up to what is asked, a wealth has 1 / (home places x
    // workers per home place) jobs per worker. Workers per home place are
    // 0.45-0.49, 0.41-0.43 and 0.42-0.44 for low, middle and high wealth: 0.93-1.01, 1.11-1.16 and 1.14-1.19 jobs each. At 2.3 for all it was
    // 1.05 and 0.95 for middle and high wealth, and low homes, which only get the land those two leave, stayed far behind their jobs (1.6).
    // Low homes hold the most people per tile, so the city keeps its size. High wealth's 2 is the shipped number: no
    // rule. By itself a worker's jobs bring about 0.8 workers; the placed buildings' jobs carry the rest of the growth. The mix of shops,
    // offices and industry a worker asks for stays as shipped. Saved totals follow through the links' shares (ModShares).
    constexpr std::uint32_t kDemandGroup = 0xc7bb4816, kWorkersAskJobs = 0x47bb3f30, kJobsAskResidents = 0x47bb3f32;
    Rule jobs = Scale(kExemplarType, kDemandGroup, 0, kWorkersAskJobs, 0.65, 1, 2);
    for (std::uint32_t wealth : {0x22110u, 0x22120u, 0x22130u})
        for (std::uint32_t band = 1; band <= 4; ++band) jobs.select.instances.push_back(wealth + band);   // Total WF by wealth and education
    Rule low = Scale(kExemplarType, kDemandGroup, 0, kJobsAskResidents, 1.1, 1, 2), middle = Scale(kExemplarType, kDemandGroup, 0, kJobsAskResidents, 1.05, 1, 2);
    low.select.instances = {0x22010}, middle.select.instances = {0x22020};   // Total Jobs by wealth
    for (Rule* r : {&jobs, &low, &middle}) {
        r->minStrength = 0.001;
        rules.push_back(*r);
    }
    return rules;
}

std::vector<Rule> IndustryPollution() {
    // air and water, of the buildings' cohorts and of the buildings and farm fields that carry their own. Every record is
    // scaled alike; the Jobs Doubler's files differ in three places: two cohorts' water figures set by hand
    // (80000029 16, 80000050 12) and the first farm field (00024100) left out.
    return {Scale(kCohortType, kIndustryGroup, 0, kPollutionAtCenter, 2.0, 0, 1, 2),
            Scale(kExemplarType, kIndustryGroup, 0, kPollutionAtCenter, 2.0, 0, 1, 2)};
}

std::vector<Rule> GentlerSlopes() {
    // per network: the slopes the BRF Tunnel and Slope Mod settles on (0 = the property is left as shipped)
    struct Network { std::uint32_t instance; float p07b36c71, p879d12e7, pc804dd87, pc804dd88, pc804dd9a; };
    const Network networks[] = {
        {0x0781214f, 40, 15, 12, 15, 1},   // Road
        {0x0814e612, 40, 2, 12, 2, 1},     // Rail
        {0x0be08c87, 40, 6, 16, 6, 1},     // Ground Highway
        {0x2b730a17, 0, 10, 12, 10, 1},    // Avenue
        {0x492a03a3, 0, 20, 12, 20, 1},    // Street
        {0x8bda0c2b, 40, 15, 12, 15, 1},   // One Way Road
        {0xa8433f6b, 40, 6, 16, 6, 1},     // Highway
        {0xcb79e089, 40, 5, 14, 5, 1},     // Elevated Rail
        {0xebe08882, 40, 5, 13, 5, 1},     // Monorail
    };
    std::vector<Rule> rules;
    for (const Network& n : networks) {
        if (n.p07b36c71 != 0) rules.push_back(Set(kPlacementGroup, n.instance, 0x07b36c71, kFloat, false, {n.p07b36c71}));
        rules.push_back(Set(kPlacementGroup, n.instance, 0x879d12e7, kFloat, false, {n.p879d12e7}));
        rules.push_back(Set(kPlacementGroup, n.instance, 0xc804dd87, kFloat, false, {n.pc804dd87}));   // the steepest slope
        rules.push_back(Set(kPlacementGroup, n.instance, 0xc804dd88, kFloat, false, {n.pc804dd88}));
        rules.push_back(Set(kPlacementGroup, n.instance, 0xc804dd9a, kFloat, false, {n.pc804dd9a}));
    }
    return rules;
}

std::vector<Rule> LowerBridges() {
    std::vector<Rule> rules;
    for (std::uint32_t instance : {0x00000001u, 0x00000003u, 0x00000004u, 0x00000005u, 0x00000006u, 0x00000007u, 0x00000008u,
                                   0x00000009u, 0x0000000au, 0x02000002u, 0x02000003u, 0x02000004u, 0x02000005u, 0x02000006u,
                                   0x02000007u, 0x02000008u, 0x02000009u, 0x0200000au, 0x0200000bu, 0x03000002u, 0x03000003u,
                                   0x03000004u, 0x03000005u, 0x04000001u, 0x04000002u, 0x04000003u, 0x04000004u, 0x04000005u,
                                   0x04000006u, 0x04000007u, 0x04000008u, 0x0a000002u, 0x0a000003u, 0x0a000004u, 0x0a000005u,
                                   0x0a000006u, 0x0a000007u, 0x0a000008u, 0x0a000009u, 0x0a00000au, 0x0a00000bu})
        rules.push_back(Set(kBridgeGroup, instance, kBridgeClearance, kFloat, false, {0}));
    // the large suspension bridges: wire and hanger textures that suit a low deck, from half the height down
    for (std::uint32_t instance : {0x02000003u, 0x0a000003u, 0x04000002u}) {
        Rule wire = Fixed(Set(kBridgeGroup, instance, 0x482cb45c, kUint32, false, {2947526400}));
        Rule hanger = Fixed(Set(kBridgeGroup, instance, 0x482cb45d, kUint32, false, {2947526144}));
        wire.minStrength = hanger.minStrength = 0.5;
        rules.push_back(wire);
        rules.push_back(hanger);
    }
    return rules;
}

// The automata tuning record. At x4: four times the cars (250) and people (512). Each road piece wants up to twice as many
// (0xcba58a5b-e: wanted number over traffic / capacity, a curve per network) and fills them more readily (0xcba5895b-e:
// the chance of a start per pass, and the share of the wanted number under which one starts). Trains and boats take the
// numbers of the Network Addon Mod's automata plugins at x4 and stop there: cars per train (passenger 3-8, freight 9-15
// shipped) and boats (20).
std::vector<Rule> BusierStreets() {
    constexpr std::uint32_t kAutomataGroup = 0xa998d30b;
    std::vector<Rule> rules = {Set(kAutomataGroup, 1, 0x4998c89f, kUint32, false, {1000}),
                               Set(kAutomataGroup, 1, 0x4998c904, kUint32, false, {2048})};
    for (Rule r : {Set(kAutomataGroup, 1, 0x8a441c9c, kUint8, true, {5, 15}), Set(kAutomataGroup, 1, 0xea441c97, kUint8, true, {9, 25}),
                   Set(kAutomataGroup, 1, 0x4998c90b, kUint32, false, {100})}) {
        r.upToModded = true;
        rules.push_back(r);
    }
    for (std::uint32_t network = 0; network < 4; ++network) {
        for (Rule r : {Scale(kExemplarType, kAutomataGroup, 0, 0xcba58a5b + network, 2.0, 1, 2),
                       Scale(kExemplarType, kAutomataGroup, 0, 0xcba5895b + network, 2.0, 0, 1, 2)}) {
            r.select.instances = {1};
            r.upToModded = true;
            rules.push_back(r);
        }
    }
    return rules;
}

// Clearer Map Colours: the data maps' scales (place, colour stops) and legends, a pair for each map and the same colours in both
// (the game reads them apart). Orange to brown: bad, or much of something bad; blue: good, or much of something that is neither
// (violet at the top of the volume maps); light: the middle, or little. Maps drawn on roads end bright, not dark. Written and
// checked by plans/open-city-builder/ocb-bench/mapcolours.py, which reads these lines back.
constexpr std::uint32_t kMapScale = 0x4a0b47e4, kMapLegend = 0x4a0b47f2;

Rule Colours(std::vector<std::uint32_t> views, std::uint32_t property, std::vector<double> values) {
    Rule r = Set(0x690f693f, 0, property, kUint32, true, std::move(values));
    for (std::uint32_t& view : views) view += 0x4a0b6800;   // the view's exemplar
    r.select.instances = std::move(views);
    return r;
}

std::vector<Rule> MapColours() {
    return {// mapcolours.py --emit: begin
            Colours({0x01}, kMapScale, {0, 0, 1, 0x996b340c, 51, 0x99d17a17, 102, 0x99f8d39b, 153, 0x99bcd6ef, 204,
                    0x993f7fcb, 255, 0x990a2a66}),
            Colours({0x02}, kMapScale, {0, 0x996b340c, 51, 0x99d17a17, 102, 0x99f8d39b, 153, 0x99bcd6ef, 204, 0x993f7fcb,
                    255, 0x990a2a66}),
            Colours({0x1b, 0x1c}, kMapScale, {0, 0x006b340c, 10, 0x666b340c, 48, 0x66d17a17, 86, 0x66f8d39b, 124,
                    0x66bcd6ef, 162, 0x663f7fcb, 200, 0x660a2a66}),
            Colours({0x28, 0x29, 0x2a, 0x32, 0x33, 0x34, 0x35, 0x36, 0x3c, 0x3d, 0x3e, 0x3f}, kMapScale, {128, 0x996b340c,
                    148, 0x99d17a17, 168, 0x99f8d39b, 188, 0x99bcd6ef, 208, 0x993f7fcb, 228, 0x990a2a66}),
            Colours({0x09}, kMapScale, {0, 0x000db6ff, 1, 0x990db6ff, 64, 0x99a6e4ff, 128, 0x99fff6d5, 191, 0x99ffc21f, 255,
                    0x99ff6a00}),
            Colours({0x08, 0x18}, kMapScale, {128, 0, 142, 0x99fbecc8, 165, 0x99f5c36b, 187, 0x99e3912a, 210, 0x99b9650f,
                    232, 0x9986440c, 255, 0x994f2708}),
            Colours({0x19}, kMapScale, {128, 0, 167, 0x99fbecc8, 185, 0x99f5c36b, 202, 0x99e3912a, 220, 0x99b9650f, 237,
                    0x9986440c, 255, 0x994f2708}),
            Colours({0x05}, kMapScale, {0, 0, 5, 0x99fbecc8, 44, 0x99f5c36b, 83, 0x99e3912a, 122, 0x99b9650f, 161,
                    0x9986440c, 200, 0x994f2708}),
            Colours({0x20}, kMapScale, {0, 0, 20, 0x99eaf2fb, 36, 0x99b0cbea, 52, 0x9974a3d8, 68, 0x993273bc, 84,
                    0x99124284, 100, 0x99041a42}),
            Colours({0x4c, 0x4d, 0x4e, 0x4f, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55}, kMapScale, {0, 0x00eefaff, 1, 0x30eefaff,
                    2, 0x99eefaff, 10, 0x99eefaff, 11, 0xbb6ae4ff, 31, 0xbb6ae4ff, 32, 0xbb1aadf5, 73, 0xbb1aadf5, 74,
                    0xbb5276fb, 148, 0xbb5276fb, 149, 0xbbb400d4, 255, 0xbbb400d4}),
            Colours({0x01, 0x02, 0x1b, 0x1c, 0x28, 0x29, 0x2a, 0x32, 0x33, 0x34, 0x35, 0x36, 0x3c, 0x3d, 0x3e, 0x3f},
                    kMapLegend, {0x996b340c, 0x99d17a17, 0x99f8d39b, 0x99bcd6ef, 0x993f7fcb, 0x990a2a66, 0, 0, 0}),
            Colours({0x09}, kMapLegend, {0x990db6ff, 0x99a6e4ff, 0x99fff6d5, 0x99ffc21f, 0x99ff6a00, 0, 0, 0, 0}),
            Colours({0x05, 0x08, 0x18, 0x19}, kMapLegend, {0x99fbecc8, 0x99f5c36b, 0x99e3912a, 0x99b9650f, 0x9986440c,
                    0x994f2708, 0, 0, 0}),
            Colours({0x20}, kMapLegend, {0x99eaf2fb, 0x99b0cbea, 0x9974a3d8, 0x993273bc, 0x99124284, 0x99041a42, 0, 0, 0}),
            Colours({0x4c, 0x4d, 0x4e, 0x4f, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55}, kMapLegend, {0x99eefaff, 0x996ae4ff,
                    0x991aadf5, 0x995276fb, 0x99b400d4, 0, 0, 0, 0})};   // mapcolours.py --emit: end
}

Amount MakeAmount(const char* label, const char* format, double min, double max, double step, double def, double shipped,
                  double modded, double scale = 1, bool thousands = false) {
    Amount a;
    a.label = label;
    a.format = format;
    a.min = min;
    a.max = max;
    a.step = step;
    a.def = def;
    a.shipped = shipped;
    a.modded = modded;
    a.scale = scale;
    a.thousands = thousands;
    return a;
}

}  // namespace

const char* CategoryName(Category category) {
    switch (category) {
        case kFixes: return "Fixes";
        case kCity: return "City";
        case kTransportation: return "Transportation";
        case kCheats: return "Cheats";
        case kCam: return "CAM";
        default: return "";
    }
}

const std::vector<BuiltinMod>& BuiltinMods() {
    static const std::vector<BuiltinMod> mods = {
        {"operahouse", "Opera House Fix",
         "The Opera House's audience capacity is large enough that it stops limiting the city's growth (Opera House Fix by "
         "Toroca). Bulldoze and rebuild an existing Opera House to use it.",
         kFixes, {}, OperaHouse()},
        {"ihjobs", "High-Tech Industry $$$ Jobs Fix",
         "High-tech industry offers the high-wealth jobs it was designed to: its job mix becomes 10/78/12 instead of 10/80/10, "
         "whose two equal shares made the game drop the $$$ jobs.",
         kFixes, {}, {Set(0xc7bb4816, 0x00004401, 0x47bb3f30, kUint32, true, {8208, 10, 8224, 78, 8240, 12, 19456, 100, 18688, 100})}},
        {"hippotankdemand", "Clinic and Power Plant Jobs Fix",
         "The Medical Clinic, Solar Power Plant and Nuclear Power Plant employ every wealth level they ask for: their job "
         "mixes lose the equal shares the game drops (HippoTank Demand Fix).",
         kFixes, {},
         {Set(0x07bddf1c, 0x03110000, kJobPairs, kUint32, true, {8208, 2, 8224, 5, 8240, 1, 6160, 2, 6176, 5, 6192, 1}),
          Set(0xc8dbccba, 0x1f3f0000, kJobPairs, kUint32, true, {8208, 22, 8224, 18, 8240, 8, 6160, 22, 6176, 18, 6192, 8}),
          Set(0xc8dbccba, 0x1f440000, kJobPairs, kUint32, true, {8208, 11, 8224, 12, 8240, 9, 6160, 11, 6176, 12, 6192, 9})}},
        {"spaceport", "Space Port Fix",
         "The Space Port supports the high-tech industry demand it promises (Space Port Fix).",
         kFixes, {}, {Set(kCivicGroup, 0x03840000, kSupplyPairs, kUint32, true, {19456, 150000})}},
        {"area51", "Area 5.1 and Air Force Base Together",
         "Area 5.1 and the Air Force Base can be built in the same city (Area 5.1 exclusion fix).",
         kFixes, {}, {Set(kCivicGroup, 0x03960000, 0xea2e078b, kUint32, false, {3806634496.0})}},
        {"privateschool", "Private School Fix",
         "Private schools hold more students and reach 896 m, so they stop crowding as the city grows (after RippleJet's "
         "Private Schools mod, 10,000 students). Bulldoze and rebuild an existing private school to use it.",
         kFixes, MakeAmount("Students per school", "%.0f", 2000, 20000, 1000, 10000, 1000, 10000, 0.001, true), PrivateSchools()},
        {"privateschoolfunding", "Private School Funding Sliders",
         "With the Private School Fix on, private schools get a funding slider and a bus slider like public schools: in "
         "their query window and the education budget. Funding sets how well they teach, the buses how far they reach; "
         "staff and costs follow the school's size (after RippleJet's Private Schools with Sliders). Bulldoze and rebuild "
         "existing private schools to use it.",
         kFixes, {}, PrivateSchoolFunding(), "privateschool"},
        {"crime", "Crime Doesn't Pay",
         "Police stations stop more of the crime in their reach, so a well-policed city stays safe as it grows (Crime "
         "Doesn't Pay).",
         kCity, {}, {Set(0xe7e2c2db, 0xc8e8f6c5, 0x8a0cbaab, kFloat, true, {0.0, 0.0, 100.0, 0.5, 200.0, 0.75, 255.0, 1.0})}},
        {"nokickout", "No Kickout of Lower Wealth",
         "Wealthier development no longer replaces lower-wealth buildings on its own; bulldoze a lot to let it upgrade "
         "(No Kickout Lower Wealth by Cori).",
         kCity, {},
         {Set(0xe7e2c2db, 0xe8da7677, 0x47e2c380, kUint32, true, {8192, 54576}),
          Set(0xe7e2c2db, 0xe8da7677, 0x47e2c540, kBool, false, {0}),
          Set(0xe7e2c2db, 0xe8da7677, 0x47e2c551, kSint32, false, {1})}},
        {"lessabandonment", "Less Abandonment",
         "Middle and high-wealth buildings only grow where the area is desirable enough to keep them, so fewer of them are "
         "abandoned later (Less Abandonment by Bones1: 90 for middle wealth, 120 for high wealth). The slider sets the "
         "middle-wealth figure; high wealth follows.",
         kCity, MakeAmount("Desirability needed", "%.0f", 60, 120, 5, 90, 50, 90), LessAbandonment()},
        {"fastcheetah", "Faster Cheetah",
         "The four speed buttons become one selector, < x40 (x35.2) >: the arrows, or Control with - and =, step through "
         "paused (x0), turtle (x1), llama (x2), cheetah (x40) and three faster cheetah paces (x80, x120, x160). The figure "
         "in brackets is the speed the city really runs at; a large city is held back by its simulation and gains little. "
         "Tutorial cities keep the buttons. Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"smoothframes", "Smoother Frames",
         "The simulator aims for 60 frames a second at all three speeds, where the shipped game aims for 15 to 30 and spends the "
         "rest of each frame simulating; paused behaviour is unchanged. Frames come about twice as often; at cheetah speed days "
         "run about as fast in cities up to 256 by 256, but with the faster cheetah settings and in 512 by 512 cities the "
         "simulation runs slower, because drawing is paid more often per day. "
         "The FPS cheat still overrides it. Takes effect when the speed changes or a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"simthread", "Simulation Thread",
         "The simulation runs on its own thread, so the picture goes on while the city is simulated, also while you scroll, zoom "
         "or turn. The city keeps running while you move the view, follow a car or fly, and neither Auto Save nor Save City stops "
         "the picture; a 512 city itself stands a second or two while it is saved. At cheetah speed with Faster Cheetah on, a "
         "Windows laptop drew about 110 pictures a second, not 15, in 256 and 512 cities, days about as before. Needs more memory: "
         "in a 512 about 350 MB at first, up to 850 MB after half an hour. A city's region picture is drawn when you leave it: "
         "8 seconds, not 3, for a 512. Smoother Frames does nothing with this; tutorial cities run as before. "
         "Experimental: tested on macOS and Windows, off with the Vulkan renderer. Takes effect when the game starts.",
         kCity, {}, {}, nullptr, true},
        {"viewmovesim", "City Keeps Running While the View Moves",
         "The shipped game stops the city's clock while the view keeps moving, until the buildings in view have been drawn "
         "for it: holding a scroll or flying the U-Drive-It helicopter stops time. With this on the city keeps running while "
         "the view moves; zooming and rotating still wait for the buildings. With Simulation Thread at work the city runs "
         "on through every move of the view anyway, and this adds nothing.",
         kCity, {}, {}, nullptr, true},
        {"moderncamera", "Modern Camera",
         "The mouse wheel zooms the city view smoothly instead of in six steps, and dragging with the middle mouse button "
         "tilts it between a low and a nearly top-down view (after UncleUncleRj's SC4 Modern Camera). Buildings are drawn "
         "for the shipped angles, so their faces look stretched at other tilts.",
         kCity, {}, {}, nullptr, true},
        {"hugecities", "512x512 Cities",
         "Lets the region screen combine four undeveloped large tiles into one city of 512 by 512 cells, four times a "
         "large city's land, and open such cities. Their saves use a format only Open City Builder reads; cities up to "
         "256 cells keep the shipped format. With this off, 512 cities stay in the region but do not open.",
         kCity, {}, {}, nullptr, true},
        {"giantcities", "1024x1024 Cities",
         "With 512x512 Cities on, lets the region screen combine four undeveloped 512 tiles into one city of 1024 by 1024 "
         "cells, sixteen times a large city's land, and open and save such cities. Split on the tile gives the four back. "
         "Experimental: a built-up city of this size needs a lot of memory. With this off, 1024 cities stay in the region "
         "but do not open.",
         kCity, {}, {}, "hugecities", true},
        {"hugegrowth", "Huge Cities Run at Large-City Pace",
         "With 512x512 Cities on, 512 and 1024 cities develop as fast for their land as a large city does: each day "
         "their developers try four (512) or sixteen (1024) times as many lots, with as much more time and construction "
         "for it. Traffic updates, declining lots and the chances of a random fire scale too. Cities up to 256 "
         "cells run as before. Takes effect when a city is opened.",
         kCity, {}, {}, "hugecities", true},
        {"keptshadows", "Kept Building Shadows",
         "The shapes of the building shadows are kept from one frame to the next and worked out again only when something they "
         "depend on changed, where the port otherwise works them out for every frame. The picture is the same; large cities "
         "with many buildings in view run a little faster and use some more memory. Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"modernbase", "Faster Far Views",
         "Big cities are drawn faster at the two farthest zooms; the picture is the same. It uses more graphics memory, at "
         "most 1.25 GB: a city that would need more is drawn as without it. Needs the OpenGL renderer, not Vulkan or "
         "software rendering. Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"realistic", "Realistic City",
         "The Taxes window shows, for homes, shops and industry, the highest tax rate your city still accepts, and a rate "
         "you chose above it in red. Demand goes by your highest rate of the last months (90 days as shipped), so a lower "
         "rate takes that long to count. A small one-way roundabout (2x2 to 5x5 cells; a 4x4 or 5x5 with nothing built in its middle) "
         "loses no road capacity as other junctions do. "
         "A highway ramp of one lane carries 1,200 cars instead of 4,000, and where a highway crosses a road on a bridge each has its "
         "own traffic, for routes and jams; the figures shown there are for both. Roads filled beyond their capacity get much slower, and people look for work up to 15 minutes away instead of 6. The cars you see slow down where a road is full. "
         "A freight truck takes up as much road capacity as two cars. "
         "Where jobs cluster, drivers need time to park, so garages, stations and bus stops nearby help. "
         "People also drive to shops, so shops near homes save traffic. "
         "An abandoned building makes the blocks around it less wanted, more so the longer it stands empty, until it is used again or demolished. "
         "Crime gathers in hot spots, and a police station helps most when it stands near one. "
         "Pointing at a road names its junction. Schools, "
         "hospitals, landmarks, power plants and other placed buildings offer jobs in realistic numbers, and every building's jobs of each wealth reach the commute. The slider does the same for zoned "
         "buildings by their size: fewer people in low- and medium-wealth homes, more jobs in offices and industry; above 0% it "
         "replaces the Industry Jobs Multiplier. A city founded without the slider, or saved once with it at 0%, keeps the game's numbers in its zoned buildings, new ones too; there the slider changes demand only. Not made to go with CAM Demand, which sets some of the same demand. Takes effect when the game starts.",
         kCity, MakeAmount("People and jobs", "%.0f%%", 0, 100, 10, 100, 0, 100), RealisticCity(), nullptr, false, true},
        {"mapcolours", "Clearer Map Colours",
         "The data maps use blue to orange instead of red to green, so that they can also be read with colour blindness: orange "
         "and brown for what is bad, blue for what is good, light in between. Takes effect when the game starts.",
         kCity, {}, MapColours()},
        {"routebatches", "Traffic on Several Cores",
         "Finds the routes of up to 256 homes together, on several processor cores, instead of one home after another. All homes of "
         "a group see the roads and jobs as they were before it, so traffic comes out a little different from the shipped game's. In "
         "cities up to 512x512 it aims to finish the route searches in about half as many game days: new roads and workplaces are "
         "taken up in little more than half the time, but the game does not run faster for it. In 1024x1024 cities it searches at "
         "the usual rate instead, so that game days pass faster, and there it is on unless you turn it off. A large city can stop "
         "for a moment while it searches. Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true, false, 512},
        {"lotfill", "Lots Filled In",
         "Narrow open strips between lots and the edge of built-up land get lawns, trees, bushes and fences in the style of the "
         "lots beside them. Only the picture changes: the city, its saves and your clicks know nothing of them. "
         "Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"roadstyles", "More Road Types",
         "Press Tab with the road tool for a road with a turning lane, which carries a quarter more cars at the same price; drag it "
         "along an old road to change that. Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"roadtunnels", "Road Tunnels Anywhere",
         "Press Tab with the road tool until the pointer says Tunnel, then drag straight from start to end: the road goes into a "
         "small hill at each end and passes under whatever lies between, water too. Both ends need open, dry ground. It costs "
         "100 a step under land and 200 under water. Takes effect when a city is opened.",
         kCity, {}, {}, nullptr, true},
        {"industryjobs", "Industry Jobs Multiplier",
         "Industrial buildings offer more jobs, and use power and water and pay taxes in proportion, so an industrial city "
         "balances as before (Jobs Doubler by Bones1, x2). Existing industry changes too, the next time you open the city. Realistic City's "
         "slider above 0% takes its place.",
         kCity, MakeAmount("Jobs per building", "x%.1f", 1.5, 4, 0.5, 2, 1, 2, 10), IndustryJobs(), nullptr, false, true},
        {"industrypollution", "Industry Pollution Grows with Jobs",
         "With the Industry Jobs Multiplier on, industrial buildings also make air and water pollution in proportion to "
         "their jobs (the Jobs Doubler's pollution option).",
         kCity, {}, IndustryPollution(), "industryjobs"},
        {"nodemolitionanim", "No Demolition Animation",
         "Bulldozed buildings, roads and props go at once, without the dust cloud and its sound; the rubble is left as "
         "usual (after null 45's Disable Demolition Animation).",
         kCity, {}, {}, nullptr, true},
        {"noplopsmoke", "No Smoke When Placing a Lot",
         "A building placed with a building tool appears without the puff of smoke and dust (after null 45's Disable Lot "
         "Plop Smoke).",
         kCity, {}, {}, nullptr, true},
        {"quietcrews", "Quiet Road Crews",
         "Roads, rails and pipes are built without the construction crew's sounds (after null 45's Disable Network "
         "Construction Sounds).",
         kCity, {}, {}, nullptr, true},
        {"gamblingincome", "Gambling Income Grows with the City",
         "Legalized Gambling earns $250 a month plus 2, 3 and 5 cents per low, middle and high-wealth resident, instead "
         "of a fixed sum (after null 45's Legalize Gambling Ordinance Upgrade).",
         kCity, {}, {}, nullptr, true},
        {"gentleslopes", "Gentler Slopes",
         "Roads, rails and highways climb hills at realistic grades and tunnel sooner, as with the BRF Tunnel and Slope Mod "
         "(steepest road 12). Lower the figure for gentler slopes.",
         kTransportation, MakeAmount("Steepest road", "%.0f", 12, 30, 1, 12, 35, 12), GentlerSlopes()},
        {"lowbridges", "Lower Bridges",
         "Bridges cross water at a lower height (Bridge Height Mod: deck at the water's level). The slider sets the height "
         "as a share of the shipped one.",
         kTransportation, MakeAmount("Bridge height", "%.0f%%", 0, 100, 10, 0, 100, 0, 0.1), LowerBridges()},
        {"busierstreets", "Busier Streets",
         "x1 is close to real life. Higher steps are livelier. Quiet side streets stay emptier. "
         "More cars and people in the streets: at x4 up to 1,000 cars and 2,048 people instead of 250 and 512. Also longer "
         "trains and room for 100 boats instead of 20 (no more of either past x4). The city's traffic and commutes are "
         "figured as before. A plugin with its own automata settings keeps its own train and boat numbers. After it is "
         "turned off or set lower, the extra cars are gone when a city is loaded. Takes effect when the game starts.",
         kTransportation, MakeAmount("Traffic shown", "x%.0f", 1, 8, 1, 2, 1, 4), BusierStreets()},
        {"nopower", "No Power Needed",
         "Buildings grow and work without power, as with the FightThePower cheat. Unlike the typed cheat, which stays in "
         "a city for good, turning this off brings the need for power back.",
         kCheats, {}, {}, nullptr, true},
        {"nowater", "No Water Needed",
         "Buildings grow and work without water, as with the HowDryIAm cheat. Unlike the typed cheat, which stays in a city "
         "for good, turning this off brings the need for water back.",
         kCheats, {}, {}, nullptr, true},
        {"unlimitedmoney", "Unlimited Money",
         "The treasury never drops below $1,000,000: what you spend still shows on the budget, and the balance is topped "
         "back up.",
         kCheats, {}, {}, nullptr, true},
        {"allrewards", "All Rewards Available",
         "Every reward and special building can be built from the start, as after the \"You don't deserve it\" cheat; "
         "unique ones still once per city.",
         kCheats, {}, {}, nullptr, true},
        {"mayorterraform", "Terraforming in Mayor Mode",
         "The God Mode button opens the whole god panel in a city that has been founded, terraforming tools included, "
         "as a Shift + Ctrl + Alt click on it does in the shipped game.",
         kCheats, {}, {}, nullptr, true},
        {"camdemand", "CAM Demand",
         "Demand caps, job mixes and the workforce by education as the Colossus Addon Mod sets them, so a city can keep "
         "growing far past the shipped caps.",
         kCam, {}, CamDemand()},
        {"camplaystyle", "CAM Growth Stages",
         "Residential and commercial lots grow through 15 stages and industry through 10, instead of 8, with the "
         "desirability each stage needs as in the Colossus Addon Mod's PlayStyle Extended; middle and high wealth need "
         "desirability 90 and 120, and slopes count against a lot. The higher stages need CAM's building packs or other "
         "large growables.",
         kCam, {}, CamPlayStyle()},
        {"cambudget", "CAM Taxes and Income",
         "Default tax rates of 9, 8.5 and 8 percent for low, middle and high wealth, and the Colossus Addon Mod's income "
         "and cost factors.",
         kCam, {}, CamBudget()},
        {"campolice", "CAM Police and Crime",
         "Police strikes are rarer and police keep working through them, jails reach full effect sooner, and stations "
         "prevent more crime, as the Colossus Addon Mod sets them (the crime part is the same as Crime Doesn't Pay).",
         kCam, {}, CamPolice()},
        {"camresidential", "CAM Residents",
         "More residents work at a given life expectancy, and education fades more slowly, as the Colossus Addon Mod sets "
         "them.",
         kCam, {}, CamResidential()},
        {"camutilities", "CAM Water Pumps",
         "Water pumps look for ground water within 10 cells and surface water within 20, instead of the whole city, as the "
         "Colossus Addon Mod sets them.",
         kCam, {}, CamUtilities()},
    };
    return mods;
}

const BuiltinMod* FindBuiltinMod(const std::string& key) {
    for (const BuiltinMod& mod : BuiltinMods())
        if (key == mod.key) return &mod;
    return nullptr;
}

int ModSlot(const std::string& key) {
    static const char* const slots[] = {"operahouse", "ihjobs", "hippotankdemand", "spaceport", "crime", "area51", "nokickout",
                                        "lessabandonment", "privateschool", "industryjobs", "industrypollution", "gentleslopes",
                                        "lowbridges", "privateschoolfunding", "viewmovesim", "hugecities",
                                        "nodemolitionanim", "noplopsmoke", "quietcrews", "gamblingincome",
                                        "nopower", "nowater", "unlimitedmoney", "mayorterraform", "allrewards",
                                        "camdemand", "cambudget", "campolice", "camresidential", "camutilities", "camplaystyle",
                                        "fastcheetah", "giantcities", "smoothframes", "moderncamera", "hugegrowth",
                                        "keptshadows", "simthread", "realistic", "busierstreets", "routebatches",
                                        "lotfill", "mapcolours", "roadstyles", "roadtunnels", "modernbase"};
    for (int i = 0; i < static_cast<int>(std::size(slots)); ++i)
        if (key == slots[i]) return i;
    return -1;
}

double Choices::AmountOf(const BuiltinMod& mod) const {
    const BuiltinMod* source = mod.with ? FindBuiltinMod(mod.with) : &mod;
    if (!source || !source->amount.Present()) return 0;
    const auto it = amounts.find(source->key);
    return source->amount.Clamp(it == amounts.end() ? source->amount.def : it->second);
}

Choices ParseChoices(const std::string& text) {
    Choices choices;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = line.substr(0, eq), value = line.substr(eq + 1);
        const auto dot = name.find('.');
        if (dot == std::string::npos) {
            if (value == "1") choices.on.insert(name);
            if (value == "0") choices.off.insert(name);
        } else {   // KEY.amount; any other word is a lab setting, under its whole name (WithLabSettings)
            char* end = nullptr;
            const double v = std::strtod(value.c_str(), &end);
            if (end != value.c_str()) choices.amounts[name.substr(dot + 1) == "amount" ? name.substr(0, dot) : name] = v;
        }
    }
    return choices;
}

std::string FormatChoices(const Choices& choices) {
    std::string out;
    char text[64];
    for (const BuiltinMod& mod : BuiltinMods()) {
        const bool on = choices.on.count(mod.key) != 0;
        if (on || choices.off.count(mod.key) || !mod.onAbove) out += std::string(mod.key) + "=" + (on ? "1" : "0") + "\n";
        if (mod.amount.Present()) {
            std::snprintf(text, sizeof text, "%g", choices.AmountOf(mod));
            out += std::string(mod.key) + ".amount=" + text + "\n";
        }
    }
    return out;
}

bool ModOnIn(const Choices& choices, const BuiltinMod& mod, int cells) {
    if (choices.on.count(mod.key)) return true;
    return mod.onAbove != 0 && cells > mod.onAbove && !choices.off.count(mod.key);
}

void TakeBox(Choices& choices, const Choices& saved, const BuiltinMod& mod, bool checked, int cells) {
    if (mod.onAbove && !saved.on.count(mod.key) && !saved.off.count(mod.key) && checked == ModOnIn(saved, mod, cells)) return;
    (checked ? choices.on : choices.off).insert(mod.key);
}

namespace {
// Realistic City's settings for test runs, by hand in mods.conf (the Mods window drops them when it saves): realistic.commute=MINUTES and
// realistic.longtrip=MINUTES (kCommuteLimit, kLongTrip),
// realistic.oldcurve=1 for the game's congestion curve on the roads too, realistic.noempty=1 (NativeEmptyBuildingsOn),
// realistic.countlower=1 (NativeCountLowerOn), realistic.sparelimit=PERCENT (NativeSpareLimit), realistic.secondsearch=0,
// realistic.failedfirst=0 and realistic.unnumbered=0 (NativeSpareRules), realistic.parking=MINUTES (NativeParkingMinutes),
// realistic.truckweight=N (NativeTruckWeight),
// realistic.slowcars=0 and realistic.slowfloor=PERCENT (NativeSlowCarFloor),
// realistic.shoppers=N (NativeShoppers), realistic.shopgroups=N (NativeShopGroups).
std::vector<Rule> WithLabSettings(std::vector<Rule> rules, const Choices& choices) {
    const auto setting = [&](const char* name) { const auto it = choices.amounts.find(name); return it == choices.amounts.end() ? 0.0 : it->second; };
    if (setting("realistic.oldcurve") == 1) std::erase_if(rules, [](const Rule& r) { return r.property == kRoadCurve; });
    if (const double minutes = setting("realistic.commute"); minutes > 0)
        for (Rule& r : rules)
            if (r.property == kCommuteLimit) r.values = {minutes};
    if (const double minutes = setting("realistic.longtrip"); minutes > 0)
        for (Rule& r : rules)
            if (r.property == kLongTrip) r.values = {minutes};
    return rules;
}
}  // namespace

std::map<Key, Record> BuildRecords(const Choices& choices, const RecordSource& source, std::vector<std::string>* log) {
    std::map<Key, Record> records;
    const BuiltinMod* realistic = FindBuiltinMod("realistic");   // its slider sets industry's jobs instead of the multiplier
    const bool jobsSet = choices.on.count("realistic") && realistic && choices.AmountOf(*realistic) > 0;
    for (const BuiltinMod& mod : BuiltinMods()) {
        if (!choices.on.count(mod.key) || (mod.with && !choices.on.count(mod.with))) continue;
        if (jobsSet && (std::string(mod.key) == "industryjobs" || (mod.with && std::string(mod.with) == "industryjobs"))) continue;
        const BuiltinMod* amountSource = mod.with ? FindBuiltinMod(mod.with) : &mod;
        const double amount = choices.AmountOf(mod);
        const double strength = amountSource ? amountSource->amount.Strength(amount) : 1.0;
        const double ratio = amountSource && amountSource->amount.Present() && amountSource->amount.modded != 0
                                 ? amount / amountSource->amount.modded : 1.0;
        std::vector<Key> missing;
        Apply(&mod == realistic ? WithLabSettings(mod.rules, choices) : mod.rules, strength, source, records, &missing, ratio);
        if (log) {
            for (const Key& key : missing) {
                char text[160];
                std::snprintf(text, sizeof text, "%s: record %08x %08x %08x not found, skipped", mod.key, std::get<0>(key),
                              std::get<1>(key), std::get<2>(key));
                log->push_back(text);
            }
        }
    }
    return records;
}

std::set<Key> ReadOnce(const Choices& choices, const RecordSource& source, const std::map<Key, Record>& records) {
    Choices cam = choices;
    for (const BuiltinMod& mod : BuiltinMods())
        if (mod.category != kCam) cam.on.erase(mod.key);
    const std::map<Key, Record> twice = BuildRecords(cam, source);
    std::set<Key> once;
    for (const auto& [key, record] : records)
        if (!twice.count(key)) once.insert(key);
    return once;
}

std::map<std::pair<Key, std::uint32_t>, PairChange> PairChanges(const Choices& choices, const RecordSource& source, std::map<Key, Record>& records) {
    std::map<std::pair<Key, std::uint32_t>, PairChange> changes;
    Choices others = choices;
    for (const BuiltinMod& mod : BuiltinMods())
        if (mod.counted) others.on.erase(mod.key);
    if (others.on == choices.on) return changes;
    std::map<Key, Record> before = BuildRecords(others, source);
    for (auto& [key, record] : records) {
        std::vector<std::uint8_t> bytes;
        if (!before.count(key) && !(source.load(key, bytes) && Parse(bytes, before[key]))) continue;
        for (std::uint32_t property : {kCapacities, kSupplyPairs, kJobPairs, 0x47bb3f30u, 0x47bb3f32u}) {   // and the demand links' percents
            const Property* with = record.Find(property);
            const Property* without = before[key].Find(property);
            if (with && (!without || without->values != with->values))
                changes[{key, property}] = {without ? without->values : std::vector<double>{}, with->values};
        }
    }
    return changes;
}

}  // namespace native::mods
