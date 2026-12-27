// The scripted command layer (sc4/CommandSystemSupport.h): argument joining, the cell-region union, the string
// specification occupant filter, and the misc / tool / window commands answered through fake hosts.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include <SDL.h>

#include "app/NativeLuaExtensions.h"
#include "city_owner.h"
#include "fake_occupant.h"
#include "gz/CommandParameterSet.h"
#include "gz/CommandServer.h"
#include "gz/GZCOMDirector.h"
#include "gz/cIGZFrameWork.h"
#include "sc4/ServiceLocator.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZVariant.h"
#include "rz/cRZSysServPtr.h"
#include "sc4/CommandSystemSupport.h"
#include "sc4/StringSpecificationOccupantFilter.h"

// The log switch's opener lives with the application start-up (sc4/AppStartup.cpp); CreateGZLog only calls it.
bool SC4OpenLogFile(const cIGZString&, const std::string&, bool, bool) { return false; }

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace {

// One command message as the dispatcher builds it: the type is the command id, data 1 / 2 the input / output sets.
struct Command {
    cGZCommandParameterSet in, out;
    cRZMessage2Standard message;
    explicit Command(std::uint32_t id) {
        in.AddRef();
        out.AddRef();
        message.AddRef();
        message.SetType(id);
        message.SetVoid1(&in);
        message.SetVoid2(&out);
    }
    Command& Text(std::uint32_t id, const char* text) { in.SetParameter(id, cRZVariant(cRZString(text))); return *this; }
    Command& Number(std::uint32_t id, std::int32_t value) { cRZVariant v; v.SetValSint32(value); in.SetParameter(id, v); return *this; }
    Command& Flag(std::uint32_t id, bool value) { cRZVariant v; v.SetValBool(value); in.SetParameter(id, v); return *this; }
    std::int32_t Status() {
        cIGZVariant* status = out.GetParameter(kGZStatusParameterID);
        return status ? status->GetValSint32() : 0;
    }
    std::string OutText(std::uint32_t id) {
        cRZString text;
        if (cIGZVariant* v = out.GetParameter(id)) v->GetValString(text);
        return text.ToChar();
    }
};

struct MiscHostFake final : ICommandSystemSupportHost {
    bool buttons = false, modal = false, hasCity = true;
    std::uint32_t locks = 0;
    int delays = 0, lastDelay = 0;
    bool lastTimed = false;
    bool AnyMouseButtonDown() override { return buttons; }
    bool GetProcessMemInfo(ProcessMemInfo& out) override { out = {11, 22, 33, 44, 55}; return true; }
    void GetDesktopDirectory(cIGZString& out) override { out.AssignFromCString("/home/test/Desktop/"); }
    bool ReadRegistry(const cIGZString&, cIGZString&) override { return false; }
    bool WriteRegistry(const cIGZString&, const cIGZString&) override { return false; }
    std::string shown;   // what was made with the main thread's window
    bool works = true;
    bool ViewExternalWebBrowser(const cIGZString& url, bool) override { return Note(url); }
    bool TakeSnapshot(const cIGZString& path, std::uint32_t, std::uint32_t, std::uint32_t w, std::uint32_t) override { return w == 640 && Note(path); }
    bool Note(const cIGZString& what) { shown += std::string(platform::OnMainThread() ? "" : "!") + what.ToChar() + ";"; return works; }
    bool AppWindowFrames(float& rate, std::uint32_t& count) override { rate = 30.0f; count = 1234; return true; }
    bool WindowManagerIsModal() override { return modal; }
    bool CityUILockCount(std::uint32_t& count) override { count = locks; return hasCity; }
    cGZCheatCodeManager* cheats = nullptr;
    bool DoDefaultCheatCodeProcessing(const cIGZString& text, std::uint32_t& id) override { return cheats && cheats->DoDefaultCheatCodeProcessing(text, id); }
    void GameDelay(int delay, bool timed) override { ++delays; lastDelay = delay; lastTimed = timed; }
};

struct ToolHostFake final : IToolCommandSupportHost {
    SC4CellRegion<int> region;
    int privilege = -1, zoneType = -1;
    std::uint32_t flags = 0;
    float target[3] = {100.0f, 25.0f, 333.0f}, moved[3] = {0, 0, 0};
    bool CityOpen() override { return true; }
    bool LotConfigurationExists(std::uint32_t) override { return false; }
    bool PlaceLot(std::uint32_t, const float*, int, bool) override { return false; }
    bool HasDemolition() override { return true; }
    bool DemolishRegion(const SC4CellRegion<int>& cells, int p, std::uint32_t f, std::int64_t& cost) override {
        region = cells; privilege = p; flags = f; cost = 77; return true;
    }
    bool HasZoneManager() override { return true; }
    bool PlaceZone(SC4CellRegion<int>& cells, int type, bool, std::int64_t& cost) override { region = cells; zoneType = type; cost = 5; return true; }
    bool PlaceNetworkOccupants(std::uint32_t, int, int, int, int) override { return true; }
    int drags = 0;
    std::string* order = nullptr;
    void WithNetworkUITool(std::uint32_t, void (*)(void*), void*) override {
        CHECK(platform::OnMainThread() && platform::OwnsCityLock());
        ++drags;
        if (order) *order += "drag;";
    }
    bool GetViewTarget(float out[3]) override { std::memcpy(out, target, sizeof target); return true; }
    bool SetViewTarget(const float p[3]) override { std::memcpy(moved, p, sizeof moved); return true; }
    bool HasTerrain() override { return true; }
    float TerrainAltitude(float, float) override { return 270.0f; }
    bool HasViewUtilities() override { return true; }
    void ProjectPointToViewport(float*) override {}
};

struct WinHostFake final : IWinCommandSupportHost {
    int looks = 0;
    std::string* order = nullptr;
    void GetCursorPosition(int& x, int& y) override {
        CHECK(platform::OnMainThread());
        x = y = 0, ++looks;
        if (order) *order += "pointer;";
    }
    void SetCursorPosition(int, int) override {}
    void SetScriptedInput(std::uint32_t, bool) override {}
    cIGZWin* CreateWindowFromScript(std::uint32_t, cIGZWin*, std::uint32_t) override { return nullptr; }
    void SendMessageToWindow(cIGZWin*, std::uint32_t, std::int64_t, std::int64_t) override {}
    std::int64_t DoModalWin(cIGZWin*) override { return 0; }
    void GameDelay(int, bool) override {}
};

struct CommandFramework final : cIGZFrameWork {
    cGZCommandServer* server = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool AddSystemService(cIGZSystemService*) override { return false; }
    bool RemoveSystemService(cIGZSystemService*) override { return false; }
    bool GetSystemService(std::uint32_t id, std::uint32_t, void** out) override {
        if (id != kGZSID_cGZCommandServer) return false;
        server->AddRef();
        *out = static_cast<cIGZCommandServer*>(server);
        return true;
    }
    bool EnumSystemServices(cIGZUnknownEnumerator&, cIGZUnknown*, std::uint32_t) override { return false; }
    bool AddHook(cIGZFrameWorkHooks*) override { return false; }
    bool RemoveHook(cIGZFrameWorkHooks*) override { return false; }
    bool AddToTick(cIGZSystemService*) override { return false; }
    bool RemoveFromTick(cIGZSystemService*) override { return false; }
    bool AddToOnIdle(cIGZSystemService*) override { return false; }
    bool RemoveFromOnIdle(cIGZSystemService*) override { return false; }
    int GetOnIdleInterval() const override { return 1; }
    void SetOnIdleInterval(int) override {}
    void OnTick(std::uint32_t) override {}
    void OnIdle() override {}
    bool IsTickEnabled() const override { return true; }
    void ToggleTick(bool) override {}
    void Quit(int) override {}
    void AbortiveQuit(int) override {}
    cIGZCmdLine* CommandLine() override { return nullptr; }
    bool IsInstall() const override { return false; }
    cIGZCOM* GetCOMObject() override { return nullptr; }
    int GetState() const override { return 0; }
    cIGZDebugStream* GetDebugStream() override { return nullptr; }
    cIGZDebugStream* DefaultDebugStream() override { return nullptr; }
    cIGZDebugStream* DebugStream() override { return nullptr; }
    void SetDebugStream(cIGZDebugStream*) override {}
    void SetDebugLevel(int) override {}
    int GetDebugLevel() const override { return 0; }
    cIGZOStream* StdOut() override { return nullptr; }
    cIGZOStream* StdErr() override { return nullptr; }
    cIGZIStream* StdIn() override { return nullptr; }
    bool GetStream(int, std::uint32_t, void**) override { return false; }
    bool SetStream(int, cIGZUnknown*) override { return false; }
    void SetApplication(cIGZApp*) override {}
    cIGZApp* Application() const override { return nullptr; }
    void ReportException(const char*) override {}
    cIGZUnknown* ExceptionNotificationObj() const override { return nullptr; }
};

struct CheatHeard final : cIGZMessageTarget {
    std::string& order;
    explicit CheatHeard(std::string& o) : order(o) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cGZMessage& m) override {
        order += std::string(platform::OnMainThread() ? "" : "!") + reinterpret_cast<cIGZString*>(m.param2)->ToChar() + ";";
        return true;
    }
};

