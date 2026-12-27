// NativeDllMods — the switch for the community DLLs besides NAM.dll (phase 11c): finds each DLL at the top of a Plugins
// folder, reads its .ini beside it with the DLL's own rules, and does what the DLL's director does when a city opens
// (SC4SIM.dll: the "sim" Lua table and the check of its advisor reward scripts). The behaviors themselves live in the game
// code they change, each behind its sc4/DllMods.h field. References for what each DLL does (read, never copied): the
// LGPL sources of SC4-System-Integration-Module (SC4SIM.dll 1.4.0's features), transparent-texture-fix-dll,
// sc4-lua-sandbox-dll, sc4-lua-extensions, sc4-custom-budget-departments, submenus-dll, sc4-query-ui-hooks.
#include "app/NativeDllMods.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "app/NativeBoot.h"
#include "app/NativeCheats.h"
#include "app/NativeCity.h"
#include "app/NativeNam.h"
#include "app/NativePlumbing.h"
#include "lua/ISCLua.h"
#include "lua/RealLuaApi.h"
#include "lua/SCLuaInstance.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/AdvisorSystem.h"
#include "sc4/Occupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/PlumbingSimulator.h"
#include "sc4/PowerLineTool.h"
#include "sc4/SC4UI.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/SLString.h"
#include "sc4/cSC4City.h"
#include "sc4/ServiceLocator.h"

