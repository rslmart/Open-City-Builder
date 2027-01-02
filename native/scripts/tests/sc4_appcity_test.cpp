// cSC4App city life cycle: new city, close with / without saving, the quit requests and the application messages. And, with a simulation
// thread (mod "simthread"), a panel's change that waits for the city: made before a save is written, dropped when the city is left unsaved.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <csignal>
#include <sys/resource.h>
#include <SDL.h>
#include <SDL3/SDL_events.h>

#include "app/NativeAutoSave.h"
#include "app/NativeCitySave.h"
#include "app/NativeCitySystems.h"
#include "city_owner.h"
#include "tool_in_hand.h"
#include "app/ShownCity.h"
#include "region_pictures.h"
#include "render/gd/ViewEffects.h"
#include "gz/cGZMessageServer2.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "gz/cGZPersistResourceManager.h"
#include "jobs/ParallelRunner.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZOStream.h"
#include "sc4/App.h"
#include "sc4/AutoHelpers.h"
#include "sc4/SC4UI.h"
#include "sc4/Simulator.h"
#include "sc4/View3DWin.h"
#include "sc4/CellKey.h"
#include "sc4/DBSegment.h"
#include "sc4/Lot.h"
#include "sc4/SaveGame.h"
#include "sc4/ShownAdvice.h"
#include "sc4/cSC4City.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Event { std::string how; std::uint32_t type; };
std::vector<Event> g_events;

struct Server final : cIGZMessageServer2 {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool MessageSend(cIGZMessage2* m) override { g_events.push_back({"send", m->GetType()}); return true; }
    bool MessagePost(cIGZMessage2* m, bool) override {
        g_events.push_back({"post", m->GetType()});
        if (m->GetType() == 0xba44eb51) announcedOn = std::this_thread::get_id();
        return true;
    }
    std::thread::id announcedOn;
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2* m, cIGZMessageTarget2* t) override { g_events.push_back({"target", m->GetType()}); target = t; return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { g_events.push_back({"tick", 0}); waits = 0; return true; }
    std::uint32_t GetMessageQueueSize() override { return waits; }
    std::uint32_t waits = 0;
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
    mutable int saves = 0, saved = 0;   // asked for its path: a save was started, with this funding in the city
    int funding = 0;
    void GetCitySaveFilePath(cIGZString& out) const override { ++saves; saved = funding; out.AssignFromCString(path.c_str()); }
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
// The host of a real cSC4City (the load-validation case reads one from a city file).
struct CityHost final : sc4::ICityHost {
    std::uint32_t CreateCitySerialNumber() override { return 1; }
    void GetCurrentLanguageAndCountry(int& l, int& c) override { l = 1; c = 1; }
    cIGZUnknown* CreateComponent(std::uint32_t, std::uint32_t) override { return nullptr; }
    void PostMessage(cIGZMessage2*) override {}
    void SendMessage(cIGZMessage2*) override {}
};
// The city's advice behind a window's copy (sc4/ShownAdvice.h). Its release looks at the queue, as the end of what a call holds may.
struct CityAdvice final : sc4::cSC4Advice {
    int held = 0;
    std::uint32_t AddRef() override { return ++held; }
    std::uint32_t Release() override { (void)platform::ToolEventQueue().Empty(); return --held; }
};
// The simulation thread: no ticks, it only makes the calls that wait.
struct SimHooks final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    int clicks = 0;   // handed to the tools
    std::atomic<int> calls{0};   // made to the end
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([this](const platform::ToolEvent& e) {
            if (e.call) e.call(), ++calls;
            else ++clicks;
        });
        platform::ToolEventQueue().Publish({});   // as the game's: finished
    }
};
cSC4App* g_app = nullptr;
std::string g_settings;

