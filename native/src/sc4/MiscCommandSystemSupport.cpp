// cGZMiscCommandSystemSupport (GOG Windows: ctor 0x005c82e0, Init 0x005c48e0, DoMessage 0x005c8b30, Shutdown 0x005c7f40)
// and the base all three command objects share (0x005c3e30 / 0x005c3e50 / 0x005c3e70).
#include "sc4/CommandSystemSupport.h"

#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "gz/CheatCodeManager.h"
#include "gz/CommandParameterSet.h"
#include "gz/CommandServer.h"
#include "gz/GZCOMDirector.h"
#include "gz/LuaScriptServer.h"
#include "gz/cIGZFrameWork.h"
#include "gz/cIGZPersistDBSegment.h"
#include "gz/cIGZPersistResourceManager.h"
#include "platform/ToolEvents.h"
#include "rz/RZStringUtils.h"
#include "rz/cRZDate.h"
#include "rz/cRZFile.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZSysServPtr.h"
#include "rz/cRZTimer.h"
#include "rz/cRZVariant.h"
#include "sc4/App.h"
#include "sc4/AutoHelpers.h"
#include "sc4/CommonIIDs.h"
#include "sc4/ISC4App.h"
#include "sc4/ServiceLocator.h"
#include "sc4/StringSpecificationOccupantFilter.h"

