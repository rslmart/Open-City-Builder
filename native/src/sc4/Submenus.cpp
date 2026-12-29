// memo.submenus.dll written natively; see Submenus.h. Rules and ids from the DLL's source (SubmenusDllDirector.cpp,
// Categorization.cpp, MenuIds.h of submenus-dll 2.1.2).
#include "sc4/Submenus.h"

#include <cstdio>
#include <map>
#include <set>
#include <stack>
#include <utility>
#include <vector>

#include "gz/cGZPersistResourceKeyList.h"
#include "gz/cIGZVariant.h"
#include "sc4/DllMods.h"
#include "sc4/Exemplar.h"
#include "sc4/SCProperty.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/ServiceLocator.h"

namespace sc4::submenus {
namespace {

// Toolbar buttons (MenuIds.h).
constexpr std::uint32_t kZoneR = 0x29920899, kZoneC = 0xa998af42, kZoneI = 0xc998af00;
constexpr std::uint32_t kRoadway = 0x6999bf56, kHighway = 0x31, kRail = 0x29, kMiscTransit = 0x299237bf, kAirport = 0xe99234b3,
                        kSeaport = 0xa99234a6;
constexpr std::uint32_t kPower = 0x35, kWater = 0x39, kGarbage = 0x40;
constexpr std::uint32_t kPolice = 0x37, kFire = 0x38, kEducation = 0x42, kHealth = 0x89dd5405, kLandmark = 0x09930709, kPark = 0x3;
constexpr std::uint32_t kNamControllerMarker = 0x6a47ffff;
constexpr std::uint32_t kTopLevel[] = {kFloraButton, kZoneR, kZoneC, kZoneI, kRoadway, kHighway, kRail, kMiscTransit, kAirport,
                                       kSeaport, kPower, kWater, kGarbage, kPolice, kFire, kEducation, kHealth, kLandmark,
                                       kRewardButton, kPark};

// Building properties.
constexpr std::uint32_t kOccupantGroups = 0xaa1dd396, kSubmenuParents = 0xaa1dd399, kCapacitySatisfied = 0x27812834;
constexpr std::uint32_t kBudgetDepartment = 0xea54d283, kDeptHealthCoverage = 0xaa538cb3, kDeptGovernment = 0xea59717a;
constexpr std::uint32_t kOccupantSize = 0x27812810, kPowerPlantType = 0x27812853, kConditional = 0xea3209f8;
constexpr std::uint32_t kPatientCapacity = 0x69220415, kQueryGuid = 0x2a499f85, kQueryRadioStation = 0x0a8b9c43;
constexpr std::uint32_t kLotResourceKey = 0xea260589, kItemIcon = 0x8a2602b8;

// Occupant groups.
enum : std::uint32_t {
    OgRail = 0x1300, OgBus = 0x1301, OgSubway = 0x1302, OgLightrail = 0x1303, OgPassengerRail = 0x1305, OgFreightRail = 0x1306,
    OgMonorail = 0x1307, OgCarFerry = 0x1308, OgPassengerFerry = 0x1309, OgMiscTransit = 0x130a, OgAirport = 0x1508,
    OgSeaport = 0x1509, OgWaterTransit = 0x1519, OgBteGlr = 0xb5c00df9, OgBteHybridRailway = 0xb5c00dfa,
    OgBteWaterfront = 0xb5c00dd6, OgBteInlandWaterways = 0xb5c00dd8, OgSgWaterway = 0xb5c00185, OgPower = 0x1400,
    OgPolice = 0x1500, OgJail = 0x1501, OgPoliceBig = 0x150d, OgPoliceSmall = 0x150e, OgPoliceDeluxe = 0x1515,
    OgPoliceKiosk = 0x1516, OgSchool = 0x1503, OgCollege = 0x1504, OgLibrary = 0x1505, OgMuseum = 0x1506,
    OgSchoolElementary = 0x150f, OgSchoolHigh = 0x1510, OgSchoolPrivate = 0x1514, OgHealth = 0x1507, OgClinic = 0x1512,
    OgHospital = 0x1513, OgHealthLarge = 0x151a, OgHealthOther = 0x151c, OgAmbulanceMaker = 0x1904, OgLandmark = 0x150a,
    OgR1 = 0x11010, OgR2 = 0x11020, OgR3 = 0x11030, OgCs1 = 0x13110, OgCs2 = 0x13120, OgCs3 = 0x13130, OgCo2 = 0x13320,
    OgCo3 = 0x13330, OgIa = 0x14100, OgId = 0x14200, OgIm = 0x14300, OgIht = 0x14400, OgReward = 0x150b, OgMayorHouse = 0x1938,
    OgCourthouse = 0x1511, OgBureaucracy = 0x1905, OgStockExchange = 0x1913, OgConventionCrowd = 0x1921, OgWorship = 0x1907,
    OgCemetery = 0x1700, OgBteReligious = 0xb5c00ddf, OgStadium = 0x1906, OgNiteClub = 0x1908, OgOpera = 0x1909,
    OgTvStation = 0x1910, OgZoo = 0x1702, OgStateFair = 0x1925, OgCasino = 0x1940, OgSgEntertainment = 0xb5c00157,
    OgBteCommEntertainment = 0xb5c00a0a, OgPark = 0x1006,
};

// Submenus with sorting rules (the DLL's standard submenus).
enum : std::uint32_t {
    kPassengerRail = 0x35380c75, kFreightRail = 0x3557f0a1, kYards = 0x39ba25c7, kHybridRailway = 0x2b294cc2,
    kMonorail = 0x3a1d9854, kBus = 0x1fdde184, kGlr = 0x26b51b28, kElRail = 0x244f77e1, kSubwaySub = 0x231a97d3,
    kMultiModal = 0x322c7959, kPortFerry = 0x07047b22, kCanal = 0x03c6629c, kWaterfront = 0x84d42cd6,
    kEnergyDirty = 0x4b465151, kEnergyClean = 0xcde0316b, kMiscPower = 0xd013f32d, kPoliceSmall = 0x65d88585,
    kPoliceLarge = 0x7d6dc8bc, kPoliceDeluxe = 0x8157ca0e, kElementary = 0x9fe5c428, kHighSchool = 0xa08063d0,
    kCollegeSub = 0xac706063, kLibraryMuseum = 0xaedd9faa, kHealthSmall = 0xb1f7ac5b, kHealthMedium = 0xb7b594d6,
    kHealthLarge = 0xbc251b69, kGovernment = 0x9faf7a3b, kReligion = 0x26eb3057, kEntertainment = 0xbe9fda0c,
    kR1 = 0x93dadfe9, kR2 = 0x984e5034, kR3 = 0x9f83f133, kCs1 = 0x11bf1ca9, kCs2 = 0x24c43253, kCs3 = 0x9bdefe2b,
    kCo2 = 0xa7ff7cf0, kCo3 = 0xe27b7ef6, kIa = 0xc220b7d8, kId = 0x62d82695, kIm = 0x68b3e5fd, kIht = 0x954e20fe,
};
constexpr std::uint32_t kAutoPrefilled[] = {
    kR1, kR2, kR3, kCs1, kCs2, kCs3, kCo2, kCo3, kIa, kId, kIm, kIht, kFreightRail, kPassengerRail, kMonorail, kHybridRailway,
    kYards, kBus, kSubwaySub, kElRail, kGlr, kMultiModal, kPortFerry, kCanal, kWaterfront, kEnergyDirty, kEnergyClean,
    kMiscPower, kPoliceSmall, kPoliceLarge, kPoliceDeluxe, kElementary, kHighSchool, kCollegeSub, kLibraryMuseum,
    kHealthSmall, kHealthMedium, kHealthLarge, kGovernment, kReligion, kEntertainment,
};

bool g_tutorial = false;
bool g_initialized = false;   // the DLL scans once per run (its "TODO reinitialize for each city")
int g_unreachable = 0;
std::set<std::uint32_t> g_reachable;
std::set<std::uint32_t> g_empty;
std::map<std::uint32_t, std::uint32_t> g_links;                 // submenu button -> parent
std::map<std::uint32_t, std::set<std::uint32_t>> g_children;    // parent -> submenu buttons
std::set<std::uint32_t> g_nonempty;
std::map<std::uint32_t, std::stack<std::uint32_t>> g_layers;
std::uint32_t g_frames[5] = {0x14215ed0, 0x14215ed1, 0x14215ed2, 0x14215ed3, 0x14215ed4};   // flora, zone, transport, utility, civic

// The DLL's PropertyUtil::arrayForeach: a Uint32 or a Uint32 array property.
std::vector<std::uint32_t> Uints(const cISCPropertyHolder* holder, std::uint32_t id) {
    std::vector<std::uint32_t> out;
    const cISCProperty* property = holder ? holder->GetProperty(id) : nullptr;
    const cIGZVariant* v = property ? property->GetPropertyValue() : nullptr;
    if (!v) return out;
    if (v->GetType() == cIGZVariant::kTypeUint32) {
        std::uint32_t value = 0;
        cSCPropertyHelp::GetPropertyValue(holder, id, value);
        out.push_back(value);
    } else if (v->GetType() == (cIGZVariant::kTypeUint32 | cIGZVariant::kTypeArrayFlag) && v->GetCount() > 0) {
        out.assign(v->RefUint32(), v->RefUint32() + v->GetCount());
    }
    return out;
}
bool Contains(const cISCPropertyHolder* holder, std::uint32_t id, std::uint32_t value) {
    for (std::uint32_t v : Uints(holder, id)) if (v == value) return true;
    return false;
}
bool HeightBelow(const cISCPropertyHolder* holder, float height) {
    const cISCProperty* property = holder->GetProperty(kOccupantSize);
    const cIGZVariant* v = property ? property->GetPropertyValue() : nullptr;
    if (!v || v->GetType() != (cIGZVariant::kTypeFloat32 | cIGZVariant::kTypeArrayFlag) || v->GetCount() != 3) return false;
    return v->RefFloat32()[1] <= height;
}
bool PatientCapacityAbove(const cISCPropertyHolder* holder, std::uint32_t threshold) {
    std::uint32_t capacity = threshold;
    return holder->HasProperty(kPatientCapacity) && cSCPropertyHelp::GetPropertyValue(holder, kPatientCapacity, capacity) &&
           capacity > threshold;
}
bool Conditional(const cISCPropertyHolder* holder) {
    bool value = false;
    cSCPropertyHelp::GetPropertyValue(holder, kConditional, value);
    return value;
}
bool TopLevel(std::uint32_t id) {
    for (std::uint32_t b : kTopLevel) if (b == id) return true;
    return false;
}
// The building names a reachable submenu of its own (Item Submenu Parent ID on a building, 0xaa1dd399).
bool HasReachableParent(const cISCPropertyHolder* holder) {
    for (std::uint32_t id : Uints(holder, kSubmenuParents)) if (g_reachable.count(id)) return true;
    return false;
}

// Categorization::belongsToSubmenu.
bool InSubmenu(const cISCPropertyHolder* h, std::uint32_t submenu) {
    if (!g_reachable.count(submenu)) return false;
    if (h->HasProperty(kSubmenuParents) && HasReachableParent(h)) return Contains(h, kSubmenuParents, submenu);
    const std::vector<std::uint32_t> groups = Uints(h, kOccupantGroups);
    auto has = [&](std::uint32_t og) { for (std::uint32_t g : groups) if (g == og) return true; return false; };
    auto any = [&](std::initializer_list<std::uint32_t> list) { for (std::uint32_t og : list) if (has(og)) return true; return false; };
    auto all = [&](std::initializer_list<std::uint32_t> list) { for (std::uint32_t og : list) if (!has(og)) return false; return true; };
    auto plant = [&](std::initializer_list<std::uint32_t> types) {
        for (std::uint32_t t : types) if (Contains(h, kPowerPlantType, t)) return true;
        return false;
    };
    const bool capacity = h->HasProperty(kCapacitySatisfied);
    switch (submenu) {
        case kCs1: return all({OgLandmark, OgCs1}) && capacity;
        case kCs2: return all({OgLandmark, OgCs2}) && capacity;
        case kCs3: return all({OgLandmark, OgCs3}) && capacity;
        case kCo2: return all({OgLandmark, OgCo2}) && capacity;
        case kCo3: return all({OgLandmark, OgCo3}) && capacity;
        case kIa: return all({OgLandmark, OgIa}) && capacity;
        case kId: return all({OgLandmark, OgId}) && capacity;
        case kIm: return all({OgLandmark, OgIm}) && capacity;
        case kIht: return all({OgLandmark, OgIht}) && capacity;
        case kR1: return all({OgLandmark, OgR1}) && capacity;
        case kR2: return all({OgLandmark, OgR2}) && capacity;
        case kR3: return all({OgLandmark, OgR3}) && capacity;
        case kFreightRail: return all({OgRail, OgFreightRail}) && !any({OgAirport, OgSeaport});
        case kPassengerRail:
            return all({OgRail, OgPassengerRail}) && !any({OgMonorail, OgBteHybridRailway, OgAirport, OgSeaport, OgLightrail});
        case kMonorail: return all({OgRail, OgMonorail}) && !any({OgPassengerRail, OgBteHybridRailway, OgAirport, OgSeaport, OgLightrail});
        case kHybridRailway:
            return has(OgRail) && (all({OgMonorail, OgPassengerRail}) || has(OgBteHybridRailway)) && !any({OgAirport, OgSeaport, OgLightrail});
        case kYards:
            return has(OgRail) && !any({OgPassengerRail, OgFreightRail, OgMonorail, OgAirport, OgSeaport, OgBus, OgSubway, OgLightrail});
        case kBus: return all({OgMiscTransit, OgBus}) && !any({OgSubway, OgLightrail, OgPassengerRail, OgMonorail, OgAirport, OgSeaport});
        case kSubwaySub:
            return all({OgMiscTransit, OgSubway}) && !any({OgLightrail, OgPassengerRail, OgMonorail, OgAirport, OgSeaport}) && !capacity;
        case kElRail:
            return all({OgMiscTransit, OgLightrail}) && !HeightBelow(h, 15.5f) &&
                   !any({OgBteGlr, OgPassengerRail, OgMonorail, OgAirport, OgSeaport});
        case kGlr:
            return has(OgMiscTransit) && ((has(OgLightrail) && HeightBelow(h, 15.5f)) || has(OgBteGlr)) &&
                   !any({OgPassengerRail, OgMonorail, OgAirport, OgSeaport});
        case kMultiModal:
            return any({OgRail, OgMiscTransit}) && has(OgLightrail) && any({OgPassengerRail, OgMonorail}) && !any({OgAirport, OgSeaport});
        case kPortFerry: return has(OgWaterTransit) && any({OgPassengerFerry, OgCarFerry, OgSeaport}) && !has(OgAirport);
        case kCanal: return any({OgWaterTransit, OgPark}) && any({OgBteInlandWaterways, OgSgWaterway});
        case kWaterfront:
            return all({OgWaterTransit, OgBteWaterfront}) &&
                   !any({OgBteInlandWaterways, OgSgWaterway, OgPassengerFerry, OgCarFerry, OgSeaport});
        case kEnergyDirty: return has(OgPower) && plant({1, 3, 6, 8});
        case kEnergyClean: return has(OgPower) && plant({2, 5, 7, 9});
        case kMiscPower: return has(OgPower) && (!h->HasProperty(kPowerPlantType) || plant({0xa}));
        case kPoliceSmall: return has(OgPolice) && any({OgPoliceSmall, OgPoliceKiosk}) && !any({OgPoliceBig, OgPoliceDeluxe});
        case kPoliceLarge: return has(OgPolice) && has(OgPoliceBig) && !has(OgPoliceDeluxe);
        case kPoliceDeluxe: return has(OgPolice) && has(OgPoliceDeluxe);
        case kElementary: return has(OgSchool) && has(OgSchoolElementary);
        case kHighSchool: return has(OgSchool) && any({OgSchoolHigh, OgSchoolPrivate});
        case kCollegeSub: return has(OgCollege);
        case kLibraryMuseum: return any({OgLibrary, OgMuseum});
        case kHealthSmall:
            return all({OgHealth, OgHospital}) && !has(OgHealthOther) && (has(OgClinic) || !any({OgHealthLarge, OgAmbulanceMaker}));
        case kHealthMedium:
            return all({OgHealth, OgHospital}) && !has(OgHealthOther) && !(has(OgClinic) || !any({OgHealthLarge, OgAmbulanceMaker})) &&
                   !PatientCapacityAbove(h, 20000);
        case kHealthLarge:
            return has(OgHealth) && ((has(OgHealthOther) && Contains(h, kBudgetDepartment, kDeptHealthCoverage)) ||
                                     PatientCapacityAbove(h, 20000));
        case kGovernment:
            return Contains(h, kBudgetDepartment, kDeptGovernment) || any({OgMayorHouse, OgBureaucracy, OgConventionCrowd, OgStockExchange}) ||
                   (has(OgCourthouse) && !has(OgLandmark));
        case kReligion: return any({OgWorship, OgCemetery, OgBteReligious});
        case kEntertainment:
            return any({OgStadium, OgOpera, OgNiteClub, OgZoo, OgStateFair, OgCasino, OgTvStation, OgSgEntertainment, OgBteCommEntertainment}) ||
                   Contains(h, kQueryGuid, kQueryRadioStation);
        default: return false;
    }
}

bool NoneOf(const cISCPropertyHolder* h, std::initializer_list<std::uint32_t> submenus) {
    for (std::uint32_t s : submenus) if (InSubmenu(h, s)) return false;
    return true;
}

// Categorization::belongsToMenu: 0 no, 1 yes, 2 maybe.
int InMenu(const cISCPropertyHolder* h, std::uint32_t menu) {
    if (!TopLevel(menu)) return InSubmenu(h, menu) ? 1 : 0;
    if (g_tutorial) return 2;
    if (h->HasProperty(kSubmenuParents) && HasReachableParent(h)) return Contains(h, kSubmenuParents, menu) ? 1 : 0;
    const auto has = [&](std::uint32_t og) { return Contains(h, kOccupantGroups, og); };
    switch (menu) {
        case kLandmark:
            return has(OgLandmark) && NoneOf(h, {kCs1, kCs2, kCs3, kCo2, kCo3, kIa, kId, kIm, kIht, kR1, kR2, kR3, kGovernment, kReligion,
                                                 kEntertainment});
        case kRail: return has(OgRail) && NoneOf(h, {kFreightRail, kPassengerRail, kMonorail, kHybridRailway, kMultiModal, kYards});
        case kMiscTransit: return has(OgMiscTransit) && NoneOf(h, {kBus, kSubwaySub, kElRail, kGlr, kMultiModal});
        case kSeaport: return has(OgWaterTransit) && NoneOf(h, {kPortFerry, kCanal, kWaterfront});
        case kPower: return has(OgPower) && NoneOf(h, {kEnergyDirty, kEnergyClean, kMiscPower});
        case kPolice: return (has(OgPolice) || has(OgJail)) && NoneOf(h, {kPoliceSmall, kPoliceLarge, kPoliceDeluxe});
        case kEducation:
            return (has(OgSchool) || has(OgCollege) || has(OgLibrary) || has(OgMuseum)) &&
                   NoneOf(h, {kElementary, kHighSchool, kCollegeSub, kLibraryMuseum});
        case kHealth: return has(OgHealth) && NoneOf(h, {kHealthSmall, kHealthMedium, kHealthLarge});
        case kRewardButton: return has(OgReward) && (Conditional(h) || NoneOf(h, {kGovernment, kReligion, kEntertainment}));
        case kPark: return has(OgPark) && NoneOf(h, {kCanal, kReligion, kEntertainment});
        default: return 2;
    }
}

bool EmptyUpdate(std::uint32_t button, std::set<std::uint32_t>& visited) {
    if (g_nonempty.count(button)) return false;
    if (!visited.insert(button).second) return true;
    const auto children = g_children.find(button);
    if (children == g_children.end()) return true;
    for (std::uint32_t child : children->second)
        if (!EmptyUpdate(child, visited)) {
            g_nonempty.insert(button);
            return false;
        }
    return true;
}

bool ReachableUpdate(std::uint32_t button, std::set<std::uint32_t>& visited) {
    if (g_reachable.count(button)) return true;
    if (!visited.insert(button).second) return false;
    const auto parent = g_links.find(button);
    if (parent == g_links.end() || !ReachableUpdate(parent->second, visited)) return false;
    g_reachable.insert(button);
    return true;
}

bool ResourceExists(std::uint32_t type, std::uint32_t group, std::uint32_t instance) {
    cIGZPersistResourceManager* manager = SL::RM();
    cGZPersistResourceKey key{type, group, instance};
    return manager && manager->TestForKey(key);
}

}  // namespace


void BeginCityInit(bool tutorial) {
    g_tutorial = tutorial;
    if (tutorial) std::fprintf(stderr, "Submenus: a tutorial city: submenus are off in this city\n");
    // clearState (the DLL runs it after the scan; nothing in the scan reads it)
    Current() = State{};
    g_layers.clear();
    if (g_initialized) return;
    g_reachable.clear();
    for (std::uint32_t b : kTopLevel) g_reachable.insert(b);
    cIGZPersistResourceManager* manager = SL::RM();
    if (!manager) return;
    for (const std::uint32_t group : {kMiscCatalogGroup, kFloraGroup}) {
        cGZPersistResourceKeyFilterByTypeAndGroup filter(0x6534284a, group);
        filter.AddRef();
        cIGZPersistResourceKeyList* keys = nullptr;
        if (!manager->GetAvailableResourceList(&keys, &filter) || !keys) continue;
        for (std::uint32_t i = 0; i < keys->Size(); ++i) {
            const cGZPersistResourceKey* key = keys->GetKey(i);
            cISCResExemplar* exemplar = nullptr;
            if (!key || !manager->GetResource(*key, kGZIID_cISCResExemplar, reinterpret_cast<void**>(&exemplar), 0, nullptr) || !exemplar)
                continue;
            const cISCPropertyHolder* holder = exemplar->AsISCPropertyHolder();
            std::uint32_t buttonClass = 0;
            cSCPropertyHelp::GetPropertyValue(holder, kItemButtonClassProp, buttonClass);
            if (buttonClass == kClassSubmenu && group == kMiscCatalogGroup) {
                std::uint32_t button = 0, parent = 0;
                cSCPropertyHelp::GetPropertyValue(holder, kItemButtonIdProp, button);
                cSCPropertyHelp::GetPropertyValue(holder, kItemSubmenuParentProp, parent);
                if (button != 0 && (parent == 0 || parent == button)) {
                    std::fprintf(stderr, "Submenus: submenu button 0x%08X has a missing or invalid Item Submenu Parent ID, ignored "
                                 "(T:0x%08X G:0x%08X I:0x%08X)\n", button, key->type, key->group, key->instance);
                } else if (button != 0) {
                    g_links[button] = parent;
                    g_children[parent].insert(button);
                }
            } else if ((buttonClass == kClassNetwork && group == kMiscCatalogGroup) || (buttonClass == kClassFlora && group == kFloraGroup)) {
                std::uint32_t parent = 0;
                cSCPropertyHelp::GetPropertyValue(holder, kItemSubmenuParentProp, parent);
                if (parent != 0) g_nonempty.insert(parent);
            }
            exemplar->Release();
        }
        keys->Release();
    }
    // every submenu's reachability from a toolbar button, before the buildings are sorted (they consult it)
    g_unreachable = 0;
    for (const auto& link : g_links) {
        std::set<std::uint32_t> visited;
        if (!ReachableUpdate(link.first, visited)) {
            ++g_unreachable;
            std::fprintf(stderr, "Submenus: submenu with Button ID 0x%08X does not exist or is not reachable from top-level menus\n",
                         link.first);
        }
    }
}

// initializeSubmenusFromBuilding: a building with an icon and a lot names its submenus (0xaa1dd399) and fills the submenus its
// rules sort it into.
void NoteBuilding(cISCPropertyHolder* building) {
    if (g_initialized || !building) return;
    std::uint32_t icon = 0, lot = 0;
    cSCPropertyHelp::GetPropertyValue(building, kItemIcon, icon);
    cSCPropertyHelp::GetPropertyValue(building, kLotResourceKey, lot);
    if (icon == 0 || lot == 0) return;
    for (std::uint32_t id : Uints(building, kSubmenuParents)) g_nonempty.insert(id);
    for (std::uint32_t submenu : kAutoPrefilled)
        if (!g_nonempty.count(submenu) && InSubmenu(building, submenu)) g_nonempty.insert(submenu);
}

void FinishCityInit() {
    if (g_initialized) return;
    for (const auto& link : g_links) {
        std::set<std::uint32_t> visited;
        if (EmptyUpdate(link.first, visited)) {
            g_empty.insert(link.first);
            std::fprintf(stderr, "Submenus: hiding empty submenu with Button ID 0x%08X\n", link.first);
        }
    }
    // initializeMenuFrames: submenu-essentials.dat's colored frames (0xac581b70..74) replace the vanilla ones
    bool essentials = false;
    for (int i = 0; i < 5; ++i)
        if (ResourceExists(0x856ddbac, 0x46a006b0, 0xac581b70u + static_cast<std::uint32_t>(i))) {
            g_frames[i] = 0xac581b70u + static_cast<std::uint32_t>(i);
            essentials = true;
        }
    if (!essentials)
        std::fprintf(stderr, "Submenus: failed to load the submenu essentials file; put it into your Plugins folder\n");
    std::fprintf(stderr, "Submenus: initialized %zu submenus (%zu empty, %d not reachable)\n", g_links.size(), g_empty.size(), g_unreachable);
    g_initialized = true;
}

std::uint32_t ReopenLayer(std::uint32_t openMenu, std::uint32_t button) {
    // getMenuLayer
    if (openMenu == button) return 0;
    auto found = g_layers.find(button);
    if (openMenu == 0) return found == g_layers.end() || found->second.empty() ? button : found->second.top();
    if (found == g_layers.end() || found->second.empty()) return button;
    std::stack<std::uint32_t>& stack = found->second;
    if (openMenu == stack.top()) {
        stack.pop();
        return stack.empty() ? button : stack.top();
    }
    return stack.top();
}

void StoreMenuLayer(std::uint32_t button, std::uint32_t group) {
    std::stack<std::uint32_t>& stack = g_layers[button];
    if (stack.empty() || stack.top() != group) stack.push(group);
}

std::uint32_t FrameImageFor(std::uint32_t button) {
    switch (button) {
        case kRoadway: case kHighway: case kRail: case kMiscTransit: case kAirport: case kSeaport: return g_frames[2];
        case kPower: case kWater: case kGarbage: return g_frames[3];
        case kFloraButton: return g_frames[0];
        case kZoneR: case kZoneC: case kZoneI: return g_frames[1];
        default: return g_frames[4];
    }
}

bool IsTransportButton(std::uint32_t button) {
    return button == kRoadway || button == kHighway || button == kRail || button == kMiscTransit || button == kAirport || button == kSeaport;
}

Request TakeRequest() {
    if (!On()) return {};
    State& state = Current();
    const std::uint32_t parent = std::exchange(state.buttonForCreateMenu, 0);
    return {.menu = Nested() ? state.occupantGroup : state.lastVirtualButton, .nested = Nested(), .group = state.occupantGroup,
            .button = state.lastPhysicalButton, .parent = parent == kVirtualSubmenuButton ? state.occupantGroup : parent};
}

int BuildingInMenu(cISCPropertyHolder* building, const Request& request) { return InMenu(building, request.menu); }

bool InAnyMenu(cISCPropertyHolder* building, bool submenusOnly) {
    for (std::uint32_t menu : g_reachable)
        if (!(submenusOnly && TopLevel(menu)) && InMenu(building, menu) == 1) return true;
    return false;
}

bool UnhideInSubmenu(cISCPropertyHolder* building, const Request& request) {
    if (!request.nested) return false;
    std::uint32_t value = 0;
    cSCPropertyHelp::GetPropertyValue(building, kItemButtonClassProp, value);
    return value == kClassBuildingUnhide;
}

std::uint32_t IconOrMissing(std::uint32_t icon) {
    return SL::RM() && !ResourceExists(0x856ddbac, 0x6a386d26, icon) ? 0x144161ec : icon;
}

bool DiscardItem(std::uint32_t instance, std::set<std::uint32_t>& seen) {
    // addToItemList, then shouldHideSubmenu (the instance taken as the button id)
    if (!seen.insert(instance).second && instance != kNamControllerMarker) return true;
    return g_tutorial ? g_links.count(instance) != 0 : g_empty.count(instance) != 0;
}

bool NonReachableFlora(cISCPropertyHolder* item) {
    std::uint32_t buttonClass = 0;
    if (!cSCPropertyHelp::GetPropertyValue(item, kItemButtonClassProp, buttonClass) || buttonClass != kClassFlora) return false;
    std::uint32_t parent = 0;
    if (!item->HasProperty(kItemSubmenuParentProp)) return false;
    cSCPropertyHelp::GetPropertyValue(item, kItemSubmenuParentProp, parent);
    return !g_reachable.count(parent);
}

}  // namespace sc4::submenus
