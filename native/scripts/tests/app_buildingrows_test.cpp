// The rows of the building and vehicle palettes (app/NativeBuildingRows.cpp), from the real exemplar, civic simulator and text: a unique building that
// already stands is greyed out, and the reason's finished text comes with its row; a vehicle is greyed out until its building stands.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <tuple>

#include "app/NativeBuildingDevelopment.h"
#include "app/NativeCity.h"
#include "app/NativePlaceLot.h"
#include "gz/cGZPersistResourceManager.h"
#include "rz/PortMemoryStreams.h"
#include "sc4/CitySituationManager.h"
#include "sc4/CivicBuildingSimulator.h"
#include "sc4/CommonIIDs.h"
#include "sc4/Exemplar.h"
#include "sc4/LotConfigurationManager.h"
#include "sc4/SC4UI.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/SLString.h"
#include "sc4/ServiceLocator.h"
#include "sc4/StringDetokenizer.h"
#include "sc4/Submenus.h"
#include "sc4/View3DWin.h"
#include "sc4/cSC4City.h"

using namespace sc4;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
constexpr cGZPersistResourceKey kSchool{0x6534284a, 1, 0x100}, kReason{0x2026960b, 0x6a231eaa, 0x0a765619};
cGZPersistResourceManager* g_manager = nullptr;
cSC4City* g_city = nullptr;
const BuildingProfile g_profile{};
alignas(16) unsigned char g_lots[16];   // the lot configurations, of which only GetLotConfiguration (below) is asked

struct Lots final : cIGZUnknown {   // the component around them
    bool QueryInterface(std::uint32_t iid, void** out) override { *out = g_lots; return iid == kGZIID_PlainObject; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
};
struct Host final : ICityHost {
    std::uint32_t CreateCitySerialNumber() override { return 1; }
    void GetCurrentLanguageAndCountry(int& language, int& country) override { language = country = 0; }
    cIGZUnknown* CreateComponent(std::uint32_t, std::uint32_t) override { return nullptr; }
    void PostMessage(cIGZMessage2*) override {}
    void SendMessage(cIGZMessage2*) override {}
};
struct Ui final : nSC4UI::INSC4UIHost {
    bool PopupModalDialogsEnabled() override { return false; }
    std::chrono::microseconds reads{0};   // what a text's read from a package costs
    bool LoadExemplarString(cIGZString&, cISCPropertyHolder*, std::uint32_t, cSCStringDetokenizer*) override {
        for (const auto until = std::chrono::steady_clock::now() + reads; std::chrono::steady_clock::now() < until;) {}
        return false;
    }
    void MakeNumberString(std::int64_t, cIGZString&) override {}
    cIGZWinMgr* WindowManager() override { return nullptr; }
    cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey&, cIGZWin*, std::uint32_t) override { return nullptr; }
    bool CreateWindowFromScriptAs(const cGZPersistResourceKey&, cIGZWin*, std::uint32_t, std::uint32_t, void**) override { return false; }
    cSLWinLocationSaver* WindowLocationSaver() override { return nullptr; }
    void BeginGamePause() override {}
    void EndGamePause() override {}
} g_ui;
bool Replace(const cIGZString& token, cIGZString& out, void*) { return token.Strlen() != 0 && (out.AppendChars("Oakville", 8), true); }
struct Texts final : ISLStringHost {
    cSCStringDetokenizer detokenizer;
    int LanguageOffset() override { return 0; }
    cSCStringDetokenizer* Detokenizer() override { return &detokenizer; }
    bool LoadText(const cGZPersistResourceKey& key, cIGZString& out) override {
        if (!(key == kReason)) return false;
        out.AssignFromChars("One in #city# only.", 19);
        return true;
    }
};
}  // namespace