namespace sc4 {

namespace {

ICommandSystemSupportHost* g_host = nullptr;

// The command ids, in the order Init registers them.
enum : std::uint32_t {
    kListCommands = 0xabac4ee4, kSetDebugLevel = 0x2bb40833, kCreateGZLog = 0x6bbc0dad, kGZLog = 0x8ba12d18,
    kSetGZLogLevel = 0x4bc4581c, kAssert = 0x8bbd797f, kRZCheckHeap = 0x0ba12d1b, kExecuteScript = 0xabac067c,
    kGetDateAndTime = 0x4c149310, kGetTimerTime = 0xebac13fa, kGetFrameCount = 0x2bac2385, kGetFrameRate = 0x0bbef8a5,
    kExecuteCheat = 0xabac26b5, kWaitForMessage2 = 0xcbac32f4, kCancelWaitForMessage2 = 0xebac3957,
    kGetPathDirectory = 0x0bbc1580, kGetPathFileName = 0xebbc158b, kGetDirectory = 0xcbb14bdc, kGetRandomNumber = 0x8bb14dcb,
    kGetRandomInteger = 0x8bb14dd6, kTakeSnapshot = 0x2bb17574, kGameDelay = 0xcbb17c11, kGamePause = 0xcbb17c12,
    kReadRegistry = 0x4bb17c4d, kWriteRegistry = 0x2bb17c4e, kViewWebBrowser = 0x0bb17c64, kSendMessage = 0xabb17c74,
    kGetAppState = 0x0bb5c013, kSetScriptAutoYield = 0x6bb9bbe3, kCreateException = 0x0bc24f90,
    kGetPopupModalDialogsSafe = 0x0bce8aa5, kGetPopupModalDialogsEnabled = 0xabce8aa7, kSetPopupModalDialogsEnabled = 0x6bce8ae6,
    kGetOccupantCount = 0x6bcecfce, kGetMemInfo = 0xcc363667,
};

struct CommandName {
    std::uint32_t id;
    const char* name;
};
constexpr CommandName kCommands[] = {
    {0xabac4ee4, "ListCommands"}, {0x2bb40833, "SetDebugLevel"}, {0x6bbc0dad, "CreateGZLog"}, {0x8ba12d18, "GZLog"},
    {0x4bc4581c, "SetGZLogLevel"}, {0x8bbd797f, "Assert"}, {0x0ba12d1b, "RZCheckHeap"}, {0xabac067c, "ExecuteScript"},
    {0x4c149310, "GetDateAndTime"}, {0xebac13fa, "GetTimerTime"}, {0x2bac2385, "GetFrameCount"},
    {0x0bbef8a5, "GetFrameRate"}, {0xabac26b5, "ExecuteCheat"}, {0xcbac32f4, "WaitForMessage2"},
    {0xebac3957, "CancelWaitForMessage2"}, {0x0bbc1580, "GetPathDirectory"},
    {0xebbc158b, "GetPathFileName"}, {0xcbb14bdc, "GetDirectory"}, {0x8bb14dcb, "GetRandomNumber"},
    {0x8bb14dd6, "GetRandomInteger"}, {0x2bb17574, "TakeSnapshot"}, {0xcbb17c11, "GameDelay"},
    {0xcbb17c12, "GamePause"}, {0x4bb17c4d, "ReadRegistry"}, {0x2bb17c4e, "WriteRegistry"},
    {0x0bb17c64, "ViewWebBrowser"}, {0xabb17c74, "SendMessage"}, {0x0bb5c013, "GetAppState"},
    {0x6bb9bbe3, "SetScriptAutoYield"}, {0x0bc24f90, "CreateException"},
    {0x0bce8aa5, "GetPopupModalDialogsSafe"}, {0xabce8aa7, "GetPopupModalDialogsEnabled"},
    {0x6bce8ae6, "SetPopupModalDialogsEnabled"}, {0x6bcecfce, "GetOccupantCount"},
    {0xcc363667, "GetMemInfo"},
};

// The constructor's notification list (0x005c8339..0x005c84d8): the command ids, except that GetPopupModalDialogsSafe
// is listed twice and GetPopupModalDialogsEnabled never, so that command reaches no handler.
constexpr std::uint32_t kNotifications[] = {
    kListCommands, kSetDebugLevel, kCreateGZLog, kGZLog, kSetGZLogLevel, kAssert, kRZCheckHeap, kExecuteScript,
    kGetDateAndTime, kGetTimerTime, kGetFrameCount, kGetFrameRate, kExecuteCheat, kWaitForMessage2, kCancelWaitForMessage2,
    kGetPathDirectory, kGetPathFileName, kGetDirectory, kGetRandomNumber, kGetRandomInteger, kTakeSnapshot, kGameDelay,
    kGamePause, kReadRegistry, kWriteRegistry, kViewWebBrowser, kSendMessage, kGetAppState, kSetScriptAutoYield,
    kCreateException, kGetPopupModalDialogsSafe, kGetPopupModalDialogsSafe, kSetPopupModalDialogsEnabled,
    kGetOccupantCount, kGetMemInfo,
};

constexpr std::uint32_t kGZSID_LuaScriptServer = 0x4bd10133, kGZIID_LuaScriptServer = 0x4bd10129;

cIGZVariant& Parameter(cIGZCommandParameterSet* set, std::uint32_t id) { return (*set)[id]; }   // slot 0x14

cRZString StringParameter(cIGZCommandParameterSet* set, std::uint32_t id) {
    cRZString value;
    Parameter(set, id).GetValString(value);   // variant slot 0xdc
    return value;
}

void Output(cIGZCommandParameterSet* out, std::uint32_t id, const cRZVariant& value) { out->SetParameter(id, value); }
cRZVariant Uint32Value(std::uint32_t v) { return cRZVariant(v); }
cRZVariant Sint32Value(std::int32_t v) { cRZVariant value; value.SetValSint32(v); return value; }
cRZVariant BoolValue(bool v) { cRZVariant value; value.SetValBool(v); return value; }
cRZVariant Uint64Value(std::uint64_t v) { cRZVariant value; value.SetValUint64(v); return value; }

cISC4App* App() { return SL::spSC4; }


// The shared message worker 0x005f9800: a cRZMessage2Standard with the four data words, sent now (SC4SendMessage2
// 0x005f98f0) or posted (SC4PostMessage2 0x005f98c0) on message server 2.
bool SendOrPostMessage(bool post, std::uint32_t type, std::uint32_t d1, std::uint32_t d2, std::uint32_t d3, std::uint32_t d4) {
    cIGZMessageServer2* server = SL::spMS2;
    if (!server) return false;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(type);
    message->SetData1(d1);
    message->SetData2(d2);
    message->SetData3(d3);
    message->SetData4(d4);
    if (post) server->MessagePost(message, false);
    else server->MessageSend(message);
    message->Release();
    return true;
}

// The CPU-cycle timer's per-unit ratios as the timer calibration stores them (0x0088ff4e, singles at 0x00b54360..70):
// seconds per cycle, then minutes / milliseconds / microseconds / nanoseconds per cycle.
struct CycleRatios {
    float minutes, milliseconds, microseconds, nanoseconds;
};
CycleRatios TimerCycleRatios() {
    const long double seconds = cRZTimer::GetSecondsToTimerCyclesRatio();
    const float minuteFactor = 1.0f / 60.0f;   // the single at 0x00a94124
    return {float(seconds * minuteFactor), float(seconds * 1000.0L), float(seconds * 1000000.0L), float(seconds * 1000000000.0L)};
}

}  // namespace

void SetCommandSystemSupportHost(ICommandSystemSupportHost* host) { g_host = host; }
ICommandSystemSupportHost* CommandSystemSupportHost() { return g_host; }

// ---- the shared base ------------------------------------------------------------------------------------------------

bool cGZCommandSystemSupport::QueryInterface(std::uint32_t iid, void** out) {
    if (iid != kGZIID_cIGZMessageTarget2) return false;
    *out = static_cast<cIGZMessageTarget2*>(this);
    AddRef();
    return true;
}

std::uint32_t cGZCommandSystemSupport::Release() {
    if (refCount_ > 1) return --refCount_;
    delete this;   // FinalRelease 0x005c3e70: the deleting destructor
    return 0;
}

cGZCommandSystemSupport::~cGZCommandSystemSupport() = default;

void cGZCommandSystemSupport::AddAllNotifications() {
    cIGZMessageServer2* server = SL::spMS2;
    if (!server) return;
    for (std::uint32_t type : notifications_) server->AddNotification(this, type);
}

void cGZCommandSystemSupport::RemoveAllNotifications() {
    cIGZMessageServer2* server = SL::spMS2;
    if (!server) return;
    for (std::uint32_t type : notifications_) server->RemoveNotification(this, type);
}

// ---- helpers --------------------------------------------------------------------------------------------------------

void CommandParametersToStrings(cIGZCommandParameterSet* set, std::uint32_t first, std::vector<cRZString>& out) {
    for (std::uint32_t id = set->GetFirstParameterID(); id != kGZNoParameterID; id = set->GetNextParameterID(id)) {
        if (id < first) continue;
        out.emplace_back();
        Parameter(set, id).GetValString(out.back());
    }
}

void JoinCommandArguments(const std::vector<cRZString>& arguments, cIGZString& out) {
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const cRZString& argument = arguments[i];
        if (argument.Strlen() == 0) continue;
        if (i > 0) out.AppendChars(" ", 1);
        const std::size_t open = argument.FindChars("\"", 0, true);
        const std::size_t close = argument.ReverseFindChars("\"", std::size_t(-1), true);
        const bool quoted = open == 0 && close == argument.Strlen() - 1;
        const bool spaced = argument.FindChars(" ", 0, true) != std::size_t(-1) || argument.FindChars("\t", 0, true) != std::size_t(-1);
        if (!quoted && spaced) {
            out.AppendChars("\"", 1);
            out.AppendString(argument);
            out.AppendChars("\"", 1);
        } else {
            out.AppendString(argument);
        }
    }
}

