// cGZFramework: service priority bands, start-up/shutdown order, tick/idle passes, hooks, streams, quirks.
#include <cstdio>
#include <string>
#include <vector>

#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeCheats.h"
#include "app/NativeKeyboard.h"
#include "gz/GZFramework.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "rz/cRZIStream.h"
#include "rz/cRZOStream.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static std::vector<std::string> gLog;

// The simulator host uses the real registry, with unrelated application services absent.
namespace { cGZFramework* simulatorFramework = nullptr; }
namespace native {
void InstallSimulatorStub();
void TickSimulatorServices(std::uint32_t tickNumber);
cGZFramework* BootFramework() { return simulatorFramework; }
cIGZCommandServer* GameCommandServer() { return nullptr; }
bool GameDebugMode() { return false; }
bool BuiltinModOn(const char*, int) { return false; }
bool NativeVehicleManagerIsDrivingMode() { return false; }
bool RegisterGameCheat(std::uint32_t, const char*) { return false; }
void UnregisterGameCheat(std::uint32_t) {}
void AddGameCheatListener(cIGZMessageTarget2*, std::uint32_t) {}
void RemoveGameCheatListener(cIGZMessageTarget2*, std::uint32_t) {}
sc4::cSC4City* HostCity() { return nullptr; }
}
namespace sc4 {
ISimulatorHost* testSimulatorHost = nullptr;
void SetSimulatorHost(ISimulatorHost* host) { testSimulatorHost = host; }
// The drive report and agent helpers in NativeSimulatorHost are outside this test.
bool cSC4Simulator::AddAgent(cIGZMessageTarget2*, int, const cIGZString&, std::uint32_t) { return false; }
bool cSC4Simulator::RemoveAgent(cIGZMessageTarget2*) { return false; }
float cSC4Simulator::GetAnimationTimeDilation() { return 0.0f; }
}
namespace SL {
cIGZMessageServer2* spMS2 = nullptr;
cIGZPersistResourceManager* spRM = nullptr;
}


namespace {
class TestService final : public cRZSystemService {
public:
    TestService(const char* name, std::uint32_t id, std::int32_t priority, bool initOk = true)
        : cRZSystemService(id, priority), name_(name), initOk_(initOk) {}
    bool Init() override { gLog.push_back(name_ + ".init"); return initOk_; }
    bool Shutdown() override { gLog.push_back(name_ + ".shutdown"); return true; }
    bool OnTick(std::uint32_t n) override { gLog.push_back(name_ + ".tick" + std::to_string(n)); if (onTick) onTick(); return true; }
    bool OnIdle(std::uint32_t n) override { gLog.push_back(name_ + ".idle" + std::to_string(n)); return true; }
    std::function<void()> onTick;
private:
    std::string name_;
    bool initOk_;
};

class TestApp final : public cGZApp {
public:
    TestApp(cGZFramework& f, bool initOk = true) : cGZApp("Test", f.AppView()), framework(f), initOk_(initOk) {}
    bool Init() override { gLog.push_back("app.init"); return initOk_; }
    bool Shutdown() override { gLog.push_back("app.shutdown"); return true; }
    bool PreFrameWorkInit() override { gLog.push_back("app.PreFrameWorkInit"); return true; }
    bool PostFrameWorkInit() override { gLog.push_back("app.PostFrameWorkInit"); return true; }
    bool PreFrameWorkShutdown() override { gLog.push_back("app.PreFrameWorkShutdown"); return true; }
    void AddApplicationServicesHere() override { gLog.push_back("app.AddApplicationServices"); AddApplicationService(this); for (auto* s : extra) framework.AddSystemService(s); }
    void AddCOMDirectorsHere() override { gLog.push_back("app.AddCOMDirectors"); }
    void AddDynamicLibrariesHere() override { gLog.push_back("app.AddDynamicLibraries"); }
    cGZFramework& framework;
    std::vector<cIGZSystemService*> extra;
private:
    bool initOk_;
};

struct TestDirector final : cRZCOMDllDirector { std::uint32_t GetDirectorID() const override { return 1; } };

class TestHooks final : public cIGZFrameWorkHooks {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool PreFrameWorkInit() override { gLog.push_back("hook.PreFrameWorkInit"); return true; }
    bool PreAppInit() override { gLog.push_back("hook.PreAppInit"); return true; }
    bool PostAppInit() override { gLog.push_back("hook.PostAppInit"); return true; }
    bool PreAppShutdown() override { gLog.push_back("hook.PreAppShutdown"); return true; }
    bool PostAppShutdown() override { gLog.push_back("hook.PostAppShutdown"); return true; }
    bool PostSystemServiceShutdown() override { gLog.push_back("hook.PostSystemServiceShutdown"); return true; }
    bool AbortiveQuit() override { gLog.push_back("hook.AbortiveQuit"); return true; }
    bool OnInstall() override { return true; }
    std::uint32_t refs = 1;
};

struct Platform final : IFrameworkPlatform {
    int passes = 0, quitAfter = 3;
    cGZFramework* framework = nullptr;
    void BeginRun() override { gLog.push_back("platform.begin"); }
    void PumpEvents(cGZFramework&) override { if (++passes >= quitAfter) framework->Quit(7); }
    bool IsSystemLocked() override { return false; }
    void EndRun() override { gLog.push_back("platform.end"); }
    void ExitProcess(int code) override { exited = code; }
    int exited = -1;
};

std::string Joined() { std::string s; for (auto& e : gLog) { s += e; s += ' '; } return s; }
}  // namespace