cIGZPersistResourceManager* SL::RM() { return g_manager; }
cIGZMessageServer2* SL::spMS2 = nullptr;
nSC4UI::INSC4UIHost* nSC4UI::Host() { return &g_ui; }
bool nSC4UI::PropertyTokenReplacementFunction(const cIGZString&, cIGZString&, void*) { return false; }
cSC4LotConfiguration* cSC4LotConfigurationManager::GetLotConfiguration(std::uint32_t) const { return reinterpret_cast<cSC4LotConfiguration*>(g_lots); }
int submenus::BuildingInMenu(cISCPropertyHolder*, const Request&) { return 2; }
static bool g_inSubmenu = false;
static cISCPropertyHolder* g_ruleListed = nullptr;   // one that a submenu's own rules list
bool submenus::InAnyMenu(cISCPropertyHolder* building, bool) { return g_inSubmenu || building == g_ruleListed; }
std::uint32_t submenus::IconOrMissing(std::uint32_t icon) { return icon; }
static bool g_unhide = false;   // a locked reward that a submenu shows all the same: to its own list alone, as the real one
bool submenus::UnhideInSubmenu(cISCPropertyHolder*, const Request& request) { return g_unhide && request.nested; }
namespace native {
cSC4City* HostCity() { return g_city; }
bool g_available = false;   // a mission for the vehicle's group
std::uint32_t g_sources = 0;
cISCResExemplar* g_vehicle = nullptr;
cSC4CitySituationManager* HostCitySituations() { return reinterpret_cast<cSC4CitySituationManager*>(g_lots); }   // only asked what is below
bool NativeAutomataRecordsOf(cIGZUnknown*, std::vector<NativeAutomataRecord>& out) {
    out = {{.exemplar = g_vehicle, .defaultGroup = 7, .sourceBuildings = g_sources}, {}};
    return true;
}
const BuildingProfile* NativeBuildingProfile(std::uint32_t) { return &g_profile; }
std::vector<std::uint32_t> g_types = {kSchool.instance};
void NativeAllBuildingTypes(std::vector<std::uint32_t>& out) { out = g_types; }
bool NativeBuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key) { key = kSchool, key.instance = type; return true; }
}  // namespace native
bool cSC4CitySituationManager::IsSituationAvailable(std::uint32_t group) const { return group == 7 && native::g_available; }