namespace native {
namespace {

constexpr std::uint32_t kMsgCityInitDone = 0x26d31ec1;

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// An .ini file as mINI reads it: sections in file order, section and key names lower-cased, values trimmed, ';' and '#'
// comment lines skipped; a key repeated in a section keeps its last value.
using IniSection = std::map<std::string, std::string>;
using Ini = std::vector<std::pair<std::string, IniSection>>;   // (section name as written, keys)

bool ReadIni(const std::filesystem::path& path, Ini& ini) {
    std::ifstream file(path);
    if (!file) return false;
    std::string line;
    IniSection* section = nullptr;
    while (std::getline(file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            const std::string name = Trim(line.substr(1, line.size() - 2));
            auto found = std::find_if(ini.begin(), ini.end(), [&](const auto& s) { return Lower(s.first) == Lower(name); });
            if (found == ini.end()) {
                ini.emplace_back(name, IniSection{});
                section = &ini.back().second;
            } else {
                section = &found->second;
            }
            continue;
        }
        const auto equals = line.find('=');
        if (!section || equals == std::string::npos) continue;
        (*section)[Lower(Trim(line.substr(0, equals)))] = Trim(line.substr(equals + 1));
    }
    return true;
}

const IniSection* FindSection(const Ini& ini, const std::string& lowerName) {
    for (const auto& [name, keys] : ini)
        if (Lower(name) == lowerName) return &keys;
    return nullptr;
}

// SC4SIM's ParseBool: true/1/yes or false/0/no in any letter case (Advanced Water Management also on/off); otherwise the
// default.
void ReadBool(const IniSection* section, const char* key, bool& value, bool onOff = false) {
    if (!section) return;
    const auto found = section->find(key);
    if (found == section->end()) return;
    const std::string text = Lower(found->second);
    if (text == "true" || text == "1" || text == "yes" || (onOff && text == "on")) value = true;
    else if (text == "false" || text == "0" || text == "no" || (onOff && text == "off")) value = false;
}

bool ParseUnsigned(std::string text, std::uint32_t& value, int base) {
    if (base == 16 && text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text.erase(0, 2);
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    return error == std::errc() && end == text.data() + text.size();
}

// The REG.* keys in heading-mask order (bit 0 X, 1 DP, 2 Z, 3 DN) and the FAR keys in ratio (1.5, 2, 3, 6) x orientation
// (XP, XN, ZP, ZN) order, as SC4SIM's kRegularDirectionKeys / kFarHeadingKeys.
constexpr const char* kRegularKeys[16] = {
    "reg.none", "reg.x", "reg.dp", "reg.x+dp", "reg.z", "reg.x+z", "reg.dp+z", "reg.x+dp+z",
    "reg.dn", "reg.x+dn", "reg.dp+dn", "reg.x+dp+dn", "reg.z+dn", "reg.x+z+dn", "reg.dp+z+dn", "reg.x+dp+z+dn",
};
constexpr const char* kFarKeys[16] = {
    "far-1.5.xp", "far-1.5.xn", "far-1.5.zp", "far-1.5.zn", "far-2.xp", "far-2.xn", "far-2.zp", "far-2.zn",
    "far-3.xp", "far-3.xn", "far-3.zp", "far-3.zn", "far-6.xp", "far-6.xn", "far-6.zp", "far-6.zn",
};

int ReadKeys(const IniSection& section, const char* const (&keys)[16], std::uint32_t (&out)[16], const std::string& style) {
    int count = 0;
    for (int i = 0; i < 16; ++i) {
        const auto found = section.find(keys[i]);
        if (found == section.end()) continue;
        std::uint32_t instance = 0;
        if (!ParseUnsigned(found->second, instance, 16)) {
            std::fprintf(stderr, "SC4SIM: [PowerPoles.%s] %s: not a hexadecimal instance (%s), ignored\n", style.c_str(), keys[i],
                         found->second.c_str());
            continue;
        }
        out[i] = instance;
        ++count;
    }
    return count;
}

// SC4SIM's LoadSettings + LoadPoleStyles + AdvancedWater::OnStart.
void ReadSimIni(const std::filesystem::path& path, SimSettings& sim) {
    Ini ini;
    if (!ReadIni(path, ini)) {
        std::fprintf(stderr, "SC4SIM: no readable SC4SIM.ini beside the DLL, default settings\n");
        return;
    }
    ReadBool(FindSection(ini, "advancedwatermanagement"), "enabled", sim.advancedWater, true);
    if (const IniSection* poles = FindSection(ini, "sc4powerpolecustomization")) {
        ReadBool(poles, "enabled", sim.powerPoles);
        ReadBool(poles, "crosszones", sim.crossZones);
        ReadBool(poles, "dezoneunderpoles", sim.dezoneUnderPoles);
        ReadBool(poles, "dezonefieldcells", sim.dezoneFieldCells);
        ReadBool(poles, "debuglog", sim.debugLog);
        if (const auto found = poles->find("maxpointsperdirection"); found != poles->end()) {
            std::uint32_t value = 0;
            if (ParseUnsigned(found->second, value, 10)) sim.maxPointsPerDirection = static_cast<int>(std::clamp(value, 1u, 15u));
        }
    } else {
        return;   // SC4SIM reads no pole styles without the section
    }
    for (const auto& [name, keys] : ini) {
        const std::string lower = Lower(name);
        if (lower.size() <= 11 || lower.compare(0, 11, "powerpoles.") != 0) continue;
        const std::string styleName = name.substr(11);
        if (lower == "powerpoles.far") {
            sim.hasFarDefault = ReadKeys(keys, kFarKeys, sim.farDefault.far, styleName) > 0;
            continue;
        }
        PowerPoleStyle style;
        style.name = styleName;
        const int regular = ReadKeys(keys, kRegularKeys, style.regular, styleName);
        const int far = ReadKeys(keys, kFarKeys, style.far, styleName);
        if (const auto found = keys.find("interpoledistance"); found != keys.end()) {
            std::uint32_t value = 0;
            ParseUnsigned(found->second, value, 10);
            style.maxCellsBetweenPoles = static_cast<int>(std::clamp(value, 1u, 50u));
        }
        if (regular == 0 && far == 0 && style.maxCellsBetweenPoles == 0) {
            std::fprintf(stderr, "SC4SIM: [PowerPoles.%s] has no REG.*, FAR or InterPoleDistance key, skipped\n", styleName.c_str());
            continue;
        }
        sim.styles.push_back(std::move(style));
    }
}

// The file with this lower-case name in a folder, any letter case on disk.
std::filesystem::path Beside(const std::filesystem::path& dll, const std::string& lowerName) {
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(dll.parent_path(), error))
        if (entry.is_regular_file(error) && Lower(entry.path().filename().string()) == lowerName) return entry.path();
    return {};
}

DllMods Find() {
    DllMods mods;
    if (const auto dll = FindPluginFile("sc4sim.dll"); !dll.empty()) {
        mods.sim = true;
        ReadSimIni(Beside(dll, "sc4sim.ini"), mods.simSettings);
        const SimSettings& s = mods.simSettings;
        std::fprintf(stderr,
                     "SC4SIM: %s found: SC4SIM.dll %s behaviors on (water %s, power poles %s, cross zones %s, dezone %s, "
                     "dezone fields %s, %zu pole styles)\n",
                     dll.string().c_str(), kSimDllVersion, s.advancedWater ? "on" : "off", s.powerPoles ? "on" : "off",
                     s.crossZones ? "on" : "off", s.dezoneUnderPoles ? "on" : "off", s.dezoneFieldCells ? "on" : "off",
                     s.styles.size());
    }
    struct Switch { const char* file; bool DllMods::*field; };
    const Switch switches[] = {
        {"memo.transparent-texture-fix.dll", &DllMods::transparentTextureFix},
        {"memo.submenus.dll", &DllMods::submenus},
        {"sc4queryuihooks.dll", &DllMods::queryUiHooks},
        {"memo.lua-sandbox.dll", &DllMods::luaSandbox},
        {"_sc4luaextensions.dll", &DllMods::luaExtensions},
        {"custombudgetdepartments.dll", &DllMods::customBudgetDepartments},
    };
    for (const Switch& entry : switches) {
        const auto dll = FindPluginFile(Lower(entry.file));
        if (dll.empty()) continue;
        mods.*entry.field = true;
        std::fprintf(stderr, "DLL mods: %s found: its behaviors on\n", dll.string().c_str());
    }
    if (mods.luaSandbox) {
        // memo.lua-sandbox.ini [LuaSandbox] AllowReadingFiles (its Settings.cpp: "true" or "false").
        Ini ini;
        if (ReadIni(Beside(FindPluginFile("memo.lua-sandbox.dll"), "memo.lua-sandbox.ini"), ini))
            ReadBool(FindSection(ini, "luasandbox"), "allowreadingfiles", mods.luaSandboxAllowReadingFiles);
    }
    return mods;
}

// sim.version(): the DLL version, so scripts can tell the DLL is there.
int SimVersion(lua_State* L) {
    cISCLua* lua = lua5::SCLuaFromState(L);
    if (!lua) return 0;
    lua->PushString(kSimDllVersion);
    return 1;
}

bool IsGlobalFunction(cISCLua* lua, const char* name) {
    lua->GetGlobal(name);
    const bool result = lua->IsFunction(-1);
    lua->Pop(1);
    return result;
}

// SC4SIM's PostCityInit: the "sim" table with version(), then a check that the SIM Lua package (0x0151a000 in
// CAM_LUA_Controller.dat) and every advisor reward creator are there, written to the log.
void SimPostCityInit() {
    sc4::cSC4AdvisorSystem* system = sc4::cSC4AdvisorSystem::Instance();
    cISCLua* lua = system ? system->GetScriptingContext() : nullptr;
    if (!lua) {
        std::fprintf(stderr, "SC4SIM: city opened without an advisor scripting context: nothing registered\n");
        return;
    }
    lua->GetGlobal("sim");
    const bool exists = lua->IsTable(-1);
    lua->Pop(1);
    if (!exists) {
        lua->NewTable();
        lua->SetGlobal("sim");
    }
    lua->GetGlobal("sim");
    lua->PushString("version");
    lua->PushCClosure(&SimVersion, 0);
    lua->SetTable(-3);
    lua->Pop(1);

    lua->GetGlobal("sim_advisor_rewards");
    if (lua->IsTable(-1)) {
        lua->PushString("version");
        lua->GetTable(-2);
        std::fprintf(stderr, "SC4SIM: SIM Lua advisor rewards %s loaded\n", lua->IsString(-1) ? lua->ToString(-1) : "?");
        lua->Pop(1);
    } else {
        std::fprintf(stderr, "SC4SIM: SIM Lua advisor rewards not loaded: CAM_LUA_Controller.dat without the package 0x0151A000?\n");
    }
    lua->Pop(1);
    for (const char* name : {"create_reward_utilities", "create_reward_transportation", "create_reward_environment",
                             "create_reward_health_education"})
        std::fprintf(stderr, "SC4SIM: %s: %s\n", name, IsGlobalFunction(lua, name) ? "available" : "MISSING");
    for (const char* name : {"create_reward_cityplanning", "create_reward_finances", "create_reward_safety"})
        if (!IsGlobalFunction(lua, name)) std::fprintf(stderr, "SC4SIM: %s (Maxis): MISSING\n", name);
}

// ---- SC4SIM.dll's Advanced Water Management: the monthly check of fresh and salt water pumps and the ScanPumps cheat -----
constexpr std::uint32_t kMsgSimNewMonth = 0x66956816, kMsgCheat = 0x230e27ac, kScanPumpsCheat = 0x8e9f3621;
constexpr std::uint32_t kOccupantTypeBuilding = 0x278128a0, kOccupantGroupWater = 0x1401;
constexpr std::uint32_t kKeepWiresCheat = 0xb07e1002;   // SC4SIM.dll's power poles: keepwires
bool PowerPolesOn() { return DllModsOn().sim && DllModsOn().simSettings.powerPoles; }

bool AdvancedWaterOn() { return DllModsOn().sim && DllModsOn().simSettings.advancedWater; }

// WaterBuildingIterator: the first water building that should make water (0x88ed3303 above 0) from fresh (0) or salt (1)
// water (0x48f23a7e) and makes none ends the walk and gets its notice (CAM_Locale_en.dat's texts); one notice a month.
struct PumpScan {
    sc4::cSC4PlumbingSimulator* plumbing;
    int dry = -1;   // the source of the pump that was found, -1: none
};
bool CheckPump(sc4::cISC4Occupant* occupant, void* context) {
    auto& scan = *static_cast<PumpScan*>(context);
    if (!occupant->IsOccupantGroup(kOccupantGroupWater)) return true;
    sc4::cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    std::uint32_t produced = 0;
    std::uint8_t source = 0;
    if (!holder || !sc4::cSCPropertyHelp::GetPropertyValue(holder, 0x88ed3303, produced) || produced == 0 ||
        !sc4::cSCPropertyHelp::GetPropertyValue(holder, 0x48f23a7e, source) || source > 1)
        return true;
    if (scan.plumbing->GetWaterProduction(occupant) != 0) return true;
    scan.dry = source;
    return false;
}

bool ShowDryPumpNotice(int source) {
    constexpr std::uint32_t kTextGroup = 0x6a231ea4;
    const std::uint32_t message = source == 0 ? 0xc38e721e : 0x00c64a89, caption = source == 0 ? 0x6242e7df : 0x503e14e3;
    nSC4UI::GenericNotificationDialog(sc4::cSLString(kTextGroup, caption, true), sc4::cSLString(kTextGroup, message, true));
    return true;
}

void ScanPumps() {
    sc4::cSC4PlumbingSimulator* plumbing = NativePlumbingSimulator();
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
    void* raw = nullptr;
    if (!plumbing || !object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return;
    auto* occupants = static_cast<sc4::cISC4OccupantManager*>(raw);
    PumpScan scan{plumbing};
    occupants->IterateOccupants(&CheckPump, &scan, nullptr, nullptr, kOccupantTypeBuilding);
    occupants->Release();
    if (scan.dry < 0) return;
    std::fprintf(stderr, "SC4SIM: a %s water pump produces no water: notice\n", scan.dry == 0 ? "fresh" : "salt");
    platform::AskPlayer([source = scan.dry] { return ShowDryPumpNotice(source); });   // port (simthread): the box is the main thread's
}

class DllModsTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != sc4::kGZIID_cIGZMessageTarget2) { *out = nullptr; return false; }
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        const std::uint32_t type = message->GetType();
        if (type == kMsgCityInitDone && DllModsOn().sim) SimPostCityInit();
        if (PowerPolesOn() && type == kMsgCheat && static_cast<std::uint32_t>(static_cast<cRZMessage2Standard*>(message)->GetData1()) == kKeepWiresCheat)
            sc4::cSC4PowerLineTool::ToggleKeepWires();
        if (AdvancedWaterOn() && (type == kMsgSimNewMonth ||
                                  (type == kMsgCheat && static_cast<std::uint32_t>(static_cast<cRZMessage2Standard*>(message)->GetData1()) == kScanPumpsCheat)))
            ScanPumps();
        return true;
    }
} g_target;

}  // namespace

const DllMods* FoundDllMods() {
    static bool searched = false;
    static DllMods mods;
    if (!searched && BootApplication()) {
        searched = true;
        mods = Find();
    }
    return &mods;
}

void InstallDllMods() {
    g_dllModsHook = &FoundDllMods;
    if (FoundDllMods()->luaSandbox) lua5::SandboxOpenStates();   // the app's Lua opened at boot, before the DLLs were found
    if (SL::spMS2) for (std::uint32_t type : {kMsgCityInitDone, kMsgSimNewMonth}) SL::spMS2->AddNotification(&g_target, type);
    if (AdvancedWaterOn() && RegisterGameCheat(kScanPumpsCheat, "ScanPumps")) AddGameCheatListener(static_cast<cIGZMessageTarget2*>(&g_target), kScanPumpsCheat);
    if (PowerPolesOn() && RegisterGameCheat(kKeepWiresCheat, "keepwires")) AddGameCheatListener(static_cast<cIGZMessageTarget2*>(&g_target), kKeepWiresCheat);
}

}  // namespace native