bool SC4GetPopupModalDialogsSafe() {
    if (!g_host || g_host->AnyMouseButtonDown()) return false;
    if (g_host->WindowManagerIsModal()) return false;   // window manager slot 0xa8
    std::uint32_t locks = 0;
    return g_host->CityUILockCount(locks) && locks == 0;   // city slot 0x1b0
}

namespace {
volatile int g_testSink = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winfinite-recursion"   // the stack-overflow test command recurses until the stack is gone
[[gnu::noinline]] int OverflowTheStack(int depth) {
    volatile char frame[0x400];
    frame[0] = char(depth);
    return OverflowTheStack(depth + 1) + frame[0];
}
#pragma clang diagnostic pop
}  // namespace

void SC4CreateTestException(const cIGZString& kind) {
    cRZString text(kind);
    text.MakeLower();
    const char* name = text.ToChar();
    auto is = [&](const char* word) { return std::strcmp(name, word) == 0; };
    if (is("access violation") || is("av")) {
        *reinterpret_cast<volatile char*>(std::uintptr_t(0xfe000000)) = 0;   // the write the original makes
    } else if (is("illegal instruction") || is("ii")) {
        __builtin_trap();                                                     // ud2
    } else if (is("division by zero") || is("dz")) {
        volatile int length = int(text.Strlen());
        volatile int zero = 1 / length;                                       // 0 for any word this long
        g_testSink = 7 / zero;
        std::raise(SIGFPE);                                                   // where integer division does not trap
    } else if (is("stack overflow") || is("so")) {
        g_testSink = OverflowTheStack(0);
    } else if (is("stack trash") || is("st")) {
        void* volatile target = nullptr;                                     // memset8(null, 0, 0x800)
        std::memset(target, 0, 0x800);
    }
}