int main() {
    Texts texts;
    texts.detokenizer.AddUnknownTokenReplacementMethod(&Replace, nullptr, true);
    SetSLStringHost(&texts);
    auto* const manager = new cGZPersistResourceManager();
    manager->AddRef();
    g_manager = manager;
    auto* const school = new cSCResExemplar();
    school->AddRef();
    cISCPropertyHolder* const holder = school->AsISCPropertyHolder();
    cSCPropertyHelp::SetPropertyValue(holder, 0xaa1dd396, std::vector<std::uint32_t>{0x1500});
    cSCPropertyHelp::SetPropertyValue(holder, 0xea260589, std::uint32_t{0x77});
    cSCPropertyHelp::SetPropertyValue(holder, 0x899afbad, cRZString("City college"));
    cSCPropertyHelp::SetPropertyValue(holder, 0x8a2602a9, cRZString("Teaches."));
    cSCPropertyHelp::SetPropertyValue(holder, kCivicPropertyExclusionId, std::uint32_t{0xbeef});
    manager->RegisterResource(kSchool, *school);

    Host host;
    Lots lots;
    auto* const civic = new cSC4CivicBuildingSimulator();
    g_city = new cSC4City(&host);
    g_city->AddRef();
    g_city->SetComponent(CityComponent::CivicBuildingSimulator, static_cast<cISC4CivicBuildingSimulator*>(civic));
    g_city->SetComponent(CityComponent::LotConfigurationManager, &lots);
    const auto rows = [] { return native::BuildingRows({0x1500}, {}, false, {}); };
    {
        const std::vector<BuildingRow> found = rows();
        CHECK(found.size() == 1 && found[0].enabled && found[0].name == "City college" && found[0].description == "Teaches.");
    }
    const unsigned char standing[] = {static_cast<unsigned char>(kCivicSaveVersion), 0, 1, 0, 0, 0, 0xef, 0xbe, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    PortMemoryIStream in(standing, sizeof standing);
    CHECK(civic->Read(in) && civic->IsBuildingExcluded(0xbeef));
    {
        const std::vector<BuildingRow> found = rows();
        CHECK(found.size() == 1 && !found[0].enabled && found[0].id == 0x77 && found[0].description == "Teaches.\n\nOne in Oakville only.");
    }
    // a vehicle: its exemplar is the item; the picture says whether there is a mission, a standing building enables it and takes its text
    cSCPropertyHelp::SetPropertyValue(holder, 0x8bbd735e, std::uint32_t{1});
    cSCPropertyHelp::SetPropertyValue(holder, 0x8a2602b8, std::uint32_t{0x11});
    cSCPropertyHelp::SetPropertyValue(holder, 0xabe1af70, std::uint32_t{0x22});
    cSCPropertyHelp::SetPropertyValue(holder, 0x8a2602b9, std::uint32_t{3});
    native::g_vehicle = school;
    {
        const std::vector<BuildingRow> found = native::VehicleRows(nullptr);
        CHECK(found.size() == 1 && !found[0].enabled && found[0].description == "Teaches." && found[0].icon == 0x11 && found[0].order == 3);
    }
    native::g_sources = 2;
    native::g_available = true;
    {
        const std::vector<BuildingRow> found = native::VehicleRows(nullptr);
        CHECK(found.size() == 1 && found[0].enabled && found[0].description.empty() && found[0].icon == 0x22 && found[0].id == kSchool.instance);
    }
    // ours, "Search": what all the menus list together, each building once, as its menus have it (price, text, state)
    std::vector<cSCResExemplar*> more;
    const auto add = [&](std::uint32_t type, std::vector<std::uint32_t> groups, std::uint32_t cost) {
        auto* const building = new cSCResExemplar();
        building->AddRef();
        more.push_back(building);
        cISCPropertyHolder* const h = building->AsISCPropertyHolder();
        cSCPropertyHelp::SetPropertyValue(h, 0xaa1dd396, groups);
        cSCPropertyHelp::SetPropertyValue(h, 0xea260589, type + 0x1000);
        cSCPropertyHelp::SetPropertyValue(h, 0x899afbad, cRZString("Works"));
        cSCPropertyHelp::SetPropertyValue(h, 0x8a2602a9, cRZString("Works."));
        cSCPropertyHelp::SetPropertyValue(h, 0x49cac341, cost);
        cGZPersistResourceKey key = kSchool;
        key.instance = type;
        manager->RegisterResource(key, *building);
        native::g_types.push_back(type);
    };
    add(0x201, {0x1400}, 5000);                       // power
    add(0x202, {0x1400, 0x6a650ffe}, 3000);           // ... that an ordinance leaves out
    add(0x203, {0x1402, 0x1401}, 900);                // in two menus (garbage excludes it, water has it)
    add(0x204, {0x1300, 0x1500, 0x1006}, 40);         // in three
    add(0x205, {0x9999}, 1);                          // in none
    {
        using Value = std::tuple<std::uint32_t, std::string, std::string, std::string, bool>;
        const auto values = [](std::map<std::uint32_t, Value>& into, const std::vector<BuildingRow>& from) {
            for (const BuildingRow& r : from) into[r.id] = {r.cost, r.name, r.description, r.reason, r.enabled};
        };
        for (const bool ordinance : {false, true}) {
            std::map<std::uint32_t, Value> menus, found;
            for (const BuildingMenu& menu : kBuildingMenus) {
                std::set<std::uint32_t> include, exclude;
                for (const std::uint32_t group : menu.include) if (group) include.insert(group);
                if (menu.exclude) exclude.insert(menu.exclude);
                if (ordinance && menu.ordinance) exclude.insert(menu.ordinanceExclude);
                values(menus, native::BuildingRows(include, exclude, false, {}));
            }
            SearchRead read;
            std::size_t rows = 0;
            do {
                native::SearchRows(read, false, [ordinance](std::uint32_t id) { return ordinance && id == 0xe0d0722e; });
                values(found, read.rows);
                rows += read.rows.size();
            } while (!read.Done());
            CHECK(found == menus && rows == found.size() && rows == (ordinance ? 4u : 5u) && !found.count(0x1205));
            CHECK(std::get<3>(found[0x77]) == "One in Oakville only." && !std::get<4>(found[0x77]) && std::get<0>(found[0x1201]) == 5000);
        }
        {   // ... and with the mod's submenus on, one that only a submenu's rules list
            static native::DllMods mods;
            mods.submenus = true;
            native::g_dllModsHook = +[] { return static_cast<const native::DllMods*>(&mods); };
            g_ruleListed = more.back()->AsISCPropertyHolder();
            SearchRead read;
            native::SearchRows(read, false, [](std::uint32_t) { return false; });
            std::map<std::uint32_t, Value> found;
            values(found, read.rows);
            CHECK(read.Done() && found.size() == 6 && found.count(0x1205));
            g_ruleListed = nullptr;
            native::g_dllModsHook = nullptr;
        }
        SearchRead one;   // one building asked again
        one.types = {kSchool.instance};
        native::SearchRows(one, false, [](std::uint32_t) { return false; });
        CHECK(one.Done() && one.rows.size() == 1 && one.rows[0].type == kSchool.instance && !one.rows[0].enabled);
    }
    {   // 5,000 rows of plug-ins' buildings whose texts take their time to read: no part holds the city for long
        for (std::uint32_t type = 0x10000; type < 0x10000 + 5000; ++type) add(type, {0x1500}, type);
        g_ui.reads = std::chrono::microseconds(15);
        SearchRead read;
        std::size_t rows = 0, parts = 0;
        double longest = 0, all = 0;
        do {
            const auto began = std::chrono::steady_clock::now();
            native::SearchRows(read, false, [](std::uint32_t) { return false; });
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
            longest = std::max(longest, ms), all += ms;
            rows += read.rows.size(), ++parts;
        } while (!read.Done());
        std::printf("search read of %zu buildings: %zu parts, longest %.1f ms, all %.0f ms\n", native::g_types.size(), parts, longest, all);
        CHECK(rows == 5005 && parts > 3 && longest < 50);
        g_ui.reads = {};
    }
    {   // ours, the "Pick" key: one building's row is the search's, with what an ordinance and a submenu do to it
        const auto off = [](std::uint32_t) { return false; };
        const auto on = [](std::uint32_t id) { return id == 0xe0d0722e; };
        const std::vector<BuildingRow> school1 = native::RowOfBuilding(kSchool.instance, false, off);
        CHECK(school1.size() == 1 && !school1[0].enabled && school1[0].id == 0x77 && school1[0].description == "Teaches.\n\nOne in Oakville only.");
        CHECK(native::RowOfBuilding(0x202, false, off).size() == 1 && native::RowOfBuilding(0x202, false, on).empty());
        CHECK(native::RowOfBuilding(0x205, false, off).empty() && native::RowOfBuilding(0, false, off).empty());
        add(0x206, {0x9999}, 7);   // a reward, locked and hidden, that only a submenu lists and shows grey
        cSCPropertyHelp::SetPropertyValue(more.back()->AsISCPropertyHolder(), 0xea3209f8, true);
        const unsigned char locked[] = {static_cast<unsigned char>(kCivicSaveVersion), 0, 0, 0, 0, 0, 1, 0, 0, 0, 0x06, 0x02, 0, 0, 1, 0, 0, 0, 0, 0, 0,
                                        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        PortMemoryIStream status(locked, sizeof locked);
        CHECK(civic->Read(status) && civic->GetConditionalBuildingStatus(0x206));
        static native::DllMods mods;
        mods.submenus = true;
        native::g_dllModsHook = +[] { return static_cast<const native::DllMods*>(&mods); };
        g_ruleListed = more.back()->AsISCPropertyHolder();
        CHECK(native::RowOfBuilding(0x206, false, off).empty());
        g_unhide = true;
        const std::vector<BuildingRow> grey = native::RowOfBuilding(0x206, false, off);
        CHECK(grey.size() == 1 && !grey[0].enabled);
        g_unhide = false, g_ruleListed = nullptr;
        native::g_dllModsHook = nullptr;
    }

    g_city->SetComponent(CityComponent::CivicBuildingSimulator, nullptr);
    g_city->SetComponent(CityComponent::LotConfigurationManager, nullptr);
    g_city->Release();
    manager->Shutdown();
    manager->Release();
    school->Release();
    for (cSCResExemplar* building : more) building->Release();
    SetSLStringHost(nullptr);
    std::printf("%s\n", failures ? "FAILED" : "building rows: all checks passed");
    return failures ? 1 : 0;
}
