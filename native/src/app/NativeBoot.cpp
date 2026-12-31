// Platform glue of the native Metal application (no recovered counterpart on macOS); derived from the early host.
// The boot_probe sequence (src/tools/boot_probe.cpp) run inside the host: the recovered cSC4App spine against the real
// game data, with the host's window manager and graphics behind the application's hooks.
#if defined(_WIN32)
#include "ocb_windows.h"
#endif
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "gz/CheatCodeManager.h"
#include "app/NativeCheats.h"
#include "sc4/DBSegment.h"
#include "platform/GameDataPath.h"
#include "app/NativeGameData.h"
#include "app/NativeGlyphTextures.h"
#include "app/NativeModelMaker.h"
#include "app/NativeBoot.h"
#include "app/NativeAudioDirector.h"
#include "gz/FileSystem.h"
#include "gz/RZServices.h"
#include "gz/DrawSystem.h"
#include "gz/GZFramework.h"
#include "gz/GZCOMDirector.h"
#include "gz/Buffer.h"
#include "app/NativeAppServices.h"
#include "gz/cGZDBSerialRecordAsIGZFile.h"
#include "gz/CommandServer.h"
#include "gz/LogOutputBackEnd.h"
#include "gz/LogService.h"
#include "gz/GZFramework.h"
#include "lua/SCLuaInstance.h"
#include "rz/COMDirectors.h"
#include "gz/LuaScriptServer.h"
#include "app/NativeGimex.h"
#include "gz/FontSys.h"
#include "gz/cGZPersistResourceManager.h"
#include "sc4/ServiceLocator.h"
#include "sc4/StringDetokenizer.h"
#include "rz/LanguageManager.h"
#include "rz/cRZCmdLine.h"
#include "sc4/App.h"
#include "sc4/AppPlatform.h"
#include "sc4/ConfigRuleManager.h"
#include "gz/cGZDBSegmentPackedFile.h"
#include "sc4/AutoRecord.h"
#include "sc4/AppPreferences.h"
#include "app/NativeConfigInfo.h"

static int g_gameW = 1024, g_gameH = 768;       // the game's (logical) resolution: the UI lays out in it
static int g_screenW = 1440, g_screenH = 900;   // the display the window is on
static bool g_fullScreen = false;                // the window covers the display
namespace native { void InstallLuaScriptServerHost(); }   // app/NativeLuaScriptServer.cpp
namespace native {
void SetGameResolution(int width, int height, int screenWidth, int screenHeight) {
    g_gameW = width; g_gameH = height; g_screenW = screenWidth; g_screenH = screenHeight;
}
void SetFullScreenMode(bool fullScreen) { g_fullScreen = fullScreen; }
bool GraphicsIsFullScreenMode() { return g_fullScreen; }
}  // namespace native
namespace {
sc4::cSCStringDetokenizer* g_detokenizer = nullptr;
struct Graphics final : IGraphicSystemControl {
    gd::cIGZGDriver* driver = nullptr;   // the native Metal driver the application window made
    DisplayMetrics GetScreenMetrics() override { return {std::uint32_t(g_screenW), std::uint32_t(g_screenH), 32}; }
    void PreInitSetDesiredGameResolution(const DisplayMetrics&) override {}
    void PreInitSetWindowedMode(bool) override {}
    void DisableScreenBuffer() override {}
    void EnableCursorEmulation(bool) override {}
    void EnablePageFlipping(bool) override {}
    bool IsPageFlippingEnabled() override { return false; }
    void SetDefaultDriverClassID(std::uint32_t) override {}
    bool CanvasReady() override { return true; }
    DisplayMetrics GetGameMetrics() override { return {std::uint32_t(g_gameW), std::uint32_t(g_gameH), 32}; }
    gd::cIGZGDriver* GetGDriver() override { return driver; }
    int GetGDriverCount() override { return driver ? 1 : 0; }
    gd::cIGZGDriver* GetGDriverByIndex(int) override { return driver; }
    void SetGDriver(gd::cIGZGDriver*) override {}
    void SetForceNoTranslucency(bool, float) override {}
    cIGZBuffer* CreateBuffer() override { return nullptr; }
    void RenderBufferToScreen(cIGZBuffer*, const cRZRect&, const cRZRect&) override {}
    void LazyFlush() override {}
    cRZRect CanvasRect() override { return cRZRect{0, 0, 640, 480}; }
    bool IsFullScreenMode() override { return g_fullScreen; }
    std::uint32_t GetScreenPixelFormatBits() override { return 32; }
};
// The video options go through the configuration rule manager (cSC4ConfigRuleManager): the machine rules of the game's
// "Graphics Rules.sgr" pick each option group's automatic setting, and every applied setting (the Graphic Options choices,
// cSC4App::ApplyVideoPreferences) sets that setting's render properties. Its machine information is this platform's
// (app/NativeConfigInfo.cpp).
}  // namespace