// ---- cGZMiscCommandSystemSupport --------------------------------------------------------------------------------------

cGZMiscCommandSystemSupport::cGZMiscCommandSystemSupport() {
    for (std::uint32_t type : kNotifications) AddNotificationType(type);
}

cGZMiscCommandSystemSupport::~cGZMiscCommandSystemSupport() {
    if (messageServer_) messageServer_->Release();
    if (commandServer_) commandServer_->Release();
}

bool cGZMiscCommandSystemSupport::Init() {
    if (initialized_) return true;
    initialized_ = true;
    AddAllNotifications();
    cIGZCommandServer* server = nullptr;
    if (cIGZFrameWork* framework = RZGetFramework())
        framework->GetSystemService(kGZSID_cGZCommandServer, kGZIID_cIGZCommandServer, reinterpret_cast<void**>(&server));
    if (server) {
        if (server != commandServer_) {
            if (commandServer_) commandServer_->Release();
            commandServer_ = server;
        } else {
            server->Release();
        }
        for (const CommandName& command : kCommands) commandServer_->RegisterCommand(command.id, command.name, nullptr);
    }
    cIGZMessageServer2* messages = nullptr;
    if (cIGZFrameWork* framework = RZGetFramework())
        framework->GetSystemService(0x04fa845b, 0x652294c7, reinterpret_cast<void**>(&messages));
    if (messages != messageServer_) {
        if (messageServer_) messageServer_->Release();
        messageServer_ = messages;
    } else if (messages) {
        messages->Release();
    }
    return true;
}

bool cGZMiscCommandSystemSupport::Shutdown() {
    if (!initialized_) return true;
    initialized_ = false;
    for (const auto& entry : waiters_)
        if (messageServer_) messageServer_->RemoveNotification(this, entry.first);
    waiters_.clear();
    RemoveAllNotifications();
    if (commandServer_) {
        // every command but the last two (GetOccupantCount, GetMemInfo), which the original leaves registered
        for (const CommandName& command : kCommands) {
            if (command.id == kGetOccupantCount || command.id == kGetMemInfo) continue;
            commandServer_->UnregisterCommand(command.id);
        }
    }
    if (messageServer_) {
        cIGZMessageServer2* server = messageServer_;
        messageServer_ = nullptr;
        server->Release();
    }
    return true;
}

void cGZMiscCommandSystemSupport::WaitForMessage(std::uint32_t command, cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    const std::uint32_t type = Parameter(in, 0).GetValUint32();
    if (type == 0) return;
    const cRZString nameString = StringParameter(in, 1);
    if (nameString.Strlen() == 0) return;
    const std::string name = nameString.ToChar();
    auto found = waiters_.find(type);
    if (found == waiters_.end()) {
        if (command != kWaitForMessage2) {
            out->SetStatusParameterValue(0);
            return;
        }
        Waiter& waiter = waiters_[type];
        waiter.waiting.insert(name);
        if (messageServer_) messageServer_->AddNotification(this, type);
        out->SetStatusParameterValue(1);
        return;
    }
    Waiter& waiter = found->second;
    if (command == kWaitForMessage2) {
        if (waiter.arrived.erase(name) != 0) {
            out->SetStatusParameterValue(0);     // it came while the script was away
        } else {
            waiter.waiting.insert(name);
            out->SetStatusParameterValue(1);     // still waiting
        }
    } else {
        waiter.waiting.erase(name);
        waiter.arrived.erase(name);
        out->SetStatusParameterValue(0);
    }
    if (waiter.waiting.empty()) {
        if (messageServer_) messageServer_->RemoveNotification(this, type);
        if (waiter.arrived.empty()) waiters_.erase(found);
    }
}

// The tail of DoMessage (0x005ca285): every script waiting on this message type has now seen it.
void cGZMiscCommandSystemSupport::MessageArrived(std::uint32_t type) {
    auto found = waiters_.find(type);
    if (found == waiters_.end()) return;
    Waiter& waiter = found->second;
    waiter.arrived.insert(waiter.waiting.begin(), waiter.waiting.end());
    waiter.waiting.clear();
}

