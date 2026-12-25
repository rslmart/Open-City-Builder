// NativeNam — the NAM.dll switch: finds the DLL in a Plugins folder, reads NAM.ini beside it, and gives NAM's scripts the
// DLL version global. The behaviors themselves live in the game code they change, each behind its NamSettings field.
#include "app/NativeNam.h"
#include "app/ShownCity.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/NativeBoot.h"
#include "app/NativeUi.h"
#include "gz/WinHTML.h"
#include "gz/WinKeyAcceleratorRes.h"
#include "lua/ISCLua.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZString.h"
#include "sc4/AdvisorSystem.h"
#include "sc4/App.h"
#include "sc4/AppResources.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewInputControlNetworkTool.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"

namespace native {
namespace {

constexpr std::uint32_t kMsgCityInitDone = 0x26d31ec1;
constexpr std::uint32_t kNamShortcutCommands[4] = {0x8be098f4, 0x4be098f7, 0x6be098fa, 0x4be098fd};   // monorail, one-way, dirt, ground hwy
constexpr std::uint32_t kNamKeyTableGroup = 0xfb577fa1, kNamKeyTableInstance = 0xbafc749c;

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// The top-level file of a folder with this name in any letter case (Windows names are case-insensitive), or empty.
std::filesystem::path FindFile(const std::string& folder, const std::string& lowerName) {
    std::error_code error;
    if (folder.empty() || !std::filesystem::is_directory(folder, error)) return {};
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (entry.is_regular_file(error) && Lower(entry.path().filename().string()) == lowerName) return entry.path();
    }
    return {};
}

// The Plugins folders a DLL is found in, the player's own first (where NAM's instructions put it), then the installers'
// default folder, then the game's.
std::vector<std::string> PluginFolders() {
    std::vector<std::string> folders;
    cSC4App* app = BootApplication();
    if (app) {
        cRZString user;
        app->GetUserPluginDirectory(user);
        folders.emplace_back(user.ToChar());
    }
    if (g_installerPluginsHook) folders.push_back(g_installerPluginsHook());
    if (app) {
        cRZString game;
        app->GetPluginDirectory(game);
        folders.emplace_back(game.ToChar());
    }
    return folders;
}

// NAM.ini as the DLL reads it (mINI): section and key names case-insensitive, values compared as written; a key changes
// its default only when its value is the opposite word ("false" for a default of true, "true" for a default of false).
void ReadIni(const std::filesystem::path& path, NamSettings& settings) {
    std::ifstream file(path);
    if (!file) {
        std::fprintf(stderr, "NAM: no NAM.ini beside %s, default settings\n", path.parent_path().string().c_str());
        return;
    }
    struct Key { const char* name; bool* value; };
    const Key keys[] = {
        {"enablekeyboardshortcuts", &settings.keyboardShortcuts},
        {"enablediagonalstreets", &settings.diagonalStreets},
        {"disableautoconnect", &settings.disableAutoconnect},
        {"enabletunnels", &settings.tunnels},
        {"reduceferrybridgeheight", &settings.reduceFerryBridgeHeight},
        {"enablerul2enginepatch", &settings.rul2Engine},
        {"enablenetworkslopepatch", &settings.networkSlopes},
        {"enableflexpuzzlepiecepatch", &settings.flexPuzzlePieces},
        {"enablecommutelooppatch", &settings.commuteLoop},
        {"enabledirtroadaccesspatch", &settings.dirtRoadAccess},
        {"enableverticalpathseparationpatch", &settings.verticalPathSeparation},
        {"enabledualnetworktransitpatch", &settings.dualNetworkTransit},
        {"enabletransportmenupatch", &settings.transportMenu},
        {"enablebridgeshoreabutmentpatch", &settings.bridgeShoreAbutment},
        {"enablebridgefarabutmentclearancepatch", &settings.bridgeFarAbutmentClearance},
        {"enableparallelbridgespatch", &settings.parallelBridges},
        {"enabledirtroadregionaltransportmappatch", &settings.dirtRoadRegionalTransportMap},
    };
    std::string section;
    std::string line;
    while (std::getline(file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = Lower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }
        const auto equals = line.find('=');
        if (section != "nam" || equals == std::string::npos) continue;
        const std::string name = Lower(Trim(line.substr(0, equals)));
        const std::string value = Trim(line.substr(equals + 1));
        for (const Key& key : keys) {
            if (name == key.name && value == (*key.value ? "false" : "true")) *key.value = !*key.value;
        }
    }
}

void Report(const std::filesystem::path& dll, const NamSettings& s) {
    std::fprintf(stderr, "NAM: %s found: NAM.dll %s behaviors on\n", dll.string().c_str(), kNamDllVersion);
    struct Row { const char* name; bool on; };
    const Row rows[] = {
        {"keyboard shortcuts", s.keyboardShortcuts}, {"diagonal streets", s.diagonalStreets},
        {"auto-connect off", s.disableAutoconnect}, {"tunnels", s.tunnels}, {"ferry bridge height", s.reduceFerryBridgeHeight},
        {"RUL2 engine", s.rul2Engine}, {"network slopes", s.networkSlopes}, {"FLEX puzzle pieces", s.flexPuzzlePieces},
        {"commute loop", s.commuteLoop}, {"dirt road access", s.dirtRoadAccess},
        {"vertical path separation", s.verticalPathSeparation}, {"dual network transit", s.dualNetworkTransit},
        {"transport menu", s.transportMenu}, {"bridge shore abutment", s.bridgeShoreAbutment},
        {"bridge far abutment clearance", s.bridgeFarAbutmentClearance}, {"parallel bridges", s.parallelBridges},
        {"dirt road regional map", s.dirtRoadRegionalTransportMap},
    };
    for (const Row& row : rows) std::fprintf(stderr, "NAM:   %s %s\n", row.name, row.on ? "on" : "off");
}

class NamTarget final : public cIGZMessageTarget2, public platform::MainSide, public platform::ListenerNeeds {
public:
    Need Needs(cIGZMessage2*) const override { return Need::Free; }   // the type only; the view queues the tool change
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != kGZIID_cIGZMessageTarget2) { *out = nullptr; return false; }
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        const std::uint32_t type = message->GetType();
        const NamSettings* nam = Nam();
        if (!nam) return true;
        // The DLL's ProcessKeyboardShortcut: the monorail, one-way road, dirt road and ground highway tool commands NAM's key
        // tables bind (the city view does not listen for them) go to the city view as its own commands.
        for (std::uint32_t command : kNamShortcutCommands)
            if (type == command) {
                auto* view = dynamic_cast<sc4::cSC4View3DWin*>(SL::spView3DWin);
                if (!view) return true;
                view->ProcessViewCommand(type);   // not DoMessage: the copy of a message from the simulation thread is no command message
                if (std::getenv("SC4_DEBUG") && platform::OwnsCityLock()) {   // the current tool is the city's
                    auto* tool = dynamic_cast<sc4::cSC4ViewInputControlNetworkTool*>(view->GetCurrentViewInputControl());
                    std::printf("NAM: shortcut %08x: city view tool %s %d\n", type, tool ? "network" : "other", tool ? int(tool->NetworkType()) : -1);
                }
                return true;
            }
        if (type != kMsgCityInitDone) return true;
        // The DLL's RegisterKeyboardShortcuts (EnableKeyboardShortcuts): its own key table {a2e3d533, fb577fa1, bafc749c},
        // when the data has it, joins the city view's accelerator. NAM 50 instead overrides the city view's table itself.
        if (nam->keyboardShortcuts) {
            auto* view = dynamic_cast<sc4::cSC4View3DWin*>(SL::spView3DWin);
            cIGZWinKeyAccelerator* keys = view ? view->GetKeyAccelerator() : nullptr;
            std::vector<std::uint8_t> bytes;
            if (keys && LoadResourceBytes(gz::kKeyAcceleratorResType, kNamKeyTableGroup, kNamKeyTableInstance, bytes)) {
                gz::cRZWinKeyAcceleratorRes table;
                table.SerialRead(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                table.ApplyTo(keys);
                std::fprintf(stderr, "NAM: key table: %zu bindings\n", table.Bindings().size());
            }
        }
        // The DLL's PostCityInit: nam_dll_version in the city's advisor scripts, which NAM's own scripts check to warn about a
        // missing DLL.
        sc4::cSC4AdvisorSystem* system = sc4::cSC4AdvisorSystem::Instance();
        cISCLua* lua = system ? system->GetScriptingContext() : nullptr;
        if (!lua) return true;
        // NAM's scripts warn unless the version shares their expected major.minor (nam_dll_version_expected, a patch level at
        // or above it): NAM 50 expects 1.3.0. The behaviors here are DLL 1.4.2's, a superset of every earlier 1.x DLL's, so an
        // expected 1.x up to 1.4 is answered with that version; a newer one gets 1.4.2 and NAM's warning stays.
        std::string version = kNamDllVersion;
        lua->GetGlobal("nam_dll_version_expected");
        if (lua->IsString(-1)) {
            const char* expected = lua->ToString(-1);
            int major = 0, minor = 0, patch = 0;
            if (expected && std::sscanf(expected, "%d.%d.%d", &major, &minor, &patch) == 3 && major == 1 && minor <= 4)
                version = expected;
        }
        lua->Pop(1);
        std::fprintf(stderr, "NAM: nam_dll_version %s\n", version.c_str());
        lua->PushLString(version.c_str(), static_cast<int>(version.size()));
        lua->SetGlobal("nam_dll_version");
        return true;
    }
} g_namTarget;

}  // namespace

std::filesystem::path FindPluginFile(const std::string& lowerName) {
    for (const std::string& folder : PluginFolders()) {
        const std::filesystem::path file = FindFile(folder, lowerName);
        if (!file.empty()) return file;
    }
    return {};
}

const NamSettings* Nam() {
    static bool searched = false;
    static NamSettings settings;
    static bool found = false;
    if (!searched && BootApplication()) {
        searched = true;
        for (const std::string& folder : PluginFolders()) {
            const std::filesystem::path dll = FindFile(folder, "nam.dll");
            if (dll.empty()) continue;
            const std::filesystem::path ini = FindFile(folder, "nam.ini");
            ReadIni(ini.empty() ? dll.parent_path() / "NAM.ini" : ini, settings);
            Report(dll, settings);
            found = true;
            break;
        }
    }
    return found ? &settings : nullptr;
}

void InstallNam() {
    g_namSettingsHook = &Nam;
    if (!SL::spMS2) return;
    SL::spMS2->AddNotification(&g_namTarget, kMsgCityInitDone);
    for (std::uint32_t command : kNamShortcutCommands) SL::spMS2->AddNotification(&g_namTarget, command);
}

}  // namespace native
