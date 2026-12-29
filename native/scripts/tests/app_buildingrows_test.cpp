// The rows of the building and vehicle palettes (app/NativeBuildingRows.cpp), from the real exemplar, civic simulator and text: a unique building that
// already stands is greyed out, and the reason's finished text comes with its row; a vehicle is greyed out until its building stands.
#include <cstdio>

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
    bool LoadExemplarString(cIGZString&, cISCPropertyHolder*, std::uint32_t, cSCStringDetokenizer*) override { return false; }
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
bool submenus::InAnyMenu(cISCPropertyHolder*) { return g_inSubmenu; }
std::uint32_t submenus::IconOrMissing(std::uint32_t icon) { return icon; }
bool submenus::UnhideInSubmenu(cISCPropertyHolder*, const Request&) { return false; }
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
void NativeAllBuildingTypes(std::vector<std::uint32_t>& out) { out = {kSchool.instance}; }
bool NativeBuildingKeyFromType(std::uint32_t, cGZPersistResourceKey& key) { key = kSchool; return true; }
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
    {   // ours, the "Pick" key: the one building alone, if one of its groups is in a menu at all (a hidden one of a plug-in is in none), with the same reason
        const std::vector<BuildingRow> none = native::BuildingRows({0x1400, 0x1502}, {}, false, {}, kSchool.instance);
        const std::vector<BuildingRow> one = native::BuildingRows({0x1400, 0x1500}, {}, false, {}, kSchool.instance);
        CHECK(none.empty() && one.size() == 1 && !one[0].enabled && one[0].id == 0x77 && one[0].description == "Teaches.\n\nOne in Oakville only.");
        static native::DllMods mods;   // ... or a submenu of the mod has it, whatever its groups
        mods.submenus = g_inSubmenu = true;
        native::g_dllModsHook = +[] { return static_cast<const native::DllMods*>(&mods); };
        CHECK(native::BuildingRows({0x1400}, {}, false, {}, kSchool.instance).size() == 1);
        native::g_dllModsHook = nullptr;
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
    g_city->SetComponent(CityComponent::CivicBuildingSimulator, nullptr);
    g_city->SetComponent(CityComponent::LotConfigurationManager, nullptr);
    g_city->Release();
    manager->Shutdown();
    manager->Release();
    school->Release();
    SetSLStringHost(nullptr);
    std::printf("%s\n", failures ? "FAILED" : "building rows: all checks passed");
    return failures ? 1 : 0;
}