bool cGZMiscCommandSystemSupport::DoMessage(cIGZMessage2* message) {
    const std::uint32_t type = message->GetType();
    auto* standard = static_cast<cIGZMessage2Standard*>(message);
    auto* in = static_cast<cIGZCommandParameterSet*>(standard->GetVoid1());
    auto* out = static_cast<cIGZCommandParameterSet*>(standard->GetVoid2());
    switch (type) {
    case kViewWebBrowser: {
        const cRZString url = StringParameter(in, 0);
        const bool minimize = !Parameter(in, 1).GetValBool();
        const auto open = [url, minimize] { return g_host && g_host->ViewExternalWebBrowser(url, minimize); };
        if (platform::ToolReplies::Wait()) platform::AskPlayer(open);   // port (simthread): the main thread's
        else if (!open()) out->SetStatusParameterValue(2);
        return true;
    }
    case kRZCheckHeap:
        return true;   // RZCheckHeap 0x00949ade answers true in the shipped build, so the failure status is never set
    case kGetAppState:
        Output(out, 0, Sint32Value(App() ? std::int32_t(App()->GetAppState()) : 0));
        return true;
    case kGetPathDirectory: {
        cRZString path = StringParameter(in, 0);
        if (path.Strlen() == 0) {
            out->SetStatusParameterValue(2);
            return true;
        }
        cRZFile::GetPathDirectory(path, path);   // the original computes it and returns it nowhere
        out->SetStatusParameterValue(0);
        return true;
    }
    case kGetFrameRate: {
        float rate = 0.0f;
        std::uint32_t count = 0;
        const bool window = g_host && g_host->AppWindowFrames(rate, count);
        Output(out, 0, cRZVariant(window ? rate : 0.0f));
        return true;
    }
    case kGetFrameCount: {
        float rate = 0.0f;
        std::uint32_t count = 0;
        const bool window = g_host && g_host->AppWindowFrames(rate, count);
        Output(out, 0, window ? Uint32Value(count) : cRZVariant(0.0f));   // no window: a float zero
        return true;
    }
    case kCreateException: {
        const cRZString kind = StringParameter(in, 0);
        bool installReporter = false;
        Parameter(in, 1).GetValBool(installReporter);
        if (installReporter && g_host) g_host->InstallCrashReporter();
        SC4CreateTestException(kind);
        return true;
    }
    case kGetPopupModalDialogsSafe:
        Output(out, 0, BoolValue(SC4GetPopupModalDialogsSafe()));
        return true;
    case kTakeSnapshot: {
        const cRZString path = StringParameter(in, 0);
        out->SetStatusParameterValue(2);
        if (path.Strlen() != 0) {
            const std::uint32_t x = Parameter(in, 1).GetValUint32(), y = Parameter(in, 2).GetValUint32();
            const std::uint32_t width = Parameter(in, 3).GetValUint32(), height = Parameter(in, 4).GetValUint32();
            if (width == 0 || height == 0) return true;
            const auto take = [path, x, y, width, height] { return g_host && g_host->TakeSnapshot(path, x, y, width, height); };
            // Port (simthread): the picture is the main thread's, which takes it before it draws the next one, in one line with the script's cheats.
            const bool later = platform::ToolReplies::Wait();
            if (later) platform::AskPlayer(take);
            if (later || take()) out->SetStatusParameterValue(0);
        }
        return true;
    }
    case kSetDebugLevel: {
        cIGZFrameWork* framework = RZGetFramework();
        if (!framework) return true;
        if (in->CompareParameterString(0, "None", false)) framework->SetDebugLevel(0);
        else if (in->CompareParameterString(0, "Logging", false)) framework->SetDebugLevel(1);
        else framework->SetDebugLevel(2);
        return true;
    }
    case kWriteRegistry: {
        out->SetStatusParameterValue(2);
        const cRZString path = StringParameter(in, 0), value = StringParameter(in, 1);
        if (g_host && g_host->WriteRegistry(path, value)) out->SetStatusParameterValue(0);
        return true;
    }
    case kReadRegistry: {
        const cRZString path = StringParameter(in, 0);
        out->SetStatusParameterValue(2);
        cRZString value;
        if (g_host && g_host->ReadRegistry(path, value)) {
            Output(out, 0, cRZVariant(static_cast<const cIGZString&>(value)));
            out->SetStatusParameterValue(0);
        }
        return true;
    }
    case kSetGZLogLevel:
    case kGZLog:
    case kAssert:
    case kListCommands:
        return true;
    case kGetDateAndTime: {
        cRZString text, date, time;
        bool wantDate = in->CompareParameterString(kGZAnyParameterID, "date", false);
        bool wantTime = in->CompareParameterString(kGZAnyParameterID, "time", false);
        if (!wantDate && !wantTime) wantDate = wantTime = true;
        if (wantDate) {
            const cRZDate today;
            date.Sprintf("%u/%u/%u", today.Month(), today.DayOfMonth(), today.Year());
            text.AppendString(date);
        }
        if (wantTime) {
            const std::time_t now = std::time(nullptr);   // cRZTime: the local clock
            std::tm local{};
            localtime_r(&now, &local);
            time.Sprintf("%u:%.2u:%.2u", unsigned(local.tm_hour), unsigned(local.tm_min), unsigned(local.tm_sec));
            if (text.Strlen() != 0) text.AppendChars(" ", 1);
            text.AppendString(time);
        }
        Output(out, 0, cRZVariant(static_cast<const cIGZString&>(text)));
        return true;
    }
    case kSetScriptAutoYield: {
        int script = Parameter(in, 0).GetValSint32();
        const bool enabled = Parameter(in, 1).GetValBool();
        cRZSysServPtr<cIGZLuaScriptServer, kGZSID_LuaScriptServer, kGZIID_LuaScriptServer> lua;
        if (!lua.get()) return true;
        if (script == -1) script = lua->GetCurrentRunningScriptID();
        if (script != -1) lua->SetScriptAutoYieldEnabled(script, enabled);
        return true;
    }
    case kCreateGZLog: {
        const cRZString path = StringParameter(in, 0);
        bool opened = false;
        if (path.Strlen() != 0) {
            const cRZString groups = StringParameter(in, 1);
            bool append = false;
            Parameter(in, 2).GetValBool(append);
            opened = SC4OpenLogFile(path, groups.ToChar(), false, append);
        }
        if (!opened) out->SetStatusParameterValue(2);
        return true;
    }
    case kSetPopupModalDialogsEnabled: {
        const bool enabled = Parameter(in, 0).GetValBool();
        if (App()) App()->SetPopupDialogsEnabled(enabled);   // 0x005f90b0
        return true;
    }
    case kGetOccupantCount: {
        std::uint32_t count = 0;
        bool counted = false;
        if (SL::spCity && SL::spOccupantManager) {
            std::vector<cRZString> terms;
            CommandParametersToStrings(in, 0, terms);
            auto* filter = new cSC4StringSpecificationOccupantFilter(terms);
            filter->AddRef();
            OccupantList occupants;
            filter->GetOccupants(occupants, 0xffffffff);
            count = std::uint32_t(occupants.size());
            void* raw = nullptr;
            if (SL::spOccupantManager->QueryInterface(kGZIID_cISC4OccupantManager, &raw) && raw) {
                auto* manager = static_cast<cISC4OccupantManager*>(raw);
                manager->ReleaseOccupantList(occupants);   // slot 0xc0
                manager->Release();
            }
            counted = true;
            filter->Release();
        }
        Output(out, 0, Uint32Value(count));
        if (!counted) out->SetStatusParameterValue(2);
        break;   // on to the waiters, as the original does
    }
    case kGetPopupModalDialogsEnabled:
        Output(out, 0, BoolValue(App() && App()->GetPopupDialogsEnabled()));   // SC4GetPopupModalDialogsEnabled 0x005f9090
        return true;
    case kExecuteScript: {
        cRZSysServPtr<cIGZLuaScriptServer, kGZSID_LuaScriptServer, kGZIID_LuaScriptServer> lua;
        out->SetStatusParameterValue(2);
        if (!lua.get()) return true;
        const cRZString path = StringParameter(in, 0);
        if (cRZFile::FileExists(path)) {
            std::vector<cRZString> arguments;
            CommandParametersToStrings(in, 1, arguments);
            cRZString line;
            JoinCommandArguments(arguments, line);
            if (lua->RunScriptFile(path, line) != -1) out->SetStatusParameterValue(0);
            return true;
        }
        // not a file: a script resource (type, group, instance) and its arguments from the fourth parameter on
        cGZPersistResourceKey key;
        key.type = Parameter(in, 0).GetValUint32();
        key.group = Parameter(in, 1).GetValUint32();
        key.instance = Parameter(in, 2).GetValUint32();
        cIGZPersistDBSegment* segment = nullptr;
        if (!SL::spRM || !SL::spRM->FindDBSegment(key, &segment) || !segment) return true;
        std::uint32_t size = segment->GetRecordSize(key);
        if (size != 0 && size != 0xffffffffu) {   // the original would try to make a 4 GB buffer for a missing record
            std::string source(size, '\0');
            segment->ReadRecord(key, source.data(), size);
            cRZString sourceString(source.c_str());
            cRZString chunk;
            chunk.Sprintf("0x%08x 0x%08x 0x%08x", key.type, key.group, key.instance);
            std::vector<cRZString> arguments;
            CommandParametersToStrings(in, 3, arguments);
            cRZString line;
            JoinCommandArguments(arguments, line);
            if (lua->RunScriptString(sourceString, chunk, line) != -1) out->SetStatusParameterValue(0);
        }
        segment->Release();
        return true;
    }
    case kGetRandomInteger: {
        const std::int32_t low = Parameter(in, 0).GetValSint32();
        std::int32_t high = Parameter(in, 1).GetValSint32() + 1;
        if (high <= low) high = low + 1;
        Output(out, 0, Sint32Value(random_.RandomSint32RangeUniform(low, high)));
        return true;
    }
    case kGetRandomNumber: {
        const double low = Parameter(in, 0).GetValFloat64();
        double high = Parameter(in, 1).GetValFloat64();
        if (!(high > low)) high = low + 1.0;
        Output(out, 0, cRZVariant(random_.RandomDoubleRangeUniform(low, high)));
        return true;
    }
    case kExecuteCheat: {
        out->SetStatusParameterValue(2);
        if (!g_host || !SL::spCCM || !commandServer_) return true;
        cRZString text, name;
        commandServer_->ConvertCommandToString(kExecuteCheat, in, text);   // "ExecuteCheat <the cheat>"
        commandServer_->GetCommandInfo(kExecuteCheat, name, nullptr);
        text.Erase(0, name.Strlen());
        text.LTrim();
        std::uint32_t id = 0;
        if (platform::ToolReplies::Wait()) {   // port (simthread): every listener hears it on the main thread, as native::SendScriptCheat's.
            // The status is of the cheats as they are now: one that waits before it and turns cheats on or off is not counted.
            const auto* cheats = dynamic_cast<cGZCheatCodeManager*>(SL::spCCM);
            if (cheats && cheats->DoesCheatCodeMatch(text, id) && id != 0) out->SetStatusParameterValue(0);
            platform::AskPlayer([text] { std::uint32_t heard = 0; return g_host && g_host->DoDefaultCheatCodeProcessing(text, heard); });
        } else if (g_host->DoDefaultCheatCodeProcessing(text, id) && id != 0) out->SetStatusParameterValue(0);
        return true;
    }
    case kSendMessage: {
        const std::uint32_t messageType = Parameter(in, 0).GetValUint32();
        const bool post = in->CompareParameterString(1, "post", false);
        const std::uint32_t d1 = Parameter(in, 2).GetValUint32(), d2 = Parameter(in, 3).GetValUint32();
        const std::uint32_t d3 = Parameter(in, 4).GetValUint32(), d4 = Parameter(in, 5).GetValUint32();
        SendOrPostMessage(post, messageType, d1, d2, d3, d4);
        return true;
    }
    case kGetDirectory: {
        cISC4App* app = App();
        cRZString path;
        struct Folder {
            const char* name;
            void (cISC4App::*get)(cIGZString&);
        };
        static const Folder kFolders[] = {
            {"App", &cISC4App::GetAppDirectory},             {"CDApp", &cISC4App::GetCDAppDirectory},
            {"Data", nullptr},                               {"UserData", &cISC4App::GetUserDataDirectory},
            {"CDData", nullptr},                             {"Plugin", &cISC4App::GetPluginDirectory},
            {"UserPlugin", &cISC4App::GetUserPluginDirectory}, {"CDPlugin", &cISC4App::GetCDPluginDirectory},
            {"Region", &cISC4App::GetRegionsDirectory},      {"MySim", &cISC4App::GetMySimDirectory},
            {"Album", &cISC4App::GetAlbumDirectory},         {"TestScripts", &cISC4App::GetTestScriptDirectory},
            {"Temp", &cISC4App::GetTempDirectory},
        };
        bool known = false;
        for (const Folder& folder : kFolders) {
            if (!in->CompareParameterString(0, folder.name, false)) continue;
            known = true;
            if (!app) break;
            if (std::strcmp(folder.name, "Data") == 0) app->GetDataDirectory(path, -1);
            else if (std::strcmp(folder.name, "CDData") == 0) app->GetCDDataDirectory(path, -1);
            else (app->*folder.get)(path);
            break;
        }
        if (!known && in->CompareParameterString(0, "Desktop", false)) {
            known = true;
            if (g_host) g_host->GetDesktopDirectory(path);
        }
        if (!known) out->SetStatusParameterValue(1);
        Output(out, 0, cRZVariant(static_cast<const cIGZString&>(path)));
        return true;
    }
    case kGameDelay: {
        const bool timed = !in->CompareParameterString(0, "frames", false);
        const std::uint32_t index = !timed || in->CompareParameterString(0, "time", false) ? 1 : 0;
        const int delay = int(Parameter(in, index).GetValUint32());
        platform::AskPlayer([delay, timed] { if (g_host) g_host->GameDelay(delay, timed); return true; });   // port (simthread): the main thread's
        return true;
    }
    case kGamePause: {
        const bool pause = Parameter(in, 0).GetValBool();
        const bool all = in->CompareParameterString(kGZAnyParameterID, "All", false);
        auto named = [&](const char* word) { return all || in->CompareParameterString(kGZAnyParameterID, word, false); };
        const bool draw = named("Draw"), animation = named("Animation"), simulation = named("SimulationClock");
        const bool clock = named("24HourClock");
        SC4GamePause(pause, draw, animation, simulation, clock);
        return true;
    }
    case kGetMemInfo: {
        cRZString kind = StringParameter(in, 0);
        kind.MakeLower();
        const std::uint32_t heapKb = 0;   // the heap usage call (0x00949b47) answers 0 in the shipped build
        ProcessMemInfo info;
        if (g_host) g_host->GetProcessMemInfo(info);
        const char* word = kind.ToChar();
        if (kind.Strlen() == 0) {
            Output(out, 0, Uint32Value(heapKb));
            Output(out, 1, Uint32Value(info.ramKb));
            Output(out, 2, Uint32Value(info.commitKb));
            Output(out, 3, Uint32Value(info.pageFaults));
            Output(out, 4, Uint32Value(info.peakRamKb));
            Output(out, 5, Uint32Value(info.peakCommitKb));
        } else if (std::strcmp(word, "malloc") == 0) {
            Output(out, 0, Uint32Value(heapKb));
        } else if (std::strcmp(word, "ram") == 0) {
            Output(out, 0, Uint32Value(info.ramKb));
        } else if (std::strcmp(word, "disk") == 0) {
            Output(out, 0, Uint32Value(info.commitKb));
        } else if (std::strcmp(word, "faults") == 0) {
            Output(out, 0, Uint32Value(info.pageFaults));
        } else if (std::strcmp(word, "ram_max") == 0) {
            Output(out, 0, Uint32Value(info.peakRamKb));
        } else if (std::strcmp(word, "disk_max") == 0) {
            Output(out, 0, Uint32Value(info.peakCommitKb));
        }
        break;   // on to the waiters, as the original does
    }
    case kWaitForMessage2:
    case kCancelWaitForMessage2:
        WaitForMessage(type, in, out);
        return true;
    case kGetTimerTime: {
        std::uint64_t cycles = 0;
        cRZTimer::GetTimerCycle(&cycles);
        const cRZString unit = StringParameter(in, 0);
        auto begins = [&](const char* word) { return unit.FindChars(word, 0, false) == 0; };
        const CycleRatios ratios = TimerCycleRatios();
        std::uint64_t value = cycles;
        auto scaled = [&](float ratio) { return std::uint64_t(static_cast<long double>(cycles) * ratio); };   // __ftol2
        if (begins("sec")) value = scaled(ratios.nanoseconds);   // the original reads the nanosecond ratio here too
        else if (begins("ms")) value = scaled(ratios.milliseconds);
        else if (begins("us")) value = scaled(ratios.microseconds);
        else if (begins("min")) value = scaled(ratios.minutes);
        else if (begins("ns")) value = scaled(ratios.nanoseconds);
        Output(out, 0, Uint64Value(value));
        return true;
    }
    case kGetPathFileName: {
        cRZString path = StringParameter(in, 0);
        if (path.Strlen() == 0) {
            out->SetStatusParameterValue(2);
            return true;
        }
        cRZFile::GetPathName(path, path, !Parameter(in, 1).GetValBool());   // computed, returned nowhere (as GetPathDirectory)
        out->SetStatusParameterValue(0);
        return true;
    }
    default:
        break;
    }
    MessageArrived(type);
    return true;
}

}  // namespace sc4