namespace native {
// Windows: Documents (the game adds "SimCity 4", as the original does: Documents\SimCity 4); macOS: Application Support/Open
// City Builder; Linux: $XDG_DATA_HOME/open-city-builder (~/.local/share/...). SC4_DOCUMENTS overrides it (the tests' sandbox).
std::string DocumentsDirectory() {
    if (const char* forced = std::getenv("SC4_DOCUMENTS"); forced && *forced) return forced;
#if defined(_WIN32)
    char documents[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_PERSONAL | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, documents))) {
        std::string path = documents;
        for (char& c : path) if (c == '\\') c = '/';
        return path;
    }
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home && *home) return std::string(home) + "/Library/Application Support/Open City Builder";
#endif
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) return std::string(data) + "/open-city-builder";
    const char* home = std::getenv("HOME");
    return std::string(home && *home ? home : "/tmp") + "/.local/share/open-city-builder";
}

std::string SettingsDirectory() {
#if defined(_WIN32)
    if (!std::getenv("SC4_DOCUMENTS")) {
        char appData[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_APPDATA | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, appData))) {
            std::string path = std::string(appData) + "/Open City Builder";
            for (char& c : path) if (c == '\\') c = '/';
            std::error_code error;
            std::filesystem::create_directories(path, error);
            return path;
        }
    }
#endif
    return DocumentsDirectory();
}

// The Graphic Options' renderer row as last saved (preference +0xf13, 0 = Software), read before the window exists so the GL context
// can be made on the CPU; false without a saved preferences file.
bool SavedPreferenceSoftwareDriver() {
    const std::string path = UserDataDirectory() + "SimCity 4.cfg";
    cRZAutoRefCount<cGZDBSegmentPackedFile> segment(new cGZDBSegmentPackedFile());
    if (!segment->Init()) return false;
    cRZString text(path.c_str());
    segment->SetPath(text);
    bool software = false;
    if (segment->Open(true, false)) {
        {
            sc4::cSC4AutoLoadRecord record(static_cast<cIGZPersistDBSegment*>(segment.get()), sc4::kPreferencesRecordType,
                                           sc4::kPreferencesRecordGroup, sc4::kPreferencesRecordInstance);
            if (record.GetRecord() && record.GetVersion() == sc4::kPreferencesRecordVersion) {
                sc4::SC4Preferences loaded;
                if (record.GetRecord()->GetFieldVoid(loaded.data(), sc4::kPreferencesSize))
                    software = loaded.data()[sc4::prefs::kVideoHardwareDriver] == 0;
            }
            record.Close();
        }
        segment->Close();
    }
    segment->Shutdown();
    return software;
}

static cGZFramework* g_framework = nullptr;
static cSC4App* g_app = nullptr;
cGZFramework* BootFramework() { return g_framework; }
cSC4App* BootApplication() { return g_app; }

// The end of the GOG Windows cGZFramework::Main (0x0087ab07) after the game loop: the shutdown hooks, the application's
// PreFrameWorkShutdown (the city closed, the preferences saved), every service shut down by priority band, the lists,
// hooks and COM released. Once; false when there is no framework or it already ran.
bool ShutdownApplication() {
    static bool done = false;
    if (done || !cGZFramework::FrameWork()) return false;
    done = true;
    const bool ok = cGZFramework::sShutdown();
    std::printf("framework: shut down (%s)\n", ok ? "ok" : "failed");
    std::fflush(stdout);
    return true;
}

namespace {
std::vector<cRZString>& GameArguments() {
    static std::vector<cRZString> arguments{cRZString("sc4")};   // the program name, then the game's switches
    return arguments;
}
}  // namespace

void SetGameArguments(const std::vector<std::string>& arguments) {
    GameArguments().resize(1);
    for (const std::string& argument : arguments) GameArguments().emplace_back(argument.c_str());
}