// Made in a step of the simulation thread (built-in mod "simthread"); what it leaves for the main thread waits for NextFrame.
template <class Call> void InStep(Call call) {
    platform::CityLockState& city = platform::CityLockData();
    city.mode = platform::SimThreadMode::Normal, city.worker = true, city.owner = std::this_thread::get_id();
    std::thread([&] { const AsTheOwner step; call(); }).join();
}
void InStep(cGZCommandSystemSupport* support, Command& command) { InStep([&] { support->DoMessage(&command.message); }); }
void NextFrame() {   // the replies first, then what was asked (app/ToolDialog.h)
    platform::ToolReplyQueue().Run();
    if (platform::ToolEventQueue().Asks()) platform::ToolEventQueue().ShowAsked();
    platform::ToolEventQueue().Drain([](const auto&) {});
}
void EndSteps() { platform::CityLockData().worker = false, platform::CityLockData().mode = platform::SimThreadMode::Off; }
std::string SourceOf(const char* path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
    platform::MarkMainThread();
    // argument line: separated by spaces, an argument with a space or tab quoted unless it already is
    {
        std::vector<cRZString> args{cRZString("one"), cRZString("two words"), cRZString("\"kept quoted\""), cRZString("tab\there")};
        cRZString line;
        JoinCommandArguments(args, line);
        CHECK(std::string(line.ToChar()) == "one \"two words\" \"kept quoted\" \"tab\there\"");
    }
    // SC4CellRegion<long>::AddRect: the union, the old cells kept, the new rectangle set
    {
        SC4CellRegion<int> region = SC4CellRegion<int>::Make(SC4Rect<int>{2, 2, 3, 3}, true);
        AddRectToCellRegion(region, SC4Rect<int>{5, 1, 6, 2}, true);
        CHECK(region.bounds.x0 == 2 && region.bounds.z0 == 1 && region.bounds.x1 == 6 && region.bounds.z1 == 3);
        CHECK(region.Test(2, 2) && region.Test(3, 3) && region.Test(5, 1) && region.Test(6, 2));
        CHECK(!region.Test(4, 2) && !region.Test(2, 1) && !region.Test(6, 3));
    }
    // the string specification: boxes, type words, groups, view levels
    {
        std::vector<cRZString> terms{cRZString("Rect:10 20 30 40 "), cRZString("Building"), cRZString("flora"),
                                     cRZString("0x1234abcd"), cRZString("SubwayLevel")};
        cSC4StringSpecificationOccupantFilter filter(terms);
        CHECK(filter.BoxMinimum()[0] == 10.0f && filter.BoxMinimum()[2] == 20.0f && filter.BoxMaximum()[0] == 30.0f &&
              filter.BoxMaximum()[2] == 40.0f && filter.BoxMaximum()[1] > 1e30f && filter.BoxMinimum()[1] < -1e30f);
        CHECK(filter.Types().size() == 2 && filter.Types()[0] == 0x278128a0 && filter.Types()[1] == 0x74758926);
        CHECK(filter.Groups().size() == 1 && filter.Groups()[0] == 0x1234abcd);
        CHECK(filter.ViewLevels().size() == 1 && filter.ViewLevels()[0] == 2);
        // each number is taken up to the next space (cRZString::SplitToken): without a space after it the last one reads 0
        std::vector<cRZString> unterminated{cRZString("Position:5 9")};
        cSC4StringSpecificationOccupantFilter position(unterminated);
        CHECK(position.BoxMinimum()[0] == 5.0f && position.BoxMinimum()[2] == 0.0f);
        std::vector<cRZString> cells{cRZString("CellRect:1 2 33 -17 "), cRZString("Prop")};
        cSC4StringSpecificationOccupantFilter cellFilter(cells);
        // the original divides by 16 (signed, toward zero)
        CHECK(cellFilter.BoxMinimum()[0] == 0.0f && cellFilter.BoxMaximum()[0] == 2.0f && cellFilter.BoxMaximum()[2] == -1.0f);
        FakeOccupant prop;
        prop.type = 0xa823821e;
        FakeOccupant building;
        building.type = 0x278128a0;
        CHECK(cellFilter.IsOccupantIncluded(&prop) && !cellFilter.IsOccupantIncluded(&building));
        std::vector<cRZString> groups{cRZString("0x55")};
        cSC4StringSpecificationOccupantFilter groupFilter(groups);
        building.group = 0x55;
        CHECK(groupFilter.IsOccupantIncluded(&building) && !groupFilter.IsOccupantIncluded(&prop));
        cSC4StringSpecificationOccupantFilter empty;
        CHECK(empty.IsOccupantIncluded(&prop) && empty.Types().empty() && empty.BoxMaximum()[0] < -1e30f);
    }
    // the misc commands
    MiscHostFake misc;
    SetCommandSystemSupportHost(&misc);
    auto* support = new cGZMiscCommandSystemSupport();
    support->AddRef();
    {
        for (int i = 0; i < 50; ++i) {   // GetRandomInteger lo..hi inclusive
            Command c(0x8bb14dd6);
            c.Number(0, 3).Number(1, 5);
            support->DoMessage(&c.message);
            const std::int32_t value = c.out.GetParameter(0)->GetValSint32();
            CHECK(value >= 3 && value <= 5);
        }
        Command date(0x4c149310);
        date.Text(0, "time");
        support->DoMessage(&date.message);
        const std::string time = date.OutText(0);
        CHECK(time.size() >= 7 && time.find('/') == std::string::npos && time.find(':') != std::string::npos);
        Command both(0x4c149310);
        support->DoMessage(&both.message);
        CHECK(both.OutText(0).find('/') != std::string::npos && both.OutText(0).find(' ') != std::string::npos);
        Command desktop(0xcbb14bdc);
        desktop.Text(0, "Desktop");
        support->DoMessage(&desktop.message);
        CHECK(desktop.OutText(0) == "/home/test/Desktop/" && desktop.Status() == 0);
        Command unknown(0xcbb14bdc);
        unknown.Text(0, "Nowhere");
        support->DoMessage(&unknown.message);
        CHECK(unknown.Status() == 1);
        Command mem(0xcc363667);
        mem.Text(0, "RAM_max");   // lowered first
        support->DoMessage(&mem.message);
        CHECK(mem.out.GetParameter(0)->GetValUint32() == 22);
        Command frames(0x2bac2385);
        support->DoMessage(&frames.message);
        CHECK(frames.out.GetParameter(0)->GetValUint32() == 1234);
        Command delay(0xcbb17c11);
        delay.Text(0, "frames");
        cRZVariant n(std::uint32_t(7));
        delay.in.SetParameter(1, n);
        support->DoMessage(&delay.message);
        CHECK(misc.delays == 1 && misc.lastDelay == 7 && !misc.lastTimed);
        Command safe(0x0bce8aa5);
        support->DoMessage(&safe.message);
        CHECK(safe.out.GetParameter(0)->GetValBool());
        misc.locks = 1;
        Command locked(0x0bce8aa5);
        support->DoMessage(&locked.message);
        CHECK(!locked.out.GetParameter(0)->GetValBool());
        Command timer(0xebac13fa);   // GetTimerTime in milliseconds since the counter started; Lua reads it as a double
        timer.Text(0, "ms");
        support->DoMessage(&timer.message);
        CHECK(timer.out.GetParameter(0)->GetValUint64() > 0 && timer.out.GetParameter(0)->GetValFloat64() > 0.0);
        Command registry(0x4bb17c4d);
        registry.Text(0, "HKEY_CURRENT_USER\\Software\\x");
        support->DoMessage(&registry.message);
        CHECK(registry.Status() == 2);
    }
    // TakeSnapshot: at once and with its answer; from the simulation thread it is asked for, and the main thread takes it in its next frame
    {
        struct Snapshot : Command {
            explicit Snapshot(const char* path, int height = 480) : Command(0x2bb17574) { Text(0, path).Number(1, 0).Number(2, 0).Number(3, 640).Number(4, height); }
        } now("a"), fails("b"), later("c"), empty("d", 0);
        support->DoMessage(&now.message);
        misc.works = false;
        support->DoMessage(&fails.message);
        CHECK(now.Status() == 0 && fails.Status() == 2 && misc.shown == "a;b;");
        InStep(support, later);
        InStep(support, empty);
        CHECK(later.Status() == 0 && empty.Status() == 2 && misc.shown == "a;b;");
        NextFrame();
        CHECK(misc.shown == "a;b;c;");
        EndSteps();
    }
    // ViewWebBrowser: the same way
    {
        Command now(0x0bb17c64), later(0x0bb17c64);
        now.Text(0, "u").Flag(1, true);
        later.Text(0, "v").Flag(1, true);
        support->DoMessage(&now.message);
        InStep(support, later);
        CHECK(now.Status() == 2 && later.Status() == 0 && misc.shown == "a;b;c;u;");
        NextFrame();
        CHECK(misc.shown == "a;b;c;u;v;");
        EndSteps();
    }
    // WaitForMessage2: waiting (1), the message arrives, the next call answers 0 and the entry goes
    {
        auto wait = [&](std::uint32_t command) {
            Command c(command);
            cRZVariant type(std::uint32_t(0x12345678));
            c.in.SetParameter(0, type);
            c.Text(1, "script");
            support->DoMessage(&c.message);
            return c.Status();
        };
        CHECK(wait(0xcbac32f4) == 1);
        CHECK(wait(0xcbac32f4) == 1);
        cRZMessage2Standard arrived;
        arrived.AddRef();
        arrived.SetType(0x12345678);
        support->DoMessage(&arrived);
        CHECK(wait(0xcbac32f4) == 0);
        CHECK(wait(0xcbac32f4) == 1);   // waiting again
        CHECK(wait(0xebac3957) == 0);   // cancelled
        CHECK(wait(0xebac3957) == 0);   // nothing to cancel
    }
    support->Release();
    // the tool commands
    ToolHostFake tool;
    SetToolCommandSupportHost(&tool);
    auto* tools = new cGZToolCommandSystemSupport();
    tools->AddRef();
    {
        Command demolish(0x2bb48d41);
        demolish.Number(0, 1).Number(1, 1).Number(2, 2).Number(3, 2);
        demolish.Number(4, 5).Number(5, 5).Number(6, 6).Number(7, 7);   // a second rectangle (x1 > x0, z1 > z0)
        demolish.Number(8, 9).Number(9, 9).Number(10, 9).Number(11, 9);   // stops here: not larger
        demolish.Text(12, "Explode");
        tools->DoMessage(&demolish.message);
        CHECK(demolish.Status() == 0 && tool.privilege == 1 && tool.flags == 2);
        CHECK(tool.region.bounds.x0 == 1 && tool.region.bounds.x1 == 6 && tool.region.bounds.z1 == 7);
        CHECK(tool.region.Test(1, 1) && tool.region.Test(6, 7) && !tool.region.Test(4, 4) && !tool.region.Test(9, 9));
        CHECK(demolish.out.GetParameter(0)->GetValSint64() == 77);
        Command zone(0xebb48d31);
        zone.Number(0, 3).Number(1, 0).Number(2, 0).Number(3, 1).Number(4, 1).Text(5, "Sim");
        tools->DoMessage(&zone.message);
        CHECK(zone.Status() == 0 && tool.zoneType == 3 && tool.region.Test(1, 1));
        Command intersection(0x2badf573);
        intersection.Number(0, 1);
        tools->DoMessage(&intersection.message);
        CHECK(intersection.Status() == 2);   // the original never places one
        Command target(0x0bb9853c);
        target.Text(0, "cell");
        tools->DoMessage(&target.message);
        CHECK(target.out.GetParameter(0)->GetValSint32() == 6 && target.out.GetParameter(1)->GetValSint32() == 20);
        Command set(0x8bb756a4);
        set.Text(0, "cell").Number(1, 4).Number(2, 2);
        tools->DoMessage(&set.message);
        CHECK(set.Status() == 0 && tool.moved[0] == 72.0f && tool.moved[1] == 270.0f && tool.moved[2] == 40.0f);
        // PlaceNetwork by a drag of the mouse: from the simulation thread it is the main thread's, with the city; its answer is the same
        Command drag(0xcbade58e), later(0xcbade58e);
        for (Command* c : {&drag, &later}) c->Text(0, "Road").Number(1, 1).Number(2, 1).Number(3, 4).Number(4, 1).Flag(5, true);
        tools->DoMessage(&drag.message);
        CHECK(tool.drags == 1 && drag.Status() == 2);
        InStep(tools, later);
        CHECK(tool.drags == 1 && later.Status() == 2);
        NextFrame();
        CHECK(tool.drags == 2);
        EndSteps();
    }
    tools->Release();
    // the window commands without a window manager: nothing found
    {
        auto* windows = new cGZWinCommandSystemSupport();
        windows->AddRef();
        Command present(0xaba12ce8);
        present.Number(0, 0x1234);
        windows->DoMessage(&present.message);
        CHECK(present.Status() == 2);
        // the pointer: at once, or by the main thread's next frame
        WinHostFake host;
        SetWinCommandSupportHost(&host);
        Command now(0x0ba11ef8), later(0x0ba11ef8);
        for (Command* c : {&now, &later}) c->Number(0, 30).Number(1, 40).Number(2, 200);
        windows->DoMessage(&now.message);
        CHECK(host.looks == 1 && now.Status() == 1);   // not there yet
        InStep(windows, later);
        CHECK(host.looks == 1 && later.Status() == 0);
        NextFrame();
        CHECK(host.looks == 2);
        Command waits(0x4ba6c540);   // the wait for a window is not made there: it would hold the city, and its opener with it
        waits.Number(0, 0x1234).Flag(2, true);
        InStep(windows, waits);
        CHECK(waits.Status() == 1);
        NextFrame();
        EndSteps();
        // a glide that waits, with a pointer that stays where it is: it ends (the clock goes on 10 ms with each look at it)
        g_clockNS = [] { static std::uint64_t ns = 1'000'000'000; return ns += 10'000'000; };
        Command blocked(0x0ba11ef8);
        blocked.Number(0, 30000).Number(1, 40).Number(2, 200).Flag(3, true);
        windows->DoMessage(&blocked.message);
        CHECK(host.looks == 4 && blocked.Status() == 0);
        g_clockNS = nullptr;
        // one script's cheats, window, browser and snapshot commands and its drag: in its order
        auto* cheats = new cGZCheatCodeManager();
        cheats->AddRef();
        MiscHostFake shows;
        SetCommandSystemSupportHost(&shows);
        std::string& order = shows.shown;
        CheatHeard heard(order);
        cheats->AddNotification(&heard, 0);
        host.order = tool.order = &order;
        auto* others = new cGZMiscCommandSystemSupport();
        others->AddRef();
        auto* builder = new cGZToolCommandSystemSupport();
        builder->AddRef();
        // the command "ExecuteCheat": it needs the command server, which Init asks the framework for
        static auto* server = new cGZCommandServer();
        server->AddRef();
        SetRZServiceResolver([](std::uint32_t id, std::uint32_t, void** out) {
            if (id != kGZSID_cGZCommandServer) return false;   // no message server here
            server->AddRef();
            *out = static_cast<cIGZCommandServer*>(server);
            return true;
        });
        server->Init();   // its command generator, which writes "ExecuteCheat <the cheat>"
        CommandFramework framework;
        framework.server = server;
        SetRZFramework(&framework);
        others->Init();
        SetRZFramework(nullptr), SetRZServiceResolver(nullptr);
        SL::spCCM = static_cast<cIGZSystemService*>(cheats), shows.cheats = cheats;
        cheats->RegisterCheatCode(9, cRZString("third"));
        Command cheat(0xabac26b5), unknownCheat(0xabac26b5);
        cheat.Text(0, "third"), unknownCheat.Text(0, "none");
        Command pointer(0x0ba11ef8), page(0x0bb17c64), picture(0x2bb17574), road(0xcbade58e), delay(0xcbb17c11);
        pointer.Number(0, 30).Number(1, 40).Number(2, 200);
        page.Text(0, "page");
        picture.Text(0, "picture").Number(3, 640).Number(4, 480);
        road.Text(0, "Road").Flag(5, true);
        InStep([&] {
            native::SendScriptCheat(cheats, cRZString("first"), 7);
            windows->DoMessage(&pointer.message);
            builder->DoMessage(&road.message);
            native::SendScriptCheat(cheats, cRZString("second"), 7);
            others->DoMessage(&page.message);
            others->DoMessage(&picture.message);
            others->DoMessage(&delay.message);
            others->DoMessage(&cheat.message);
            others->DoMessage(&unknownCheat.message);
        });
        CHECK(order.empty() && shows.delays == 0 && cheat.Status() == 0 && unknownCheat.Status() == 2);
        NextFrame();
        CHECK(order == "first;pointer;drag;second;page;picture;third;" && shows.delays == 1);
        EndSteps();
        SL::spCCM = nullptr;
        cheats->Release(), others->Release(), builder->Release();
        server->Shutdown(), server->Release();
        SetCommandSystemSupportHost(nullptr);
        SetToolCommandSupportHost(nullptr);
        SetWinCommandSupportHost(nullptr);
        windows->Release();
    }
    // what app/ hands over, by its text: SC4SIM.dll's notice after the walk over the occupants
    {
        const std::string mods = SourceOf("src/app/NativeDllMods.cpp");
        const std::size_t walk = mods.find("occupants->IterateOccupants(&CheckPump"), ask = mods.find("AskPlayer([source = scan.dry]");
        CHECK(walk != std::string::npos && ask != std::string::npos && walk < ask);
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "ok", failures);
    return failures ? 1 : 0;
}