// The city's owner while the main thread draws without it: it runs flat out and takes what waits.
struct Simulation final : platform::CityWorkerHooks {
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([](const platform::ToolEvent& event) { event.call(); });
        platform::ToolEventQueue().Publish({});
    }
    bool CanTick() override { return true; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        if (cGZMessageServer2* server = messages) server->OnTick(0);
        ++ticks;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        return 0;
    }
    std::atomic<cGZMessageServer2*> messages{nullptr};
    std::atomic<int> ticks{0};
};
// A real city whose region picture is a number: how many were drawn so far.
struct PictureHost final : sc4::ICityHost {
    std::uint32_t CreateCitySerialNumber() override { return 1; }
    void GetCurrentLanguageAndCountry(int& l, int& c) override { l = 1; c = 1; }
    cIGZUnknown* CreateComponent(std::uint32_t, std::uint32_t) override { return nullptr; }
    void PostMessage(cIGZMessage2*) override {}
    void SendMessage(cIGZMessage2*) override {}
    static void Write(cIGZPersistDBSegment& segment, std::uint32_t number, std::uint32_t count) {
        for (std::uint32_t instance = 0; instance < count; ++instance) {
            std::uint32_t picture[2] = {number, instance};
            segment.WriteRecord({instance % 2 ? 0x2026960bu : 0x8a2482b9u, 0x4a2482bb, instance}, picture, sizeof picture);
        }
    }
    bool WriteRegionViewThumbnail(cIGZPersistDBSegment& segment) override {
        if (scene) return sc4::SC4WriteCityRegionViewThumbnail(&segment, *scene);
        return Write(segment, static_cast<std::uint32_t>(++drawn), 8), true;
    }
    void WriteDefaultRegionViewThumbnail(cIGZPersistDBSegment& segment) override { Write(segment, 0, 4); }   // the stock picture
    cIGZPersistDBSegment* OpenSaveGame(const cIGZString& path) override {
        auto* segment = new sc4::cSC4DBSegment();
        segment->AddRef();
        segment->Init();
        segment->SetPath(path);
        if (segment->Open(true, false)) return segment->AsIGZPersistDBSegment();
        segment->Release();
        return nullptr;
    }
    void CloseSaveGame(cIGZPersistDBSegment* segment) override { segment->Close(), segment->Shutdown(), segment->Release(); }
    bool FileExists(const cIGZString& path) override { return std::filesystem::exists(path.ToChar()); }
    int drawn = 0;
    PictureScene* scene = nullptr;   // the pictures by the real function (region_pictures.h)
};
// What the game has between the save's messages and the city (app/NativeCity.cpp, CitySaveTarget).
ToolInHand* g_tool = nullptr;
constexpr std::array<std::uint32_t, 3> kUnderTool{0x70011, 1, 1};   // the record of the building under it
struct SaveTarget final : cIGZMessageTarget2 {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        auto* m = static_cast<cIGZMessage2Standard*>(message);
        writtenOn = std::this_thread::get_id();
        ++saves;
        temporary = static_cast<cIGZString*>(m->GetVoid2())->ToChar();
        if (during) std::exchange(during, nullptr)();
        city->WriteRegionViewThumbnail(*static_cast<cIGZPersistDBSegment*>(m->GetVoid1()), *static_cast<cIGZString*>(m->GetVoid3()), m->GetData4() != 0, m->GetData4() == 2);
        std::vector<std::uint8_t> building = g_tool->Record();
        static_cast<cIGZPersistDBSegment*>(m->GetVoid1())->WriteRecord({kUnderTool[0], kUnderTool[1], kUnderTool[2]}, building.data(), static_cast<std::uint32_t>(building.size()));
        return true;
    }
    sc4::cSC4City* city = nullptr;
    std::thread::id writtenOn;
    int saves = 0;   // begun
    std::string temporary;   // the last one's file, until it is whole
    std::function<void()> during;   // once, in the middle of a save
};
struct SaveOver final : cIGZMessageTarget2 {   // hears that a save is over
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2*) override { ++count; return true; }
    int count = 0;
};
using Records = std::map<std::array<std::uint32_t, 3>, std::vector<std::uint8_t>>;
Records RecordsOf(PictureHost& host, const std::string& file) {
    Records out;
    cIGZPersistDBSegment* segment = host.OpenSaveGame(cRZString(file.c_str()));
    if (!segment) return out;
    auto* keys = new cGZPersistResourceKeyList();
    keys->AddRef();
    segment->GetResourceKeyList(*keys);
    for (std::uint32_t i = 0; i < keys->Size(); ++i) {
        const cGZPersistResourceKey key = *keys->GetKey(i);
        std::uint32_t size = segment->GetRecordSize(key);
        std::vector<std::uint8_t> bytes(size);
        segment->ReadRecord(key, bytes.data(), size);
        out[{key.type, key.group, key.instance}] = std::move(bytes);
    }
    keys->Release();
    host.CloseSaveGame(segment);
    return out;
}
int g_takes = 0;   // of the city by the main thread
int g_pictures = 0;
bool g_asks = false;   // a tool asks for a dialog just before the main thread has the city
// The packing of a save, which takes a while: it waits until `g_together` saves are packed, then 50 ms.
std::atomic<int> g_packing{0}, g_together{1};
void PackSlowly(std::size_t chunks, void (*run)(void*, std::size_t), void* context) {
    if (!platform::OwnsCityLock()) {
        ++g_packing;
        for (int i = 0; i < 5000 && g_packing < g_together; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    for (std::size_t i = 0; i < chunks; ++i) run(context, i);
}
}  // namespace

// What app/NativeAutoSave.cpp takes from the rest of the game.
namespace native {
cSC4App* BootApplication() { return g_app; }
std::string SettingsDirectory() { return g_settings; }
sc4::cSC4Simulator* g_simulator = nullptr;
sc4::cSC4Simulator* CitySimulatorObject() { return g_simulator; }
void TakeCameraMail() {
    if (std::exchange(g_asks, false)) platform::CityLockData().asking = true;
}
bool g_inputHeld = false;
bool InputHeld() { return g_inputHeld; }
void CityStateReport(const std::string&) {}
sc4::cSC4View3DWin* CityView3DWin() {   // its address only: the two calls below look at nothing of it
    alignas(sc4::cSC4View3DWin) static char view[sizeof(sc4::cSC4View3DWin)];
    return reinterpret_cast<sc4::cSC4View3DWin*>(view);
}
ShownCity g_shownCity([](CityFigures& out) {
    out.city = out.simulator = true;
    out.saveDisabled = g_app && g_app->GetCity() && g_app->GetCity()->IsSaveDisabled();
});
}  // namespace native
void sc4::cSC4View3DWin::SuspendViewInputControls() { g_tool->PutAside(); }
void sc4::cSC4View3DWin::ResumeViewInputControls() { g_tool->TakeBack(); }
void sc4::cSC4Lot::GetBoundingRect(std::int32_t*) const {}   // no lot is under it
int g_dialogs = 0;   // of failed saves, by the main thread
void nSC4UI::GenericNotificationDialog(const cIGZString&, const cIGZString&) { g_dialogs += platform::OnMainThread() ? 1 : 100; }

int main() {
    const std::filesystem::path work = std::filesystem::temp_directory_path() / "sc4_appcity_test";
    std::filesystem::create_directories(work);
    g_settings = work.string();
    const std::string log = (work / "perf.log").string();
    setenv("SC4_PERFLOG", log.c_str(), 1);
    setenv("SC4_AUTOSAVEMS", "500", 1);
    platform::MarkMainThread();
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
    CHECK(platform::NoCity());
    CHECK(app->RequestNewCity(&holder));
    CHECK(!platform::NoCity());   // the lock hears of the city that came (platform/CityLock.h nocity)
    CHECK(city && app->GetCity() == city && city->inits == 1 && regional.setups == 1);
    CHECK(screens.size() == 2 && screens[0] == "destroy" && screens[1] == "city");
    CHECK(g_events.size() == 5 && g_events[0].how == "send" && g_events[0].type == 0x26d31ec0 && g_events[1].how == "post" &&
          g_events[1].type == 0x2b96b3ea && g_events[4].type == 0xea8ae29a);

    {   // port (simthread): while the main thread scrolls without the city, the housekeeping that is due takes it 0 times, and so does the autosave;
        // the one that a script wants of the main thread takes it, by name
        g_app = app;
        native::SaveAutoSaveSettings({true, 5, true});
        CHECK(sc4::g_packLargeCities && native::ParseAutoSaveSettings("on=1\n").smallerSaves && !native::ParseAutoSaveSettings(native::FormatAutoSaveSettings({true, 5, true, false})).smallerSaves);
        auto* resources = new cGZPersistResourceManager();
        resources->AddRef();
        SL::spRM = resources;
        struct Unused final : cGZPersistResource {
            ~Unused() override = default;
        };
        auto* cache = new cGZPersistCacheStrategyBasic();
        cache->AddRef();
        CHECK(resources->AddCacheStrategy(cache));
        const cGZPersistResourceKey unused{1, 2, 3};
        CHECK(cache->CacheResource(unused, *new Unused));
        native::g_simulator = new sc4::cSC4Simulator();   // never started: paused by nobody
        Simulation simulation;
        platform::CityStartWorker(platform::SimThreadMode::Normal, &simulation);
        native::g_shownCity.Publish();
        platform::CityLockData().beforeHook = [] { g_takes += platform::OnMainThread(); };
        g_ticksNS += 361ull * 1'000'000'000;   // six minutes without input: the announcement and the collection are due
        {
            WithoutCity scrolling;
            CHECK(app->IdleWorkDue());
            app->OnIdle(0);
            for (int i = 0; i < 2000 && !platform::ToolEventQueue().Empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(g_takes == 0);
        }
        CHECK(server.announcedOn != std::thread::id{} && server.announcedOn != std::this_thread::get_id());
        CHECK(!cache->HasCachedResource(unused));
        platform::ToolReplyQueue().Run();
        const auto save = [](double now) {   // one frame; what it asks for has run after it, unless the thread is parked
            {
                WithoutCity scrolling;
                native::TickAutoSave(now, false, [] { g_pictures += platform::OwnsCityLock(); });
                CHECK(!platform::OwnsCityLock());
            }
            if (platform::CityLockData().parkDepth == 0) CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
        };
        const auto call = [](std::function<void()> work) {   // a panel's, that the thread has not come to yet
            const WithoutCity scrolling;
            platform::CityCall(std::move(work));
        };
        // A due save comes behind earlier input: held for the city (a click on a panel, which is in the file then), or a tool's dialog that waits
        // for its answer.
        native::g_inputHeld = true;
        save(1000);
        save(2000);
        CHECK(city->saves == 0);   // due
        native::g_inputHeld = false;
        g_asks = true;
        save(2001);
        save(2002);
        CHECK(city->saves == 0 && platform::CityLockData().asking);
        platform::CityLockData().asking = false;
        ++platform::CityLockData().parkDepth;   // the thread takes nothing
        call([&] { city->funding = 7; });       // the click has been handled
        save(2003);
        CHECK(city->saves == 0);
        --platform::CityLockData().parkDepth;
        save(2004);
        CHECK(city->saves == 1 && city->saved == 7);
        save(2005);
        call([] { native::g_simulator->Pause(); });   // a pause that comes before it: it stays due, and the game is saved when it goes on
        save(3005);
        save(3006);
        CHECK(city->saves == 1 && native::g_simulator->IsAnyPaused());
        native::g_simulator->Resume();
        save(3007);
        CHECK(city->saves == 2);
        save(3008);
        ++platform::CityLockData().parkDepth;
        call([&] { city->funding = 8; });
        native::AutoSaveNow(true);
        platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::KeyDown, .call = [] {}});   // a key that waits comes before the save, not inside it
        save(3009);
        CHECK(city->saves == 2 && native::AutoSaveNowWaits() && platform::ToolEventQueue().Unfinished());
        simulation.HandleToolEvents();
        save(3009);
        CHECK(city->saves == 3 && city->saved == 8);
        --platform::CityLockData().parkDepth;
        {   // the announcement as the game's own server delivers it: the application hears it on the city's owner, not in the next frame
            auto* messages = new cGZMessageServer2();
            messages->AddRef();
            messages->HoldForWindows([](cIGZMessageTarget2* target) { return dynamic_cast<platform::MainSide*>(target) != nullptr; });
            messages->AddNotification(app, 0xba44eb51);
            SL::spMS2 = messages;
            CHECK(cache->CacheResource(unused, *new Unused));
            std::atomic<int> released{0};   // port: the pass over the textures is asked for there too, with the city
            app->StartupHooks().releaseUnusedTextures = [&] { released += platform::OwnsCityLock() && !platform::OnMainThread() ? 1 : 100; };
            simulation.messages = messages;
            g_ticksNS += 35ull * 1'000'000'000;   // the announcement is due again, the collection is not
            {
                WithoutCity scrolling;
                app->OnIdle(0);
            }
            CHECK(LetTheOwner([&] { return platform::ToolEventQueue().Empty(); }));
            const int from = simulation.ticks;
            CHECK(LetTheOwner([&] { return simulation.ticks >= from + 2; }));
            CHECK(!cache->HasCachedResource(unused));
            CHECK(released == 1);
            app->StartupHooks().releaseUnusedTextures = nullptr;
            simulation.messages = nullptr;
            SL::spMS2 = &server;
            messages->RemoveNotification(app, 0xba44eb51);
            messages->Release();
            platform::ToolReplyQueue().Run();
        }
        platform::CityLockData().beforeHook = nullptr;
        platform::CityShutdownRelease();
        platform::PerfLogWrite();
        std::ifstream notes(log);
        int saves = 0;
        for (std::string line; std::getline(notes, line);) saves += line.find("excl=save") != std::string::npos;
        CHECK(g_pictures == 1);   // drawn at the end of the main thread's own save, while the city is still held
        CHECK(saves == 1);
        delete native::g_simulator;
        native::g_simulator = nullptr;
        SL::spRM = nullptr;
        resources->Release();
        cache->Release();
        g_app = nullptr;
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

    // "yes" at the quit prompt: this city has no save path, so there is nothing to save it to and the quit goes on (a
    // 1024-cell city is saved like any other; nothing is refused for its size)
    g_events.clear();
    modalAnswer = static_cast<int>(0x8a921f5b);
    second->saveDisabled = false;
    CHECK(app->RequestQuit(true, false) && app->GetCity() == second);
    CHECK(!g_events.empty() && g_events.back().type == 0x29a89b05);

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
    CHECK(quits == 1 && app->GetCity() == nullptr && platform::NoCity());
    CHECK(!app->Quit());

    // port (load validation): a record that cannot belong to a city of the save's size sets CityLoadRefused while the class
    // objects load (CellKey.h); the load is refused before the application record is read and the city brought up. The next load
    // starts clear. The record here is a real cSC4City's, 512 x 512 cells, read by the real cSC4City::Read as
    // cSC4COMSerializer::LoadClassObjects reads it (what Read answers is ignored there): in a save of version 0x44, which names a
    // 1024-cell city's tables, it leaves no city; in one of version 0x43 the load goes on to
    // the application record.
    {
        const char* file = "sc4_appcity_test_load.sc4";
        const cGZPersistResourceKey cityKey{sc4::kCityClassId, 0x1234, 0};
        CityHost cityHost;
        {   // a city file holding the city's record
            auto* written = new sc4::cSC4DBSegment();
            written->AddRef();
            CHECK(written->Init() && written->SetPath(cRZString(file)) && written->Open(false, true));
            auto* record = new sc4::cSC4City(&cityHost);
            record->AddRef();
            CHECK(record->SetSize(8192.0f, 8192.0f) && record->CellCountX() == 512);
            sc4::cISC4DBSegmentOStream* out = nullptr;
            CHECK(written->OpenOStream(cityKey, &out, true) && record->Write(*out) && written->CloseOStream(out));
            if (out) out->Release();
            record->Release();
            CHECK(written->Close());
            written->Shutdown();
            written->Release();
        }
        int appRecords = 0;
        std::uint32_t version = 0x44;
        bool cityRead = true;
        hooks.createCitySegment = []() -> cIGZPersistDBSegment* { auto* s = new sc4::cSC4DBSegment(); s->AddRef(); return s->AsIGZPersistDBSegment(); };
        hooks.readLoadSaveVersion = [&](cIGZPersistDBSegment*) { return version; };
        hooks.loadClassObjects = [&](cIGZPersistDBSegment* segment, std::uint32_t) {
            sc4::cISC4DBSegment* isc4 = nullptr;
            sc4::cISC4DBSegmentIStream* in = nullptr;
            if (!segment->QueryInterface(sc4::kGZIID_cISC4DBSegment, reinterpret_cast<void**>(&isc4)) || !isc4) return false;
            const bool opened = isc4->OpenIStream(cityKey, &in);
            if (opened) {
                auto* record = new sc4::cSC4City(&cityHost);
                record->AddRef();
                cityRead = record->Read(*in);
                record->Release();
                isc4->CloseIStream(in);
                in->Release();
            }
            isc4->Release();
            return opened;
        };
        hooks.readAppRecord = [&](cIGZPersistDBSegment*, std::uint32_t, const std::function<bool(cIGZIStream&)>&) { ++appRecords; return false; };
        sc4::SetCellsForSaveVersion(0x41);
        const std::size_t screensBefore = screens.size();
        CHECK(!app->LoadCity(cRZString(file), &holder) && !cityRead && appRecords == 0 && sc4::CityLoadRefused() && app->GetCity() == nullptr);
        CHECK(sc4::WideCells() && sc4::CityTableSide() == 1024);
        CHECK(screens.size() == screensBefore);   // the region screen stays
        version = 0x43;   // (the application record's stand-in makes no city, so this load ends there: it was reached)
        CHECK(!app->LoadCity(cRZString(file), &holder) && cityRead && appRecords == 1 && !sc4::CityLoadRefused() && sc4::CityTableSide() == 512);
        // a packed save that is damaged (here it has no class table) leaves no city, says why, and its file stays as it was
        const auto stand = std::exchange(hooks.loadClassObjects, nullptr);
        const auto bytes = [&] { std::ifstream in(file, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
        const std::string untouched = bytes();
        version = 0x46;
        CHECK(!app->LoadCity(cRZString(file), &holder) && appRecords == 1 && !sc4::CityLoadFault().empty() && app->GetCity() == nullptr && bytes() == untouched);
        CHECK(sc4::WideCells() && sc4::CityTableSide() == 512);
        hooks.loadClassObjects = stand;
        version = 0x43;
        CHECK(platform::NoCity());   // no load brought a city
        // a load that succeeds brings one (its stand-in for the application record makes it as a new city does, which says so too:
        // taken back here, so that it is the load that says it), and closing it takes it away
        hooks.readAppRecord = [&](cIGZPersistDBSegment*, std::uint32_t, const std::function<bool(cIGZIStream&)>&) {
            const bool made = app->RequestNewCity(&holder);
            platform::SetCityUp(false);
            return made;
        };
        CHECK(app->LoadCity(cRZString(file), &holder) && !platform::NoCity());
        app->CityHooks().cityLeaves = [] { g_events.push_back({"leaves", 0}); };
        g_events.clear();
        server.waits = 1;
        app->CloseCity();
        app->CityHooks().cityLeaves = nullptr;
        CHECK(platform::NoCity());
        CHECK(g_events.size() > 1 && g_events[0].how == "leaves" && g_events[1].how == "tick");   // before what waits is handed on
        sc4::SetCellsForSaveVersion(0x41);
        CHECK(!sc4::WideCells() && sc4::CityTableSide() == 256);
        std::remove(file);
    }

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

    {   // port (simthread): both threads send the application messages, and each send counts it
        const std::uint32_t count = app->RefCount();
        const auto send = [&] { for (int i = 0; i < 200000; ++i) app->AddRef(), app->Release(); };
        app->AddRef();
        std::thread other(send);
        send();
        other.join();
        CHECK(app->Release() == count);
    }

    // port (mod "simthread"): a change that a panel made while the simulation thread had the city, and that still waits
    {
        SimHooks sim;
        platform::CityLockData().quit = false;   // the first thread's end
        platform::CityLockData().parkDepth = 0;
        platform::CityStartWorker(platform::SimThreadMode::Normal, &sim);
        platform::CityToken panel;
        int funding = 0;               // the city's
        std::vector<int> written;      // ... as each save wrote it
        const char* file = "sc4_appcity_test_save.sc4";
        hooks.createSavePathForCity = [&](const cRZString&, std::uint32_t, cRZString& out) { out.AssignFromCString(file); };
        hooks.writeLoadSaveVersion = [&](cIGZPersistDBSegment*) { written.push_back(funding); return true; };
        bool writes = true;            // ... and whether that succeeds
        hooks.writeRegionalCity = [&](cIGZPersistDBSegment*, cISC4RegionalCity*) { return writes; };
        const auto change = [&](int to) {
            ++platform::CityLockData().parkDepth;   // the thread takes nothing yet
            {
                const WithoutCity window;
                platform::CityCall(panel, [&funding, to] { return funding = to; }, [](int) {});
            }
            --platform::CityLockData().parkDepth;
            CHECK(funding != to);
        };
        const auto newCity = [&] {
            CHECK(app->RequestNewCity(&holder) && app->GetCity() == city);
            city->path = file;
        };
        newCity();
        change(1);   // Save
        app->RequestSaveCity(false, false);
        CHECK(written.size() == 1 && written.back() == 1);
        change(2);   // Save and Exit
        CHECK(app->RequestQuit(false, true));
        CHECK(written.size() == 2 && written.back() == 2);
        {   // port: a save that fails ends "save and quit" and "save and leave", and the city stays; after a good one they go on
            const auto quitPosted = [] { return std::any_of(g_events.begin(), g_events.end(), [](const Event& e) { return e.how == "target"; }); };
            modalAnswer = static_cast<int>(0x8a921f5b);   // yes, save
            writes = false;
            g_events.clear();
            CHECK(!app->RequestQuit(true, false) && !quitPosted());
            CHECK(!app->RequestGoToRegionView(true) && app->GetCity() == city && city->shutdowns == 0);
            writes = true;
            CHECK(app->RequestQuit(true, false) && quitPosted());
            CHECK(app->RequestGoToRegionView(true) && app->GetCity() == nullptr);
            newCity();
            written.resize(2);   // (the saves of this block)
        }
        // a save that an event being handled asks for: the change that waits is in it, the click before the change is not made inside it
        ++platform::CityLockData().parkDepth;
        {
            const WithoutCity window;
            platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = [&] {
                app->RequestSaveCity(false, false);
                CHECK(sim.clicks == 0);
            }});
            platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::DownL});
            platform::CityCall(panel, [&funding] { return funding = 3; }, [](int) {});
        }
        --platform::CityLockData().parkDepth;
        sim.HandleToolEvents();
        CHECK(written.size() == 3 && written.back() == 3 && sim.clicks == 1);
        {   // an advice link among them: what it does to the city is in the file, its dialog and its window come in the next frame
            auto* messages = new cGZMessageServer2();
            messages->AddRef();
            messages->HoldForWindows([](cIGZMessageTarget2*) { return false; });
            SL::spMS2 = messages;
            std::string opened;
            const auto link = [&] {
                funding = 4;
                platform::AskPlayer([&] { return opened += 'd', 5; }, [&](int answer) { funding = answer; });
                CHECK(platform::AskPlayer([&] { return opened += 'q', true; }) == false);
                platform::ToolReplyQueue().Make([&] { opened += 'w'; }, true);   // cSC4View3DWin::HearLink
            };
            ++platform::CityLockData().parkDepth;
            {
                const WithoutCity window;
                platform::CityCall(link);
            }
            app->RequestSaveCity(false, false);
            CHECK(written.size() == 4 && written.back() == 4 && opened.empty() && platform::CityLockData().asking);
            platform::ToolEventQueue().ShowAsked();
            platform::ToolReplyQueue().Run();
            sim.HandleToolEvents();
            CHECK(opened == "dqw" && funding == 5 && !platform::CityLockData().asking);
            --platform::CityLockData().parkDepth;
            funding = 3;
            SL::spMS2 = &server;
            messages->Release();
        }
        CityAdvice advice;
        cRZAutoRefCount<sc4::cISC4Advice> shown = sc4::cShownAdvice::Of(&advice);
        change(4);   // to the region without saving: dropped, and the thread finds nothing to do on the city that went
        ++platform::CityLockData().parkDepth;
        {
            const WithoutCity window;
            shown = nullptr;   // the window's copy goes: its advice is let go by a call that waits, and that call is dropped too
        }
        --platform::CityLockData().parkDepth;
        CHECK(advice.held == 1);
        CHECK(app->RequestGoToRegionView(false) && app->GetCity() == nullptr && platform::ToolEventQueue().Empty());
        {
            const WithoutCity window;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(funding == 3 && advice.held == 0);
        newCity();
        ++platform::CityLockData().parkDepth;   // the thread takes nothing more
        g_app = app;
        native::SavePlayersCity(false, false);
        change(5);   // the window is closed: the thread is joined first, then the app closes the city (game_main_linux.cpp)
        CHECK(native::PlayersSaveWaits());
        platform::CityShutdownRelease();
        --platform::CityLockData().parkDepth;
        hooks.writeLoadSaveVersion = [&](cIGZPersistDBSegment*) {   // ... and what comes behind that save is dropped
            written.push_back(funding);
            platform::BehindStep([&funding] { funding = 6; });
            return true;
        };
        CHECK(app->CloseCity() && written.back() == 5 && funding == 5 && platform::ToolEventQueue().Empty() && !native::PlayersSaveWaits());
        g_app = nullptr;
        std::remove(file);
    }

    {   // port (simthread): the region's pictures in an auto save
        const std::filesystem::path region = work / "Regions" / "R", autosaves = work / "Autosaves" / "R";
        std::filesystem::create_directories(region);
        const std::string own = (region / "City - A.sc4").string();
        PictureHost host;
        SaveTarget target;
        ToolInHand tool;   // the auto saves come while it hovers: the file is as the player's own, which is made without a mark
        g_tool = &tool;
        auto* messages = new cGZMessageServer2();
        messages->AddRef();
        messages->AddNotification(&target, 0x26c63343);
        SL::spMS2 = messages;
        g_app = app;
        native::g_simulator = new sc4::cSC4Simulator();
        const auto createCity = hooks.createCity;
        hooks.createCity = [&]() -> cISC4City* { target.city = new sc4::cSC4City(&host); target.city->AddRef(); return target.city; };
        std::string named = own;   // the file for the city's name
        hooks.createSavePathForCity = [&](const cRZString&, std::uint32_t, cRZString& out) { out.AssignFromCString(named.c_str()); };
        hooks.writeLoadSaveVersion = nullptr;
        hooks.writeRegionalCity = [](cIGZPersistDBSegment*, cISC4RegionalCity*) { return true; };
        CHECK(app->RequestNewCity(&holder) && app->GetCity() == target.city);
        target.city->SetCitySaveFilePath(cRZString(own.c_str()));
        double now = 1e6;
        platform::PerfLogWrite();
        const auto notes = [&, from = std::filesystem::file_size(log)](const char* text) {   // lines of the perf log, from here on
            platform::PerfLogWrite();
            std::ifstream in(log);
            in.seekg(static_cast<std::streamoff>(from));
            int count = 0;
            for (std::string line; std::getline(in, line);) count += line.find(text) != std::string::npos;
            return count;
        };
        const auto packed = [&] {   // no save is being packed
            for (int i = 0; i < 5000 && notes("city: save: the city went on") != notes("city: save: the file "); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        const auto tick = [&](double ms = 1000) {   // one frame; an auto save that it asks for is written after it, unless the thread is parked. 1: none is due
            packed();
            {
                const WithoutCity frame;
                native::TickAutoSave(now += ms, false);
            }
            if (platform::CityLockData().parkDepth == 0) CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
            packed();
        };
        const auto files = [&] {
            std::vector<std::string> out;
            if (std::filesystem::is_directory(autosaves))
                for (const auto& entry : std::filesystem::directory_iterator(autosaves)) out.push_back(entry.path().string());
            return out;
        };
        const auto newest = [&] {   // the one file there is: its records
            const std::vector<std::string> all = files();
            CHECK(all.size() == 1);
            return all.empty() ? Records() : RecordsOf(host, all.back());
        };
        const std::vector<std::uint8_t> unmarked = tool.Record();
        const auto autoSave = [&] {   // one that is due
            std::filesystem::remove_all(autosaves);
            tool.Hover();
            CHECK(tool.Record() != unmarked);
            tick();
            tick(1);
            return newest();
        };
        const char* const bySim = "autosave: written by the simulation thread";
        const char* const byMain = "autosave: written by the main thread";
        const int before = notes(byMain);
        const std::array<std::uint32_t, 3> picture{0x8a2482b9, 0x4a2482bb, 0};
        const Records fresh = autoSave();
        CHECK(fresh.at(picture)[0] == 1 && fresh.at(kUnderTool) == unmarked);   // the mod off: the city is drawn, each time, also one that has no file yet
        bool ownWritten = true;   // the records of our own
        hooks.writeOwnRecords = [&](cIGZPersistDBSegment*) { return ownWritten; };
        CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 2);
        const Records full = RecordsOf(host, own);
        {   // what of the city cannot be written fails the save: the file stays as it was, and the save is reported as over (the model maker waits for that)
            SaveOver over;
            messages->AddNotification(&over, 0x26c63345);
            bool versionWritten = true, cityWritten = true;
            const auto regionalCity = hooks.writeRegionalCity;
            hooks.writeLoadSaveVersion = [&](cIGZPersistDBSegment*) { return versionWritten; };
            hooks.writeRegionalCity = [&](cIGZPersistDBSegment*, cISC4RegionalCity*) { return cityWritten; };
            const auto failed = [&] {
                const int heard = over.count;
                return !app->SaveCity(cRZString(own.c_str()), false) && over.count == heard + 1 && RecordsOf(host, own) == full;
            };
            ownWritten = false;
            CHECK(failed());
            ownWritten = true, versionWritten = false;
            CHECK(failed());
            versionWritten = true, cityWritten = false;
            CHECK(failed());
            messages->RemoveNotification(&over, 0x26c63345);
            hooks.writeRegionalCity = regionalCity;
            hooks.writeLoadSaveVersion = nullptr;
        }
        host.drawn = 2;
        hooks.writeOwnRecords = nullptr;
        {   // a packed save that fills the disk leaves the file as it was
            const auto bytes = [&] { std::ifstream in(own, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
            const std::string untouched = bytes();
            hooks.writeLoadSaveVersion = [](cIGZPersistDBSegment* segment) { static_cast<sc4::cSC4DBSegment*>(segment)->PackLists(true); return true; };
            rlimit was{};
            CHECK(getrlimit(RLIMIT_FSIZE, &was) == 0);
            const rlimit low{untouched.size() / 2, was.rlim_max};
            const auto handler = std::signal(SIGXFSZ, SIG_IGN);
            CHECK(setrlimit(RLIMIT_FSIZE, &low) == 0);
            const bool saved = app->SaveCity(cRZString(own.c_str()), false);
            CHECK(setrlimit(RLIMIT_FSIZE, &was) == 0);
            std::signal(SIGXFSZ, handler);
            CHECK(!saved && bytes() == untouched);
            hooks.writeLoadSaveVersion = nullptr;
            host.drawn = 2;
        }
        CHECK(full.count(picture) == 1 && full.at(kUnderTool) == unmarked && autoSave().at(picture) != full.at(picture) && host.drawn == 3);
        SimHooks sim;
        platform::CityLockData().quit = false;
        platform::CityLockData().parkDepth = 0;
        platform::CityStartWorker(platform::SimThreadMode::Normal, &sim);
        native::g_shownCity.Publish();
        const std::thread::id mainThread = std::this_thread::get_id();
        named = (region / "City - B.sc4").string();   // renamed since: its own file has the pictures all the same
        const int taken = notes("excl=save");
        const Records reused = autoSave();
        CHECK(host.drawn == 3 && reused == full);   // record by record; the pictures, all eight, are the last full save's
        const auto pictures = [](const Records& records) { return std::count_if(records.begin(), records.end(), [](const auto& r) { return r.first[1] == 0x4a2482bb; }); };
        CHECK(pictures(reused) == 8);
        CHECK(target.writtenOn != mainThread && notes(bySim) == 1 && notes(byMain) == before + 2 && notes("excl=save") == taken);   // by the simulation thread, which took nothing by name
        cRZString after;
        target.city->GetCitySaveFilePath(after);
        CHECK(after.ToChar() == own && RecordsOf(host, own) == full);
        named = own;
        {   // the picture goes on while it is written: the city's own file stays open for the main thread, a click made meanwhile is not lost, the
            // windows' animation goes on, and no second one is asked for
            std::atomic<int> flushed{0}, stopped{0};
            sc4::GetGamePauseServices().flushInput = [&] { ++flushed; };
            sc4::GetGamePauseServices().animation = [&](bool) { ++stopped; };
            std::atomic<bool> inside{false}, goOn{false};
            target.during = [&] {
                inside = true;
                for (int i = 0; i < 5000 && !goOn; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                g_ticksNS += 1100ull * 1'000'000;   // a long save: the main thread's way would drop the input
            };
            std::filesystem::remove_all(autosaves);
            sim.clicks = 0;
            {
                const WithoutCity frames;
                native::TickAutoSave(now += 1000, false);
                for (int i = 0; i < 5000 && !inside; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(inside && !platform::OwnsCityLock() && app->CityFileHasPictures());
                platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::DownL});
                native::TickAutoSave(now += 1000, false);
                const int calls = sim.calls;
                goOn = true;
                bool open = true;
                for (const double end = platform::PerfNowMs() + 10000; sim.calls == calls && platform::PerfNowMs() < end;) open = app->CityFileHasPictures() && open;
                CHECK(open && sim.calls == calls + 1);
            }
            tick(1);
            CHECK(sim.clicks == 1 && flushed == 0 && stopped == 0 && app->CityFileHasPictures());
            CHECK(newest() == full && notes(bySim) == 2);
            sc4::GetGamePauseServices().flushInput = nullptr;
            sc4::GetGamePauseServices().animation = nullptr;
        }
        {   // the call looks again: a pause, a tool's dialog, or a drag, that came before it. It stays due.
            std::filesystem::remove_all(autosaves);
            native::g_simulator->Pause();
            tick();
            CHECK(files().empty());
            native::g_simulator->Resume();
            g_asks = true;
            tick(1);
            CHECK(files().empty() && platform::CityLockData().asking);
            platform::CityLockData().asking = false;
            platform::ToolEventQueue().SetCaptured(true);   // or a drag, begun by a click made before the call: what it shows is in the city
            tick(1);
            tick(1);
            CHECK(files().empty());
            platform::ToolEventQueue().SetCaptured(false);
            tick(1);
            tick(1);
            CHECK(newest() == full && notes(bySim) == 3);
        }
        {   // the script word autosavenow, in a paused city: the files of both ways are the same, record by record
            native::g_simulator->Pause();
            const auto nowBy = [&](bool onMain) {
                std::filesystem::remove_all(autosaves);
                tool.Hover();
                native::AutoSaveNow(onMain);
                tick(1);
                tick(1);
                CHECK(!native::AutoSaveNowWaits() && (target.writtenOn == mainThread) == onMain);
                return newest();
            };
            const Records beside = nowBy(false);
            CHECK(beside == nowBy(true) && beside == full && host.drawn == 3 && notes(bySim) == 4 && notes(byMain) == before + 3);
            native::g_simulator->Resume();
        }
        {   // the player's save, while one waits: it is not made inside that, and not lost. Nor where that save's own calls hand the events on
            std::filesystem::remove_all(autosaves);
            ++platform::CityLockData().parkDepth;
            tick();
            CHECK(app->SaveCity(cRZString(own.c_str()), true) && files().empty() && !platform::ToolEventQueue().Empty());
            target.during = [&] { sim.HandleToolEvents(); };
            CHECK(app->SaveCity(cRZString(own.c_str()), false) && files().empty() && platform::ToolEventQueue().Empty() && host.drawn == 4);
            --platform::CityLockData().parkDepth;
            tick(1);
            tick(1);
            CHECK(newest() == RecordsOf(host, own) && notes(bySim) == 5);
        }
        {   // one that fails is told once, by the main thread, and not over a drag
            std::filesystem::remove_all(autosaves);
            std::ofstream(autosaves.string()) << "in the way of the folder";
            tick();
            platform::ToolEventQueue().dialogWaits = true;
            const int calls = sim.calls;
            tick();
            CHECK(g_dialogs == 0 && sim.calls == calls);   // nor is another asked for meanwhile
            platform::ToolEventQueue().dialogWaits = false;
            tick(1);
            CHECK(g_dialogs == 1);
            tick();
            tick(1);
            CHECK(g_dialogs == 1 && notes(bySim) == 7);
            std::filesystem::remove_all(autosaves);
        }
        CHECK(app->SaveCity(cRZString(own.c_str()), true) && pictures(RecordsOf(host, own)) == 4 && host.drawn == 4);   // the original's alternate save: as ever
        const auto leave = [&] {
            const platform::CityExclusive whole("leave");
            CHECK(app->CloseCity() && platform::ToolEventQueue().Empty());
        };
        {   // the city is left while one waits: the main thread writes it, once
            ++platform::CityLockData().parkDepth;
            tick();
            CHECK(files().empty());
            leave();
            --platform::CityLockData().parkDepth;
            tick(1);
            CHECK(pictures(newest()) == 4 && target.writtenOn == mainThread && notes(bySim) == 7 && notes(byMain) == before + 4);
        }
        const auto next = [&] {   // a new city, which has no file yet
            std::filesystem::remove_all(autosaves);
            std::filesystem::remove(own);
            CHECK(app->RequestNewCity(&holder) && app->GetCity() == target.city);
            target.city->SetCitySaveFilePath(cRZString(own.c_str()));
            native::g_shownCity.Publish();
            tick(1);
        };
        const auto stock = [&](const Records& records) { return pictures(records) == 4 && records.at(picture)[0] == 0; };
        next();   // no pictures to take: the simulation thread writes the stock one, and nothing is drawn
        CHECK(stock(autoSave()) && host.drawn == 4 && target.writtenOn != mainThread && notes(bySim) == 8 && notes(byMain) == before + 4);
        CHECK(!std::filesystem::exists(own) && !app->CityFileHasPictures());
        std::filesystem::remove_all(autosaves);
        ++platform::CityLockData().parkDepth;   // ... nor by the main thread, when the city is left while one waits
        tick();
        leave();
        --platform::CityLockData().parkDepth;
        CHECK(stock(newest()) && host.drawn == 4 && target.writtenOn == mainThread && notes(byMain) == before + 5);
        next();
        jobs::JobSystem helpers(2);   // these two are packed, by helpers
        jobs::SetParallelPool(&helpers);
        hooks.writeLoadSaveVersion = [](cIGZPersistDBSegment* segment) { static_cast<sc4::cSC4DBSegment*>(segment)->PackLists(true); return true; };
        {   // the player's first save, asked for behind such a one, is drawn as ever
            std::atomic<bool> inside{false};
            target.during = [&] {
                inside = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            };
            {
                const WithoutCity frames;
                native::TickAutoSave(now += 1000, false);
                for (int i = 0; i < 5000 && !inside; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(inside && app->RequestSaveCity(false, false));
            }
            tick(1);
            CHECK(stock(newest()) && notes(bySim) == 9 && host.drawn == 5 && RecordsOf(host, own).at(picture)[0] == 5 && app->CityFileHasPictures());
        }
        {   // ... and is left while one is being written: that is waited for, and there is no other
            std::filesystem::remove_all(autosaves);
            std::atomic<bool> inside{false};
            target.during = [&] {
                inside = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            };
            {
                const WithoutCity frames;
                native::TickAutoSave(now += 1000, false);
                for (int i = 0; i < 5000 && !inside; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                leave();
            }
            CHECK(newest() == RecordsOf(host, own) && notes(bySim) == 10 && notes(byMain) == before + 5);
            jobs::SetParallelPool(nullptr);
            hooks.writeLoadSaveVersion = nullptr;
            platform::PerfLogWrite();
            std::ifstream in(log);
            double took = 0, waited = 0;
            for (std::string line; std::getline(in, line);)
                if (const std::size_t at = line.find(bySim); at != std::string::npos) std::sscanf(line.c_str() + at + std::strlen(bySim), " in %lf ms, the main thread waited %lf", &took, &waited);
            CHECK(took >= 50 && waited > 20 && waited <= took + 20);   // ... which is what the perf log says
        }
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 6);
        {   // ... or has failed, and the city is left before anyone was told
            std::ofstream(autosaves.string()) << "in the way of the folder";
            tick();
            CHECK(g_dialogs == 1);
            leave();
            CHECK(g_dialogs == 2 && notes(bySim) == 11);
        }
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 7);

        // the player's own save (app/NativeCitySave.h)
        std::vector<std::string> told;
        const auto loadText = hooks.loadText;
        const auto notify = hooks.notify;
        hooks.loadText = [](std::uint32_t, std::uint32_t instance) { return instance == 0x2a56ce36 ? "saved" : instance == 0x4a56ce71 ? "failed" : "?"; };
        hooks.notify = [&](const std::string&, const std::string& text) {
            CHECK(platform::OnMainThread());
            told.push_back(text);
        };
        const std::string aside = own + ".new";
        const auto frame = [&] {   // one of the game's; what it asks for has been done after it, unless the thread is parked
            packed();
            {
                const WithoutCity free;
                native::TickPlayersSave();
            }
            if (platform::CityLockData().parkDepth == 0) CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
            packed();
        };
        const auto rename = [&](const char* mayor) { target.city->SetMayorName(cRZString(mayor)); };
        const auto split = [](Records records) {   // the region's pictures, and all else
            Records drawn;
            for (auto r = records.begin(); r != records.end();) {
                if (r->first[1] == 0x4a2482bb) drawn.insert(*r), r = records.erase(r);
                else ++r;
            }
            return std::pair(drawn, records);
        };
        const auto writing = [&](const auto& meanwhile) {   // the simulation thread is in the middle of a save
            std::atomic<bool> inside{false}, goOn{false};
            target.during = [&] {
                inside = true;
                for (int i = 0; i < 5000 && !goOn; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            };
            const WithoutCity free;
            native::SavePlayersCity(true, false);
            for (int i = 0; i < 5000 && !inside; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(inside && !platform::OwnsCityLock());
            meanwhile();
            goOn = true;
        };
        const char* const beside = "city save: written by the simulation thread";
        {   // the simulation thread writes it while the picture goes on, and the old file is whole until the new one takes its place. One that is asked
            // for meanwhile is made once, behind it, and so is an auto save.
            const Records old = RecordsOf(host, own);
            const int saves = target.saves;
            rename("one");
            platform::BehindStep([] { CHECK(platform::OnSimThread() && native::SavesBeside()); });   // as the view asks for a key (cSC4View3DWin::HandOn)
            std::filesystem::remove_all(autosaves);
            writing([&] {
                native::SavePlayersCity(false, false);
                native::SavePlayersCity(true, false);
                native::TickPlayersSave();
                native::TickAutoSave(now += 1000, false);
                CHECK(app->CityFileHasPictures() && told.empty() && native::PlayersSaveWaits());
            });
            CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
            CHECK(target.writtenOn != mainThread && target.saves == saves + 2);
            platform::ToolEventQueue().dialogWaits = true;   // a drag
            frame();
            CHECK(told.empty() && RecordsOf(host, own) == old && std::filesystem::exists(aside));
            platform::ToolEventQueue().dialogWaits = false;
            frame();
            CHECK(told == std::vector<std::string>{"saved (City - A.sc4)"} && target.saves == saves + 3 && notes(beside) == 1);
            const Records first = RecordsOf(host, own);
            CHECK(split(first).first == split(old).first && split(first).second != split(old).second);
            frame();
            frame();
            CHECK(told.size() == 2 && target.saves == saves + 3 && notes(beside) == 2 && !native::PlayersSaveWaits() && native::PlayersSaveWorked());
            CHECK(!std::filesystem::exists(aside) && RecordsOf(host, own) == first && host.drawn == 7);
            tick(1);
            CHECK(split(newest()).second == split(first).second && notes(bySim) == 12);
            CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 8);   // as the main thread writes it: all is the same but the pictures
            CHECK(split(RecordsOf(host, own)).second == split(first).second && split(RecordsOf(host, own)).first != split(first).first);
        }
        {   // one that fails is told once, and the old file is whole
            told.clear();
            const Records old = RecordsOf(host, own);
            std::filesystem::create_directories(aside + "/in the way");
            rename("two");
            native::SavePlayersCity(false, false);
            frame();
            frame();
            frame();
            CHECK(told == std::vector<std::string>{"failed (City - A.sc4)"} && !native::PlayersSaveWorked() && RecordsOf(host, own) == old && app->CityFileHasPictures());
            std::filesystem::remove_all(aside);
        }
        {   // the city has another name since: the new file has it, and the old one goes
            const std::string other = (region / "City - B.sc4").string();
            told.clear();
            named = other;
            native::SavePlayersCity(true, false);
            frame();
            frame();
            CHECK(told == std::vector<std::string>{"saved (City - B.sc4)"} && !std::filesystem::exists(own) && app->CityFileHasPictures());
            CHECK(split(RecordsOf(host, other)).first.size() == 8);
            named = own;
            CHECK(app->SaveCity(cRZString(other.c_str()), false) && host.drawn == 9 && std::filesystem::exists(own));
        }
        {   // ... but never in the place of a file that came there meanwhile
            const std::string other = (region / "City - B.sc4").string();
            const Records old = RecordsOf(host, own);
            told.clear();
            named = other;
            native::SavePlayersCity(true, false);
            frame();
            std::ofstream(other) << "another city";
            frame();
            CHECK(told == std::vector<std::string>{"failed (City - A.sc4)"} && RecordsOf(host, own) == old && app->CityFileHasPictures());
            CHECK(std::filesystem::file_size(other) == 12 && !std::filesystem::exists(other + ".new"));
            std::filesystem::remove(other);
            named = own;
        }
        {   // one that is written already takes its place before the next one, which may fail, is begun by the main thread
            const Records old = RecordsOf(host, own);
            told.clear();
            rename("first");
            native::SavePlayersCity(true, false);
            frame();
            native::SavePlayersCity(false, false);
            Records then;
            target.during = [&] { then = RecordsOf(host, own); };
            CHECK(app->RequestSaveCity(false, false) && told.size() == 1 && !native::PlayersSaveWaits());
            CHECK(!then.empty() && split(then).second != split(old).second && split(then).second == split(RecordsOf(host, own)).second);
        }
        {   // ... and under the name that one gave the file: what comes to its old place meanwhile is not the city's
            const std::string other = (region / "City - B.sc4").string();
            named = other;
            native::SavePlayersCity(true, false);
            frame();
            target.during = [&] { std::ofstream(own) << "another city"; };
            CHECK(app->RequestSaveCity(false, false) && std::filesystem::exists(other));
            CHECK(std::filesystem::exists(own) && std::filesystem::file_size(own) == 12);
            std::filesystem::remove(own);
            named = own;
            CHECK(app->SaveCity(cRZString(other.c_str()), false) && std::filesystem::exists(own) && !std::filesystem::exists(other));
        }
        {   // what the city's file still holds since it was loaded is let go by the thread that writes, not when the file takes its place
            struct Loaded final : cIGZSerializable {
                bool QueryInterface(std::uint32_t, void**) override { return false; }
                std::uint32_t AddRef() override { return ++held; }
                std::uint32_t Release() override { return letGoOn = std::this_thread::get_id(), --held; }
                bool Write(cIGZOStream&) const override { return true; }
                bool Read(cIGZIStream&) override { return true; }
                std::uint32_t GetGZCLSID() const override { return 0x1234; }
                std::uint32_t held = 0;
                std::thread::id letGoOn;
            } loaded;
            auto* resources = new cGZPersistResourceManager();
            resources->AddRef();
            SL::spRM = resources;
            CHECK(app->SaveCity(cRZString(own.c_str()), false));   // it is mounted there
            cIGZPersistDBSegment* file = nullptr;
            CHECK(resources->FindDBSegment({picture[0], picture[1], picture[2]}, &file));
            cRZNullOStream nowhere;
            CHECK(static_cast<sc4::cSC4DBSegment*>(file)->GetCOMSerializer()->WriteGZSerializable(nowhere, &loaded) && loaded.held == 1);   // as a load registers it
            told.clear();
            native::SavePlayersCity(true, false);
            frame();
            CHECK(loaded.held == 0 && loaded.letGoOn == target.writtenOn && loaded.letGoOn != mainThread);
            CHECK(told.empty() && std::filesystem::exists(aside) && app->CityFileHasPictures());   // that file is still the city's, and is read
            frame();
            CHECK(told == std::vector<std::string>{"saved (City - A.sc4)"} && app->CityFileHasPictures());
            file->Release();
            // ... and by an auto save, which leaves the city's file mounted: the table of a loaded city is not kept until the player saves
            CHECK(app->SaveCity(cRZString(own.c_str()), false) && resources->FindDBSegment({picture[0], picture[1], picture[2]}, &file));
            CHECK(static_cast<sc4::cSC4DBSegment*>(file)->GetCOMSerializer()->WriteGZSerializable(nowhere, &loaded) && loaded.held == 1);
            const Records city = RecordsOf(host, own), first = autoSave();
            CHECK(loaded.held == 0 && loaded.letGoOn == target.writtenOn && loaded.letGoOn != mainThread);
            CHECK(static_cast<sc4::cSC4DBSegment*>(file)->GetCOMSerializer()->GetMode() == 0 && app->CityFileHasPictures());
            CHECK(autoSave() == first && RecordsOf(host, own) == city);   // the next one has the same records, and the city's file is as it was
            std::filesystem::remove_all(autosaves);
            file->Release();
            SL::spRM = nullptr;
            resources->Shutdown();
            resources->Release();
        }
        host.drawn = 10;
        {   // another save by the main thread stands for the one that waits
            told.clear();
            ++platform::CityLockData().parkDepth;
            native::SavePlayersCity(true, false);
            CHECK(app->RequestSaveCity(false, false) && told.size() == 1 && host.drawn == 11 && !native::PlayersSaveWaits());
            --platform::CityLockData().parkDepth;
            const int saves = target.saves;
            frame();
            CHECK(told.size() == 1 && target.saves == saves);
        }
        {   // the city is left while one is being written: that ends first and is told; then the pictures are drawn, as the city is now
            told.clear();
            rename("three");
            writing([&] {
                std::thread([] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }).join();
            });
            leave();
            const auto [drawn, rest] = split(RecordsOf(host, own));
            CHECK(told.size() == 1 && host.drawn == 12 && drawn.at(picture)[0] == 12 && drawn.size() == 8 && !std::filesystem::exists(aside));
            CHECK(RecordsOf(host, own).size() == full.size() && !native::PlayersSaveWaits());
        }
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 13);
        {   // ... or saved, changed and left without another save: only the pictures are new
            told.clear();
            native::SavePlayersCity(true, false);
            frame();
            frame();
            const Records saved = RecordsOf(host, own);
            rename("four");
            leave();
            CHECK(told.size() == 1 && host.drawn == 14 && split(RecordsOf(host, own)).second == split(saved).second && split(RecordsOf(host, own)).first != split(saved).first);
        }
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 15);
        {   // ... or left, or obliterated, before it began: the main thread writes it then. No picture is drawn twice
            told.clear();
            ++platform::CityLockData().parkDepth;
            native::SavePlayersCity(true, false);
            leave();
            --platform::CityLockData().parkDepth;
            CHECK(told.size() == 1 && host.drawn == 16 && target.writtenOn == mainThread);
            next();
            CHECK(app->SaveCity(cRZString(own.c_str()), false) && host.drawn == 17);
            ++platform::CityLockData().parkDepth;
            native::SavePlayersCity(true, false);
            CHECK(app->DoCityObliteration() && told.size() == 2 && !native::PlayersSaveWaits());
            --platform::CityLockData().parkDepth;
            leave();
        }
        {   // one that could not be made, for no save was allowed any more, is not the next city's: that one's own is written at once
            next();
            ++platform::CityLockData().parkDepth;
            native::SavePlayersCity(false, false);
            target.city->DisableSave();   // a disaster begins
            --platform::CityLockData().parkDepth;
            CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
            native::g_shownCity.Publish();
            frame();
            CHECK(!native::PlayersSaveWaits());
            leave();
            next();
            told.clear();
            const int saves = target.saves;
            native::SavePlayersCity(true, false);
            CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
            packed();
            frame();
            CHECK(told.size() == 1 && target.saves == saves + 1 && !native::PlayersSaveWaits());
            leave();
        }
        for (const bool alternate : {false, true}) {   // the first save of a new city, which has no file: the simulation thread's too, with the stock picture. It is drawn when the city goes
            next();
            told.clear();
            const int drawn = host.drawn, by = notes(beside);
            native::SavePlayersCity(true, alternate);
            frame();
            CHECK(target.writtenOn != mainThread && !std::filesystem::exists(own) && told.empty());
            frame();
            const Records first = RecordsOf(host, own);
            CHECK(told == std::vector<std::string>{"saved (City - A.sc4)"} && notes(beside) == by + 1 && stock(first) && host.drawn == drawn);
            leave();
            CHECK(host.drawn == drawn + 1 && split(RecordsOf(host, own)).first.size() == 8 && RecordsOf(host, own).at(picture)[0] == host.drawn);
            CHECK(split(RecordsOf(host, own)).second == split(first).second);
        }
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false));
        native::SavePlayersCity(false, false);
        frame();
        frame();
        CHECK(app->SaveCity(cRZString(own.c_str()), false));   // with new pictures: nothing is left to draw
        const int drawnBefore = host.drawn;
        leave();
        CHECK(host.drawn == drawnBefore);
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false));
        target.city->DisableSave();   // no save is allowed any more, which the figures do not say yet
        tick();
        CHECK(files().empty() && notes(bySim) == 14);
        {   // a due one waits for 1.5 s without a zoom, turn, click, drag or key, at most 30 s; scrolling does not delay it; leaving writes it
            leave();
            next();
            const SDL_Event wheel{.type = SDL_EVENT_MOUSE_WHEEL};
            int frames = 0;
            for (; files().empty() && frames < 100; ++frames) native::AutoSaveSawInput(wheel), tick();
            CHECK(frames >= 30 && frames <= 31);
            tick(1);
            std::filesystem::remove_all(autosaves);
            native::AutoSaveSawInput(wheel);
            tick();
            tick();
            tick(499);
            CHECK(files().empty());
            tick(1);
            CHECK(files().size() == 1);
            tick(1);
            std::filesystem::remove_all(autosaves);
            SDL_Event arrow{}, right{}, drag{};   // by keys, by the right button's drag, by the edge
            arrow.key = {.type = SDL_EVENT_KEY_DOWN, .key = SDLK_LEFT};
            right.button = {.type = SDL_EVENT_MOUSE_BUTTON_DOWN, .button = SDL_BUTTON_RIGHT};
            drag.motion = {.type = SDL_EVENT_MOUSE_MOTION, .state = SDL_BUTTON_RMASK};
            for (const SDL_Event& e : {arrow, right, drag, SDL_Event{.type = SDL_EVENT_MOUSE_MOTION}}) native::AutoSaveSawInput(e);
            tick();
            CHECK(files().size() == 1);
            tick(1);
            std::filesystem::remove_all(autosaves);
            const int written = notes(bySim) + notes(byMain);
            native::AutoSaveSawInput(wheel);
            tick();
            CHECK(files().empty());
            leave();
            tick(1);
            CHECK(files().size() == 1 && notes(bySim) + notes(byMain) == written + 1);
            next();
        }
        {   // the packing fails (its file is gone) with a full folder of auto saves: none of them goes, and it is told once. The next one is whole, and the old ones go
            std::filesystem::create_directories(autosaves);
            for (int day = 1; day <= 7; ++day) std::ofstream(autosaves / ("City - A 2026-01-0" + std::to_string(day) + " 00.00.00.sc4")) << "old";
            const int dialogs = g_dialogs, failed = notes("the file could not be written");
            target.during = [&] { std::filesystem::remove(target.temporary); };
            tick(1500);   // the wheel above is quiet
            CHECK(files().size() == 7 && notes("the file could not be written") == failed + 1);
            tick(1);
            tick(1);
            CHECK(files().size() == 7 && g_dialogs == dialogs + 1);
            tick();
            CHECK(files().size() == 5);
            tick(1);
            std::filesystem::remove_all(autosaves);
        }
        CHECK(app->SaveCity(cRZString(own.c_str()), false));
        {   // the main thread's copy, too, takes an older one's place in one step: it cannot be put beside it, and the older one stays
            const std::filesystem::path copy = std::filesystem::path(own).parent_path() / "copy.sc4", next = copy.string() + ".new";
            std::ofstream(copy) << "old";
            std::filesystem::create_directories(next / "full");
            std::function<bool()> rest;
            CHECK(!app->SaveCityCopy(cRZString(copy.string().c_str()), sc4::SavePictures::AllOfFile, rest) && !rest && std::filesystem::file_size(copy) == 3);
            std::filesystem::remove_all(next);
            CHECK(app->SaveCityCopy(cRZString(copy.string().c_str()), sc4::SavePictures::AllOfFile, rest) && !rest && std::filesystem::file_size(copy) > 3);
            std::filesystem::remove(copy);
            // its temporary name is free once it is renamed: a save that takes it then, in the same second, keeps its file
            std::thread other;
            std::atomic<bool> taken{false};
            target.during = [&] {
                other = std::thread([&, name = target.temporary] {
                    for (const double end = platform::PerfNowMs() + 10000; !taken && platform::PerfNowMs() < end;)
                        if (std::FILE* const file = std::fopen(name.c_str(), "wx")) std::fclose(file), taken = true;
                });
            };
            CHECK(app->SaveCityCopy(cRZString(copy.string().c_str()), sc4::SavePictures::AllOfFile, rest));
            other.join();
            CHECK(taken && std::filesystem::exists(target.temporary));
            std::filesystem::remove(target.temporary);
            std::filesystem::remove(copy);
        }
        jobs::SetParallelRunner(&PackSlowly);
        const auto packing = [&](int saves) {   // the player's save is asked for, and an auto save: both files are being packed, and the city goes on
            told.clear();
            g_packing = 0;
            g_together = saves;
            const WithoutCity free;
            native::SavePlayersCity(true, false);
            if (saves == 2) native::TickAutoSave(now += 1000, false);
            for (int i = 0; i < 5000 && g_packing < saves; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(g_packing == saves && told.empty() && !std::filesystem::exists(aside) && files().empty());
        };
        {   // another save of the player's comes while one is packed: that one is waited for and takes its place first
            const Records old = RecordsOf(host, own);
            rename("five");
            packing(1);
            rename("six");
            Records then;
            target.during = [&] { then = RecordsOf(host, own); };
            CHECK(app->RequestSaveCity(false, false) && told.size() == 1 && !std::filesystem::exists(aside) && !native::PlayersSaveWaits());
            CHECK(split(then).second != split(old).second && split(then).second != split(RecordsOf(host, own)).second);
        }
        {   // the city is left while its own file and an auto save are packed: both are whole, and written once
            rename("seven");
            const int went = notes("the city went on"), whole = notes("the file is whole");
            const Records old = RecordsOf(host, own);
            packing(2);
            rename("eight");
            leave();
            const Records saved = RecordsOf(host, own);
            CHECK(split(saved).second != split(old).second && split(newest()).second == split(saved).second && told.size() == 1 && !std::filesystem::exists(aside));
            CHECK(notes("the city went on") == went + 2 && notes("the file is whole") == whole + 2);
        }
        next();
        CHECK(app->SaveCity(cRZString(own.c_str()), false));
        {   // ... and the game is quit
            rename("nine");
            const Records old = RecordsOf(host, own);
            const int whole = notes("the file is whole");
            packing(1);
            platform::CityShutdownRelease();
            CHECK(app->CloseCity() && files().empty() && told.size() == 1 && notes("the file is whole") == whole + 1);
            CHECK(split(RecordsOf(host, own)).second != split(old).second && !std::filesystem::exists(aside));
        }
        jobs::SetParallelRunner(nullptr);
        {   // the mod off: at once, by the main thread, with new pictures; nothing is left for the city's end
            next();
            CHECK(app->SaveCity(cRZString(own.c_str()), false));
            told.clear();
            const int drawn = host.drawn, saves = target.saves, byMe = notes("city save: by");
            native::SavePlayersCity(true, false);
            CHECK(told.size() == 1 && host.drawn == drawn + 1 && target.saves == saves + 1 && !native::PlayersSaveWaits() && notes("city save: by") == byMe);
            CHECK(app->CloseCity() && host.drawn == drawn + 1);
        }
        {   // the pictures by the real function, a data view open: an ordinary save puts the player's view back, a city that closes does not; what is
            // counted, or outlives the city, is even both times
            next();
            PictureScene scene(target.city);
            sc4::cSC4CameraControl& camera = scene.render.camera;
            const float magnification = camera.GetCustomMagnification();
            const int zoom = camera.Zoom();
            host.scene = &scene;
            const auto putBack = [&] {   // the player's view is as it was, and drawn
                return camera.Zoom() == zoom && camera.Rotation() == 1 && camera.GetCustomMagnification() == magnification && scene.view.level == 3 &&
                       scene.view.filter == scene.dataView && scene.view.walks == 2 && scene.draws == 9 && scene.covers == 1 && scene.Even();
            };
            const auto again = [&] { scene.view.walks = scene.draws = scene.covers = 0, scene.loading = 1; };
            CHECK(app->SaveCity(cRZString(own.c_str()), false));
            CHECK(putBack() && scene.pumps > 0 && scene.begins == 2);   // asked for, and not to be had
            // The way they are drawn: each of the two versions once where the card has four samples to a pixel (and then the player's view); four times
            // where these cannot be read, and with the visual effects or without the mod, when nobody asks for them.
            const auto drawn = [&](int draws, int sampled, int begins) {
                again();
                scene.sampled = scene.begins = 0;
                return app->SaveCity(cRZString(own.c_str()), false) && scene.draws == draws && scene.sampled == sampled && scene.begins == begins && scene.Even();
            };
            scene.card = true;
            CHECK(drawn(3, 2, 2));
            scene.reads = false;
            CHECK(drawn(11, 2, 2));
            scene.reads = true;
            scene.badMask = true;   // the first mask's alpha cannot be cleared: that version in four, and both its pictures let go once
            CHECK(drawn(7, 2, 2) && scene.held.size() == 2);
            for (cIGZBuffer* picture : scene.held) CHECK(picture->Release() == 0);
            scene.badMask = false;
            gd::SetViewEffectSettings({.sharpen = true});
            CHECK(drawn(9, 0, 0));
            gd::SetViewEffectSettings({});
            platform::CityLockData().mode = platform::SimThreadMode::Off;
            CHECK(drawn(9, 0, 0));
            platform::CityLockData().mode = platform::SimThreadMode::Normal;
            scene.card = false;
            sc4::CityAside aside;
            std::function<bool()> rest;
            CHECK(app->WriteCityAside(sc4::SavePictures::AllOfFile, aside, rest) && (!rest || rest()) && app->PutCityInPlace(aside));
            again();
            // ... and the city's file cannot be put in place; what was posted meanwhile is still heard before the city is shut down
            struct Heard final : cIGZMessageTarget2 {
                bool QueryInterface(std::uint32_t, void**) override { return false; }
                std::uint32_t AddRef() override { return 1; }
                std::uint32_t Release() override { return 1; }
                bool DoMessage(cIGZMessage2* m) override { return types.push_back(m->GetType()), true; }
                std::vector<std::uint32_t> types;
            } heard;
            constexpr std::uint32_t kPosted = 0x0bad0001, kCityShutsDown = 0x26d31ec2;
            messages->AddNotification(&heard, kPosted);
            messages->AddNotification(&heard, kCityShutsDown);
            target.during = [&] {
                {   // a save into another segment, made inside the closing city's broadcast, puts the view back
                    auto* other = (new sc4::cSC4DBSegment())->AsIGZPersistDBSegment();
                    other->AddRef();
                    CHECK(other->Init() && other->SetPath(cRZString((work / "other.sc4").string().c_str())) && other->Open(true, true));
                    sc4::SC4WriteCityRegionViewThumbnail(other, scene);
                    CHECK(putBack());
                    again();
                    other->Close(), other->Shutdown(), other->Release();
                }
                std::filesystem::remove(own);
                std::filesystem::create_directories(std::filesystem::path(own) / "full");
                auto* posted = new cRZMessage2Standard();
                posted->AddRef();
                posted->SetType(kPosted);
                messages->MessagePost(posted, false);
                posted->Release();
            };
            CHECK(app->CloseCity() && !app->GetCity() && !sc4::RegionPicturesOfClosingCity::into);
            CHECK(std::filesystem::is_directory(own) && !std::filesystem::exists(own + ".new"));
            CHECK((heard.types == std::vector<std::uint32_t>{kPosted, kCityShutsDown}));
            CHECK(camera.Zoom() == 0 && camera.GetCustomMagnification() == 0.25f && scene.view.level == 1);
            CHECK(scene.view.filter == scene.dataView && scene.view.walks == 1 /* the pictures' own */ && scene.draws == 8 && scene.covers == 0);
            CHECK(scene.Even());
            CHECK(notes("region pictures: version 2: ") == 8 && notes("region pictures: what outlives the city put back") == 1);
            host.scene = nullptr;
            messages->RemoveNotification(&heard, kPosted);
            messages->RemoveNotification(&heard, kCityShutsDown);
            std::filesystem::remove_all(own);
        }
        hooks.loadText = loadText;
        hooks.notify = notify;
        hooks.playersSave = nullptr;
        hooks.createCity = createCity;
        hooks.cityCloses = nullptr;
        delete native::g_simulator;
        native::g_simulator = nullptr;
        g_app = nullptr;
        SL::spMS2 = &server;
        messages->RemoveNotification(&target, 0x26c63343);
        messages->Release();
    }

    // plug-in libraries and shutdown
    CHECK(!app->AddDynamicLibraryByPath(cRZString("/nonexistent/lib.so"), true));
    CHECK(![&] { cRZString dir("/nonexistent/"); return app->AddDynamicLibraryByName(cRZString("nothing"), &dir, false); }());
    CHECK(app->PreFrameWorkShutdown());
    CHECK(app->Shutdown());

    SL::spMS2 = nullptr;
    std::filesystem::remove_all(work);
    app->Release();
    for (City* c : madeCities) delete c;
    if (failures == 0) std::puts("sc4_appcity: all passed");
    return failures ? 1 : 0;
}
