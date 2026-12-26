// cSC4App city life cycle: new city, close with / without saving, the quit requests and the application messages.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/NativeAutoSave.h"
#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeCitySystems.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/App.h"
#include "sc4/Lot.h"
#include "sc4/SC4UI.h"
#include "sc4/Simulator.h"
#include "sc4/View3DWin.h"
#include "tool_in_hand.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Event { std::string how; std::uint32_t type; };
std::vector<Event> g_events;
cSC4App* g_app = nullptr;
std::string g_settings;
ToolInHand* g_tool = nullptr;
std::vector<std::vector<std::uint8_t>> g_saved;   // the record of the building under it, of every save

struct Server final : cIGZMessageServer2 {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool MessageSend(cIGZMessage2* m) override {
        g_events.push_back({"send", m->GetType()});
        if (g_tool && m->GetType() == 0x26c63343) g_saved.push_back(g_tool->Record());
        return true;
    }
    bool MessagePost(cIGZMessage2* m, bool) override { g_events.push_back({"post", m->GetType()}); return true; }
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2* m, cIGZMessageTarget2* t) override { g_events.push_back({"target", m->GetType()}); target = t; return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 1; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
    cIGZMessageTarget2* target = nullptr;
};

struct City final : cISC4City {
    int refs = 1, inits = 0, shutdowns = 0;
    bool saveDisabled = false;
    std::string path;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { --refs; if (refs == 0) { destroyed = true; } return refs; }
    bool Init() override { ++inits; return true; }
    bool Shutdown() override { ++shutdowns; return true; }
    void SetCitySerialNumber(std::uint32_t) override {}
    void GetCitySaveFilePath(cIGZString& out) const override { out.AssignFromCString(path.c_str()); }
    void SetCitySaveFilePath(const cIGZString& p) override { path = p.ToChar(); }
    void SetCityNameChanged(bool) override {}
    bool IsSaveDisabled() const override { return saveDisabled; }
    [[maybe_unused]] static inline bool destroyed = false;
};

struct Regional final : cISC4RegionalCity {
    int setups = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    void SetupCity(cISC4City*) override { ++setups; }
    std::uint32_t GetCitySerialNumber() const override { return 7; }
    void GetCitySaveFilePath(cIGZString& out) const override { out.AssignFromCString("/r/c.sc4"); }
};
}  // namespace

// What app/NativeAutoSave.cpp takes from the rest of the game.
namespace native {
cSC4App* BootApplication() { return g_app; }
std::string SettingsDirectory() { return g_settings; }
sc4::cSC4Simulator* CitySimulatorObject() {
    static auto* const simulator = new sc4::cSC4Simulator();
    return simulator;
}
void CityStateReport(const std::string&) {}
sc4::cSC4View3DWin* CityView3DWin() {   // its address only: the two calls below look at nothing of it
    alignas(sc4::cSC4View3DWin) static char view[sizeof(sc4::cSC4View3DWin)];
    return reinterpret_cast<sc4::cSC4View3DWin*>(view);
}
}  // namespace native
std::vector<sc4::cSC4ViewInputControl*> sc4::cSC4View3DWin::PutToolsAside() { return g_tool->PutAside(); }
void sc4::cSC4View3DWin::TakeToolsBack(const std::vector<cSC4ViewInputControl*>& aside) { ToolInHand::TakeBack(aside); }
void sc4::cSC4Lot::GetBoundingRect(std::int32_t*) const {}   // no lot is under it
void nSC4UI::GenericNotificationDialog(const cIGZString&, const cIGZString&) {}