int main() {
    auto* processDirector = new TestDirector();
    cGZFramework::SetProcessDirector(processDirector);
    // ---- registration rules
    {
        auto* f = new cGZFramework();
        auto* a = new TestService("a", 10, 5);
        auto* dup = new TestService("dup", 10, 6);
        CHECK(f->AddSystemService(a));
        CHECK(!f->AddSystemService(dup));              // duplicate id
        CHECK(!f->AddSystemService(nullptr));
        void* out = nullptr;
        CHECK(f->GetSystemService(10, kGZIID_cIGZSystemService, &out) && out == static_cast<cIGZSystemService*>(a));
        a->cRZSystemService::Release();
        CHECK(!f->GetSystemService(11, kGZIID_cIGZSystemService, &out));
        CHECK(f->RemoveSystemService(a));
        CHECK(!f->GetSystemService(10, kGZIID_cIGZSystemService, &out));
        CHECK(f->AddSystemService(dup));               // the id is free again
        // refcount floor
        CHECK(f->Release() == 0 && f->AddRef() == 1 && f->AddRef() == 2 && f->Release() == 1 && f->Release() == 0);
        void* iface = nullptr;
        CHECK(f->QueryInterface(0x23ea70a1, &iface) && iface == static_cast<cIGZFrameWorkWindow*>(f));
        CHECK(f->QueryInterface(0x65, &iface) && iface == static_cast<cIGZFrameWork*>(f));
        CHECK(!f->QueryInterface(0x1234, &iface));
        CHECK(f->GetOnIdleInterval() == 4);
        f->SetOnIdleInterval(-3); CHECK(f->GetOnIdleInterval() == 1);
        f->SetOnIdleInterval(6); CHECK(f->GetOnIdleInterval() == 6);
        CHECK(f->GetState() == 0 && !f->IsInstall() && f->GetDebugLevel() == 2);
        delete f;   // Release never destroys the framework; the service table drops dup
    }

    // Closing a city removes its simulator from both the lookup and the native tick list.
    {
        auto* f = new cGZFramework();
        simulatorFramework = f;
        native::InstallSimulatorStub();
        constexpr std::uint32_t id = 0x46956659;
        auto* first = new TestService("first", id, 0);
        auto* next = new TestService("next", id, 0);
        sc4::testSimulatorHost->RegisterService(first);
        sc4::testSimulatorHost->UnregisterService(first);
        void* service = nullptr;
        CHECK(!f->GetSystemService(id, kGZIID_cIGZSystemService, &service));
        sc4::testSimulatorHost->RegisterService(next);
        CHECK(f->GetSystemService(id, kGZIID_cIGZSystemService, &service));
        CHECK(service == static_cast<cIGZSystemService*>(next));
        if (service) static_cast<cIGZSystemService*>(service)->Release();
        gLog.clear();
        native::TickSimulatorServices(1);
        CHECK(gLog == std::vector<std::string>{"next.tick1"});
        sc4::testSimulatorHost->UnregisterService(next);
        simulatorFramework = nullptr;
        delete f;
    }

    // ---- start-up / run / hooks
    {
        gLog.clear();
        auto* f = new cGZFramework();
        cGZFramework::sSetFrameWork(f);
        auto* app = new TestApp(*f);
        auto* pre = new TestService("pre", 1, -1999999);
        auto* high = new TestService("high", 2, 500);
        auto* mid = new TestService("mid", 3, -2500000);
        auto* post = new TestService("post", 4, -3500000);
        app->extra = {post, mid, pre, high};
        cGZFramework::sSetApplication(static_cast<cIGZApp*>(app));
        auto* hooks = new TestHooks();
        f->AddHook(hooks);
        CHECK(!f->AddHook(hooks));
        auto* ticker = new TestService("tk", 20, 0);
        auto* once = new TestService("once", 21, 0);
        once->onTick = [&] { f->RemoveFromTick(once); };       // removal during a tick pass
        CHECK(f->AddToTick(ticker) && f->AddToTick(ticker) && f->AddToTick(once));   // duplicates are accepted silently
        CHECK(f->AddToOnIdle(ticker));
        for (cRZSystemService* own : {static_cast<cRZSystemService*>(pre), static_cast<cRZSystemService*>(high), static_cast<cRZSystemService*>(mid),
                                      static_cast<cRZSystemService*>(post), static_cast<cRZSystemService*>(ticker), static_cast<cRZSystemService*>(once)})
            own->AddRef();                                           // the test's own: the shutdown drops the framework's
        app->AddRef();
        Platform platform;
        platform.framework = f;
        cGZFramework::SetPlatform(&platform);
        cRZCmdLine cmd("sc4 -x");
        cGZFramework::Main(cmd, true);
        std::string log = Joined();
        // the application hooks run before PreFrameWorkInit; services start highest priority first within each band
        CHECK(log.find("app.AddApplicationServices app.AddCOMDirectors app.AddDynamicLibraries app.PreFrameWorkInit hook.PreFrameWorkInit") != std::string::npos);
        CHECK(log.find("high.init pre.init hook.PreAppInit app.init mid.init post.init app.PostFrameWorkInit hook.PostAppInit") != std::string::npos);
        CHECK(log.find("platform.begin") != std::string::npos && log.find("platform.end") != std::string::npos);
        // the end of Main (GOG Windows 0x0087ab07): the shutdown hooks around the application's PreFrameWorkShutdown and the
        // three bands (<= -3000000, then (-3000000,-2000000], then the rest, ascending priority each)
        const std::size_t down = log.find("hook.PreAppShutdown app.PreFrameWorkShutdown post.shutdown mid.shutdown app.shutdown "
                                          "hook.PostAppShutdown pre.shutdown high.shutdown hook.PostSystemServiceShutdown");
        CHECK(down != std::string::npos && log.find("platform.end") < down);
        if (down == std::string::npos) std::printf("log: %s\n", log.c_str());
        CHECK(f->GetState() == cGZFramework::kStateDone && !f->IsTickEnabled());
        CHECK(cGZFramework::FrameWork() == nullptr && f->Application() == nullptr);   // the globals released
        void* gone = nullptr;
        CHECK(!f->GetSystemService(1, kGZIID_cIGZSystemService, &gone) && !f->GetSystemService(kGZSID_cGZCOM, kGZIID_cIGZSystemService, &gone));
        CHECK(hooks->refs == 1);                                    // the hook list released
        CHECK(!pre->IsServiceRunning() && !high->IsServiceRunning() && !post->IsServiceRunning());
        // 3 loop passes + 1 final pass: ticks 1..4; the idle service runs on every 4th pass (once, number 1)
        CHECK(log.find("tk.tick1 once.tick1") != std::string::npos && log.find("tk.tick4") != std::string::npos);
        CHECK(log.find("once.tick2") == std::string::npos);
        CHECK(log.find("tk.idle1") != std::string::npos && log.find("tk.idle2") == std::string::npos);
        CHECK(cGZFramework::ReturnCode() == 0);
        CHECK(std::string(f->CommandLine()->argv(1)) == "-x");
        CHECK(f->IsInstall() == false);   // quirk: the install argument is stored elsewhere
        CHECK(log.find("hook.AbortiveQuit") == std::string::npos);
        f->HookAbortiveQuit();                                       // GOG Windows 0x0087a466: none left after the shutdown
        CHECK(Joined().find("hook.AbortiveQuit") == std::string::npos);
        cGZFramework::SetPlatform(nullptr);
        delete f;                                                    // the services and hooks were released by the shutdown
        delete hooks;
        for (cRZSystemService* own : {static_cast<cRZSystemService*>(pre), static_cast<cRZSystemService*>(high), static_cast<cRZSystemService*>(mid),
                                      static_cast<cRZSystemService*>(post), static_cast<cRZSystemService*>(ticker), static_cast<cRZSystemService*>(once)})
            own->Release();
        app->Release();
    }

    {   // one service alone: the group's count, which times the idle calls, does not notice; a service off the list is not called
        gLog.clear();
        auto* f = new cGZFramework();
        auto* one = new TestService("one", 10, 5);
        auto* two = new TestService("two", 11, 6);
        f->AddSystemService(one);
        f->AddSystemService(two);
        f->AddToTick(one);
        f->AddToTick(two);
        const std::uint32_t group[] = {10};
        f->TickServices(group, 1);
        f->TickService(11);
        f->TickServices(group, 1);
        f->RemoveFromTick(two);
        f->TickService(11);
        CHECK(Joined() == "one.tick1 two.tick1 one.tick2 ");
        f->COM().AddRef();   // the member COM service sits in the service table: keep the table from deleting it
        delete f;
    }

    // ---- application failing to start aborts with return code -1; other failures are tolerated
    {
        gLog.clear();
        auto* f = new cGZFramework();
        cGZFramework::sSetFrameWork(f);
        auto* app = new TestApp(*f, false);
        auto* bad = new TestService("bad", 5, -2200000, false);
        app->extra = {bad};
        cGZFramework::sSetApplication(static_cast<cIGZApp*>(app));
        cRZCmdLine cmd("sc4");
        CHECK(!cGZFramework::sInit(cmd, false));
        CHECK(cGZFramework::ReturnCode() == -1);
        CHECK(f->GetState() == cGZFramework::kStateAppInit);
        CHECK(!bad->IsServiceRunning());               // the app (-2000000) starts first, fails and aborts the pass
        CHECK(Joined().find("app.init") != std::string::npos);
        f->COM().AddRef();   // the member COM service sits in the service table: keep the table from deleting it
        delete f;
        app->Release();
    }
    delete processDirector;
    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures ? 1 : 0;
}