std::string UserDataDirectory() {
    for (const cRZString& argument : GameArguments()) {
        const std::string text = argument.ToChar();
        std::string name = text.substr(0, 9);
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (text.size() > 9 && (name == "-userdir:" || name == "/userdir:")) {
            std::string path = text.substr(9);
            if (path.size() >= 2 && path.front() == '"' && path.back() == '"') path = path.substr(1, path.size() - 2);
            for (char& c : path) if (c == '\\') c = '/';
            if (!path.empty() && path.back() != '/') path += '/';
            return path;
        }
    }
    return DocumentsDirectory() + "/SimCity 4/";
}

bool RunBoot(bool verbose, bool keepAlive, gd::cIGZGDriver* driver, const std::function<void(cGZFramework&, cSC4App&)>& beforeInit) {
    int failures = 0;
    auto Step = [&](const char* name, bool ok) { std::printf("[%s] %s\n", ok ? "OK" : "FAIL", name); std::fflush(stdout); if (!ok) ++failures; };

    // The game's documents (preferences, regions, saved cities): $XDG_DATA_HOME/open-city-builder (~/.local/share/...),
    // kept between runs. SC4_DOCUMENTS overrides it (the tests point it into their sandbox).
    static const std::string docs = DocumentsDirectory();
    std::error_code docsError;
    std::filesystem::create_directories(docs, docsError);
    SetDocumentsFolderProvider([](std::string& out) { out = docs; return true; });

    auto* framework = new cGZFramework();
    g_framework = framework;
    cGZFramework::sSetFrameWork(framework);
    framework->COM().RealInit();
    auto* app = new cSC4App("SimCity 4", framework->AppView());
    g_app = app;
    app->AddRef();
    app->SetFramework(framework);
    cGZFramework::sSetApplication(app);   // the framework's application: its shutdown runs PreFrameWorkShutdown
    // Dev switch (not in the original): the debug functionality the cheat-only tools register under (Casper, DrawPaths, ...).
    if (std::getenv("SC4_DEBUGFUNCTIONALITY")) app->SetDebugFunctionalityEnabled(true);
    auto* languages = new cRZLanguageManager();
    framework->AddSystemService(languages);
    auto* resources = new cGZPersistResourceManager();
    framework->AddSystemService(resources);
    SL::spRM = resources;   // the service locator's own lookup (ServiceLocator.cpp) does not find the manager under its id yet
    sc4::SetPersistResourceManagerService(resources);   // the occupants' exemplar holders resolve their exemplars through it

    // static: the start-up hooks outlive this function when the application is kept alive
    static Graphics graphics;
    static sc4::cSC4ConfigRuleManager options;
    static gd::cIGZGDriver* s_driver = nullptr;
    static cSC4App* s_app = nullptr;
    s_driver = driver;
    s_app = app;
    InstallConfigRuleServices(
        [] { return ConfigMetrics{std::uint32_t(g_screenW), std::uint32_t(g_screenH), 32}; }, [] { return s_driver; },
        [] { return s_app && s_app->Preferences().data()[sc4::prefs::kVideoAutoConfigure] != 0; });
    {   // the configuration log (cSC4ConfigRuleManager::SetOptionsFromConfiguration, Windows 0x007d18e0)
        sc4::ConfigRuleServices& config = sc4::GetConfigRuleServices();
        config.writeLogSwitch = [](std::string& value) {
            cIGZFrameWork* framework = RZGetFrameWork();
            cRZString text;
            if (!framework || !framework->CommandLine() || !framework->CommandLine()->IsSwitchPresent(cRZString("writeLog"), text, true)) return false;
            value.assign(text.ToChar(), text.Strlen());
            return true;
        };
        config.preferences = []() -> const std::uint8_t* { return s_app ? s_app->Preferences().data() : nullptr; };
    }
    graphics.driver = driver;
    app->StartupHooks().graphicSystem = [&] { return &graphics; };
    app->StartupHooks().createVideoOptionStore = [&] { return &options; };
    // each -x:<code> switch: cGZCheatCodeManager::DoDefaultCheatCodeProcessing
    app->StartupHooks().processCheatCode = [](const cIGZString& code) {
        std::uint32_t id = 0;
        if (cGZCheatCodeManager* cheats = native::GameCheatCodeManager()) cheats->DoDefaultCheatCodeProcessing(code, id);
    };
    app->StartupHooks().messageBox = [](const std::string& text, const std::string&) { std::printf("  alert: %s\n", text.c_str()); };
    app->StartupHooks().releaseUnusedTextures = [] { native::ReleaseUnusedTextures(false); };
    app->StartupHooks().initializeManager = [](const char* name, cIGZUnknown*) { std::printf("  init %s\n", name); };
    app->StartupHooks().fileSystemDirectories = [&](sc4::FileSystemDirectories& d) {
        d.appDirectory = platform::GameAppDir(); d.dataDirectory = platform::GameDataDir();
        // The CD directories come from the file system service, as cSC4App::PreFrameWorkInit (Windows 0x00452360) reads them:
        // without a game disc its search (Windows 0x00890e98) leaves them empty.
        cIGZFileSystem* files = RZ::FS();
        d.cdAppDirectory = files ? files->CDAppDirectory() : "";
        d.cdDataDirectory = files ? files->CDDataDirectory() : "";
        return true;
    };
    app->StartupHooks().bundleGameDataDirectory = [] { std::string d = platform::GameDataDir(); d.pop_back(); return d; };
    // The window location saver, the feature manager, the tool tip manager and the missing plugin reporter are the recovered
    // classes (NativeAppServices.cpp); the nation is created by the application (NativeRegion).
    InstallAppServices(*app);
    // The glyph texture manager (text in the 3D view: signposts, labels): app/NativeGlyphTextures.cpp, Init'ed on creation.
    app->SetServiceFactory("cSC4GlyphTextureManager", []() -> cIGZUnknown* { return native::CreateGlyphTextureManager(); });
    // The string detokenizer (GZCOM 0xaa2c8c2a): the recovered default one, with #City# #Mayor# #Year# #Population# #Region#
    // answered by the IDetokenizerHost (NativeView3DWinHost.cpp). A placeholder here left every token in the game's text.
    app->SetServiceFactory("cSCStringDetokenizer", []() -> cIGZUnknown* {
        if (!g_detokenizer) {
            g_detokenizer = new sc4::cSCStringDetokenizerDefault();
            g_detokenizer->AddRef();   // this module's own reference: the service lives as long as the process
            g_detokenizer->Init();
        }
        return g_detokenizer;
    });
    // The file system service (0x2073215d, RZ::FS()): the recovered cGZFileSystem. The radio and the audio event handler
    // read the data directory from it; the application keeps taking its own directories from the hook above.
    {
        static struct final : IFileSystemHost {
            std::string CurrentAppPath() override { return platform::GameAppPath(); }
            bool BundleGameDataPath(std::string& path) override { path = platform::GameDataDir(); path.pop_back(); return true; }
            std::string FindCDROM(const std::string&) override { return {}; }   // no CD
            std::string AppObjectName() override { return "SimCity 4"; }
        } files;
        SetFileSystemHost(&files);
        app->SetServiceFactory("cGZFileSystem", []() -> cIGZUnknown* { return static_cast<cIGZFileSystem*>(new cGZFileSystem()); });
    }
    // The draw system (cGZDrawSystem, service 0xeb2ea3cb), which cGZDrawCOMDirector::OnStart adds to the framework: the framework
    // ticks it (RZGetFramework() vslots 0x48 / 0x50) and its buffers come from the graphic system's vslot 0x20 (a fresh cGZBuffer).
    {
        static struct final : IDrawSystemHost {
            void AddTickClient(cIGZSystemService* service) override { if (cGZFramework* f = cGZFramework::FrameWork()) f->AddToTick(service); }
            void RemoveTickClient(cIGZSystemService* service) override { if (cGZFramework* f = cGZFramework::FrameWork()) f->RemoveFromTick(service); }
            bool CreateBuffer(cIGZBuffer** out) override { auto* buffer = new cGZBuffer(); buffer->AddRef(); *out = buffer; return true; }
        } drawSystem;
        SetDrawSystemHost(&drawSystem);
        gz::RegisterDirectorMaker("cGZDrawSystem", []() -> cIGZUnknown* { return static_cast<cIGZDrawSystem*>(new cGZDrawSystem()); });
    }
    // The framework command server (0xeb903a32): the keyboard shortcuts and the cheat code dialog run commands through it,
    // and its dispatcher sends each one as a message on message server 2 to the windows that listen for it.
    app->SetServiceFactory("cGZCommandServer", []() -> cIGZUnknown* { return static_cast<cIGZCommandServer*>(new cGZCommandServer()); });
    // The log service (0x9b69c4e): its back ends write to the framework's standard output or to the -GZLog file.
    nGZLog::InstallFrameworkLogServiceHost();
    app->SetServiceFactory("nGZLog::cService", []() -> cIGZUnknown* { return static_cast<cIGZSystemService*>(new nGZLog::cService()); });
    cRZString text;
    cRZCmdLine::JoinArguments(GameArguments(), text);
    cRZCmdLine line(text.ToChar());
    framework->SetCommandLine(line);

    // The game-data registry (sc4game) before any scripting host: the original has it as a system service from app init, so
    // the app's Lua mirrors it when it opens; made on first use, it came after the app's Lua, which then never had sc4game.
    NativeGameDataRegistry();
    // GZCOM class cSCLua (0xea10c4a2 / 0x4b2811aa): the scripting host on the vendored Lua 5.0 (the app's Lua, advisors, tutorial).
    gz::RegisterDirectorMaker("cSCLua", +[]() -> cIGZUnknown* { return lua5::MakeSCLuaObject(); });
    // The script server (cGZLuaScriptServer) and its command generator (GZCOM 0x2bd13fb4: every command as sc4app.<name>).
    InstallLuaScriptServerHost();
    // GZCOM class 0x0a32c0da (cGZResManCOMDirector): a database record as a file (SC4GetResourceAsFile, the Gimex reader / writer).
    gz::RegisterDirectorMaker("CreateGZDBSerialRecordAsIGZFile", &gz::CreateGZDBSerialRecordAsIGZFile);
    // The Gimex reader / writer classes and the port's PNG / BMP codecs behind them (snapshots, image views).
    native::InstallImageCodecs();
    if (beforeInit) beforeInit(*framework, *app);
    Step("PreFrameWorkInit", app->PreFrameWorkInit());
    // The framework's PreAppInit starts the services by priority; the log service (8999999) comes first.
    {
        void* found = nullptr;
        if (framework->GetSystemService(nGZLog::kServiceID_cService, nGZLog::kGZIID_cIService, &found) && found) {
            auto* log = static_cast<nGZLog::cIService*>(found);
            if (auto* service = dynamic_cast<nGZLog::cService*>(log)) service->Init();
            log->Release();
        }
    }
    // The draw system (priority 1500000, added by cGZDrawCOMDirector::OnStart) starts next: its Init joins the framework's tick.
    {
        void* found = nullptr;
        if (framework->GetSystemService(kGZSID_cGZDrawSystem, kGZIID_cIGZSystemService, &found) && found) {
            auto* drawSystem = static_cast<cIGZSystemService*>(found);
            drawSystem->Init();
            drawSystem->Release();
        }
    }
    // The font system (priority 900000) next: its Init names the four generic faces and marks it started, so its Shutdown
    // releases the registry's fonts.
    {
        void* found = nullptr;
        if (framework->GetSystemService(kGZFontSysDefaultServiceID, kGZIID_cIGZSystemService, &found) && found) {
            auto* fonts = static_cast<cIGZSystemService*>(found);
            fonts->Init();
            fonts->Release();
        }
    }
    AudioPreAppInit(*framework);   // the framework's PreAppInit for the sound services, when the audio director was added
    // The framework's PreAppInit starts the services of priority -1999999 and up. The native boot runs the application's
    // steps itself, so it starts the command server (priority -1000000: its message dispatcher and string generator) here.
    {
        void* found = nullptr;
        if (framework->GetSystemService(kGZSID_cGZCommandServer, kGZIID_cIGZCommandServer, &found) && found) {
            auto* commands = static_cast<cIGZCommandServer*>(found);
            commands->Init();
            commands->Release();
        }
    }
    // The script server (priority -999999) starts next: its Lua and the command generator over the command server.
    {
        void* found = nullptr;
        if (framework->GetSystemService(kGZSID_cGZLuaScriptServer, kGZIID_cIGZLuaScriptServer, &found) && found) {
            auto* scripts = static_cast<cIGZLuaScriptServer*>(found);
            const bool started = scripts->Init();
            std::printf("  script server: %s\n", started ? "started" : "failed");
            scripts->Release();
        }
    }
    Step("Init", app->Init());
    Step("PostFrameWorkInit", app->PostFrameWorkInit());
    std::printf("  resource segments: %u\n", static_cast<unsigned>(resources->GetSegmentCount()));
    if (!keepAlive) {   // the host keeps the application alive when it goes on to build UI from the game data
        Step("PreFrameWorkShutdown", app->PreFrameWorkShutdown());
        Step("Shutdown", app->Shutdown());
    }
    return failures == 0;
}
sc4::cSCStringDetokenizer* NativeDetokenizer() { return g_detokenizer; }

}  // namespace native