int main() {
    Server server;
    SL::spMS2 = &server;
    auto* app = new cSC4App("SimCity 4");
    app->AddRef();
    City* city = nullptr;
    Regional regional;
    cRZAutoRefCount<cISC4RegionalCity> holder(&regional);
    std::vector<std::string> screens;
    int quits = 0;
    bool confirmAnswer = false;
    int modalAnswer = 0;
    sc4::AppCityHooks& hooks = app->CityHooks();
    std::vector<City*> madeCities;   // City::Release never deletes, so the test frees them
    hooks.createCity = [&]() -> cISC4City* { city = new City; madeCities.push_back(city); return city; };
    hooks.destroyCurrentScreen = [&] { screens.push_back("destroy"); };
    hooks.createCityScreen = [&] { screens.push_back("city"); };
    hooks.createRegionScreen = [&] { screens.push_back("region"); };
    hooks.confirm = [&](const std::string&, const std::string&) { return confirmAnswer; };
    hooks.scriptedModal = [&](std::uint32_t, std::uint32_t) { return modalAnswer; };
    hooks.quitFramework = [&] { ++quits; };
    hooks.loadText = [](std::uint32_t, std::uint32_t) { return std::string("text"); };

    // a new city: screens first, then the city comes up with its notification sequence
    CHECK(app->RequestNewCity(&holder));
    CHECK(city && app->GetCity() == city && city->inits == 1 && regional.setups == 1);
    CHECK(screens.size() == 2 && screens[0] == "destroy" && screens[1] == "city");
    CHECK(g_events.size() == 5 && g_events[0].how == "send" && g_events[0].type == 0x26d31ec0 && g_events[1].how == "post" &&
          g_events[1].type == 0x2b96b3ea && g_events[4].type == 0xea8ae29a);

    {   // the auto save while the player's tool hovers: what it writes is what a save without a mark writes, and the tool is back after it
        const std::filesystem::path work = std::filesystem::temp_directory_path() / "sc4_appcity_test";
        std::filesystem::create_directories(work / "Regions" / "R");
        const std::string own = (work / "Regions" / "R" / "City - A.sc4").string();
        g_settings = work.string();
        g_app = app;
        setenv("SC4_AUTOSAVEMS", "500", 1);
        native::SaveAutoSaveSettings({true, 5, true});
        city->path = own;
        ToolInHand tool;
        g_tool = &tool;
        app->SaveCity(cRZString(own.c_str()), false);
        tool.Hover();
        CHECK(g_saved.size() == 1 && tool.Record() != g_saved[0]);
        g_events.clear();
        native::TickAutoSave(1000, false);
        CHECK(g_events.empty());
        native::TickAutoSave(2000, true);   // a drag
        CHECK(g_events.empty());
        native::TickAutoSave(2001, false);
        CHECK(g_saved.size() == 2 && g_saved[1] == g_saved[0] && tool.Record() == g_saved[0]);
        tool.Hover();
        CHECK(tool.Record() != g_saved[0]);
        g_tool = nullptr;
        city->path.clear();
        std::filesystem::remove_all(work);
    }

    // a second request while a city is open asks first: "no" closes without saving, then the new city opens
    g_events.clear();
    City* first = city;
    confirmAnswer = false;
    CHECK(app->RequestNewCity(&holder));
    CHECK(first->shutdowns == 1 && city != first && city->inits == 1);
    CHECK(g_events[0].type == 0x26d31ec2 && g_events[1].type == 0x26d31ec3);

    // answering yes tries to save; a city without a save path cannot, so nothing closes
    confirmAnswer = true;
    City* second = city;
    CHECK(!app->RequestCloseCity(true));
    CHECK(app->GetCity() == second && second->shutdowns == 0);
    second->saveDisabled = true;
    CHECK(!app->RequestSaveCity(true, false));

    // quit requests post the quit message to the application, which quits once
    g_events.clear();
    modalAnswer = static_cast<int>(0x8a921f5b);          // "no, do not save" differs from the cancel answer
    modalAnswer = 0;                                      // cancel: nothing happens
    second->saveDisabled = false;
    CHECK(!app->RequestQuit(true, false));
    CHECK(g_events.empty());
    CHECK(app->RequestQuit(false, false));
    CHECK(!g_events.empty() && g_events.back().how == "target" && g_events.back().type == 0x29a89b05);
    cRZMessage2Standard quit;
    quit.SetType(0x29a89b05);
    CHECK(app->DoMessage(&quit));
    CHECK(quits == 1 && app->GetCity() == nullptr);
    CHECK(!app->Quit());

    // application state messages
    cRZMessage2Standard state;
    state.SetType(0xea8ae29a); app->DoMessage(&state); CHECK(app->GetAppState() == 2);
    state.SetType(0xcbb5bb45); app->DoMessage(&state); CHECK(app->GetAppState() == 1);
    state.SetType(0x26d31ec2); app->DoMessage(&state); CHECK(app->GetAppState() == 0);

    // post-framework set-up: the command layer (sc4/CommandSystemSupport.h) is made by PostFrameWorkInit itself, once
    std::vector<std::string> initialised;
    app->StartupHooks().initializeManager = [&](const char* name, cIGZUnknown*) { initialised.push_back(name); };
    CHECK(app->PostFrameWorkInit() && initialised.empty());
    CHECK(app->PostFrameWorkInit());
    {
        std::ofstream("/tmp/appcity_script.lua") << "x";
        cRZString existing("/tmp/appcity_script.lua"), missing("/tmp/does_not_exist.lua");
        CHECK(app->FindTestScript(existing) && !app->FindTestScript(missing));
    }

    // plug-in libraries and shutdown
    CHECK(!app->AddDynamicLibraryByPath(cRZString("/nonexistent/lib.so"), true));
    CHECK(![&] { cRZString dir("/nonexistent/"); return app->AddDynamicLibraryByName(cRZString("nothing"), &dir, false); }());
    CHECK(app->PreFrameWorkShutdown());
    CHECK(app->Shutdown());

    SL::spMS2 = nullptr;
    app->Release();
    for (City* c : madeCities) delete c;
    if (failures == 0) std::puts("sc4_appcity: all passed");
    return failures ? 1 : 0;
}
