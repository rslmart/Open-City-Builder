// cGZWinCommandSystemSupport (GOG Windows: ctor 0x005c4db0, Init 0x005c3fe0, Shutdown 0x005c4240, DoMessage 0x005c7180,
// FindWindow 0x005c4ec0, MoveCursor 0x005c4f20, SetCursor 0x005c4480, EnableUserInput 0x005c4390, GenerateInputEvent
// 0x005c62b0).
#include "sc4/CommandSystemSupport.h"

#include <cmath>
#include <cstdint>
#include <memory>

#include "gz/CommandParameterSet.h"
#include "gz/CommandServer.h"
#include "gz/GZCOMDirector.h"
#include "gz/RZServices.h"
#include "gz/WinBtn.h"
#include "gz/WinGrid.h"
#include "gz/WinInterfaces.h"
#include "gz/WinListBox.h"
#include "gz/cIGZFrameWork.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZVariant.h"

namespace sc4 {

namespace {

IWinCommandSupportHost* g_winHost = nullptr;

enum : std::uint32_t {
    kMoveCursorToPosition = 0x0ba11ef8, kMoveCursorToWindow = 0x4ba12ce5, kIsWindowPresent = 0xaba12ce8,
    kWaitForWindow = 0x4ba6c540, kCreateWindow = 0xabb17c0e, kMoveWindow = 0x4bb151b8, kShowWindow = 0xabb151c8,
    kDestroyWindow = 0xebb151d7, kEnableUserInput = 0x4ba12cee, kGenerateInputEvent = 0x8ba12cf2, kClickButton = 0xcba12cfa,
    kSetWindowText = 0xeba12cfd, kSelectListboxItem = 0x2ba12da6, kMessageBox = 0x8ba12d0f,
    // two ids the handler answers with failure; nothing registers or listens for them
    kUnregisteredA = 0x2bb153d0, kUnregisteredB = 0xcbb153e3,
};

struct CommandName {
    std::uint32_t id;
    const char* name;
};
constexpr CommandName kCommands[] = {
    {0x0ba11ef8, "GZWinMoveCursorToPosition"}, {0x4ba12ce5, "GZWinMoveCursorToWindow"},
    {0xaba12ce8, "GZWinIsWindowPresent"},           {0x4ba6c540, "GZWinWaitForWindow"},
    {0xabb17c0e, "GZWinCreateWindow"},                 {0x4bb151b8, "GZWinMoveWindow"},
    {0xabb151c8, "GZWinShowWindow"},                     {0xebb151d7, "GZWinDestroyWindow"},
    {0x4ba12cee, "GZWinEnableUserInput"},           {0x8ba12cf2, "GZWinGenerateInputEvent"},
    {0xcba12cfa, "GZWinClickButton"},                   {0xeba12cfd, "GZWinSetWindowText"},
    {0x2ba12da6, "GZWinSelectListboxItem"},       {0x8ba12d0f, "GZWinMessageBox"},
};

cIGZVariant& Parameter(cIGZCommandParameterSet* set, std::uint32_t id) { return (*set)[id]; }
cRZString StringParameter(cIGZCommandParameterSet* set, std::uint32_t id) {
    cRZString value;
    Parameter(set, id).GetValString(value);
    return value;
}

}  // namespace

void SetWinCommandSupportHost(IWinCommandSupportHost* host) { g_winHost = host; }
IWinCommandSupportHost* WinCommandSupportHost() { return g_winHost; }

cGZWinCommandSystemSupport::cGZWinCommandSystemSupport() {
    for (const CommandName& command : kCommands) AddNotificationType(command.id);
}

cGZWinCommandSystemSupport::~cGZWinCommandSystemSupport() = default;

bool cGZWinCommandSystemSupport::Init() {
    if (initialized_) return true;
    initialized_ = true;
    windowManager_ = RZ::WM();                                              // 0xa417445e / 0x5a4
    mainWindow_ = windowManager_ ? windowManager_->GetMainWindow() : nullptr;   // WinMgr slot 0xc
    AddAllNotifications();
    cIGZCommandServer* server = nullptr;
    if (cIGZFrameWork* framework = RZGetFramework())
        framework->GetSystemService(kGZSID_cGZCommandServer, kGZIID_cIGZCommandServer, reinterpret_cast<void**>(&server));
    if (server) {
        for (const CommandName& command : kCommands) server->RegisterCommand(command.id, command.name, nullptr);
        server->Release();
    }
    return true;
}

bool cGZWinCommandSystemSupport::Shutdown() {
    if (!initialized_) return true;
    initialized_ = false;
    cIGZCommandServer* server = nullptr;
    if (cIGZFrameWork* framework = RZGetFramework())
        framework->GetSystemService(kGZSID_cGZCommandServer, kGZIID_cIGZCommandServer, reinterpret_cast<void**>(&server));
    if (server) {
        for (const CommandName& command : kCommands) server->UnregisterCommand(command.id);
        server->Release();
    }
    RemoveAllNotifications();
    windowManager_ = nullptr;
    mainWindow_ = nullptr;
    return true;
}

// The window a command names: parameter 0 its id, parameter 1 (when not 0) the id of a window to look under; both
// searched for at any depth below the main window.
cIGZWin* cGZWinCommandSystemSupport::FindWindow(cIGZCommandParameterSet* in) {
    const std::uint32_t id = Parameter(in, 0).GetValUint32();
    const std::uint32_t parentId = Parameter(in, 1).GetValUint32();
    cIGZWin* parent = mainWindow_;
    if (!parent) return nullptr;
    if (parentId != 0) parent = parent->GetChildWindowFromIDRecursive(parentId);
    return parent ? parent->GetChildWindowFromIDRecursive(id) : nullptr;
}

// With real input the cursor itself moves; while a script drives the input the original posts a mouse-move event to
// the queue nothing sets (a null call), which the port leaves out.
void cGZWinCommandSystemSupport::SetCursor(int x, int y) {
    if (scriptedInput_ != 0) return;
    if (g_winHost) g_winHost->SetCursorPosition(x, y);
}

// One step of a cursor glide towards (x, y) at `speed` pixels a second (at least 4): the timer measures the time since
// the last step, a step of under 2 pixels waits for more. `wait` loops (50 ms apart) until the cursor is there;
// otherwise the command answers status 1 and the script calls again. Port: a pointer that a step has not moved (the target
// is outside the window, or a script drives the input) ends the wait; the original loops for ever.
void cGZWinCommandSystemSupport::MoveCursor(int x, int y, float speed, bool wait, cIGZCommandParameterSet* out) {
    if (!(speed > 4.0f)) speed = 4.0f;
    if (!cursorTimer_.IsTimerRunning()) cursorTimer_.Start();
    bool stepped = false;
    for (int lastX = 0, lastY = 0;;) {
        int cursorX = 0, cursorY = 0;
        if (g_winHost) g_winHost->GetCursorPosition(cursorX, cursorY);
        const float step = float(cursorTimer_.GetElapsedTimeU32()) * speed * 0.001f;
        float distance = 0.0f;
        if (!(step < 2.0f)) {
            cursorTimer_.Restart();
            const int dx = x - cursorX, dz = y - cursorY;
            distance = std::sqrt(float(dx * dx + dz * dz));
            if (!(step < distance)) break;   // the last step lands on the target
            if (stepped && cursorX == lastX && cursorY == lastY) break;
            stepped = true, lastX = cursorX, lastY = cursorY;
            const float part = step / distance;
            SetCursor(int(part * float(dx) + float(cursorX)), int(part * float(dz) + float(cursorY)));
        }
        if (!wait) {
            out->SetStatusParameterValue(1);
            return;
        }
        cursorTimer_.Delay(50);
        if (!(distance > 1.0f)) break;
    }
    SetCursor(x, y);
    cursorTimer_.Stop();
}

void cGZWinCommandSystemSupport::EnableUserInput(bool driven, bool keyboard, bool mouse) {
    if (!keyboard && !mouse) return;
    const std::uint32_t mask = (keyboard ? 1u : 0u) | (mouse ? 2u : 0u);
    if (driven) {
        if (++scriptedInput_ == 1 && g_winHost) g_winHost->SetScriptedInput(mask, true);
    } else if (scriptedInput_ > 0) {
        if (--scriptedInput_ == 0 && g_winHost) g_winHost->SetScriptedInput(mask, false);
    }
}

// type 1 key, 2 mouse button, 3 character, 4 cursor move, 5 wheel; action 1 stroke (down and up), 2 up, 3 down, 4 move.
// Every event but the cursor move goes to the input queue at +0x24, which the shipped game never sets: there those
// commands call through null. The port builds nothing for them (the key and button names, 0x005c66b0, are not ported:
// see native/docs/NOT-PORTED.md).
void cGZWinCommandSystemSupport::GenerateInputEvent(int type, int action, int code, int second, std::uint32_t modifiers) {
    (void)action;
    (void)second;
    (void)modifiers;
    if (type == 4) SetCursor(code, second);
}

bool cGZWinCommandSystemSupport::DoMessage(cIGZMessage2* message) {
    const std::uint32_t type = message->GetType();
    auto* standard = static_cast<cIGZMessage2Standard*>(message);
    auto* in = static_cast<cIGZCommandParameterSet*>(standard->GetVoid1());
    auto* out = static_cast<cIGZCommandParameterSet*>(standard->GetVoid2());
    if (platform::ToolReplies::Wait()) {
        // Port (simthread): the windows are the main thread's. It makes the command in its next frame, from a copy, in one line with the script's cheats.
        // So with the mod a script gets "asked for" from these, a snapshot and a browser call, not how it went; whether a window is present cannot be
        // told without looking, and the answer is no. The wait for one is not made there, where it would hold the city that may open it: "not yet".
        if (type == kIsWindowPresent || type == kWaitForWindow) return out->SetStatusParameterValue(type == kWaitForWindow ? 1 : 2), true;
        const auto copy = std::make_shared<cGZCommandParameterSet>();
        for (std::uint32_t id = in->GetFirstParameterID(); id != kGZNoParameterID; id = in->GetNextParameterID(id)) copy->SetParameter(id, *in->GetParameter(id));
        platform::AskPlayer([this, type, copy] {
            cGZCommandParameterSet answer;
            cRZMessage2Standard command;
            command.SetType(type);
            command.SetVoid1(copy.get());
            command.SetVoid2(&answer);
            return DoMessage(&command);
        });
        return true;
    }
    switch (type) {
    case kSelectListboxItem: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        void* raw = nullptr;
        if (window->QueryInterface(gz::kGZIID_cIGZWinListBox, &raw) && raw) {
            auto* list = static_cast<gz::cIGZWinListBox*>(raw);
            list->SetSelection(Parameter(in, 2).GetValSint32(), true);
            out->SetStatusParameterValue(0);
            list->Release();
        } else if (window->QueryInterface(gz::kGZIID_cIGZWinGrid, &raw) && raw) {
            auto* grid = static_cast<gz::cIGZWinGrid*>(raw);
            const int row = Parameter(in, 2).GetValSint32(), column = Parameter(in, 3).GetValSint32();
            grid->SetSelection(column, row);
            out->SetStatusParameterValue(0);
            grid->Release();
        }
        return true;
    }
    case kMoveCursorToPosition: {
        const int x = Parameter(in, 0).GetValSint32(), y = Parameter(in, 1).GetValSint32();
        const float speed = Parameter(in, 2).GetValFloat32();
        const bool wait = Parameter(in, 3).GetValBool();
        MoveCursor(x, y, speed, wait, out);
        return true;
    }
    case kMoveCursorToWindow: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        int x = window->GetW() / 2, y = window->GetH() / 2;
        window->WindowToScreenCoordinates(x, y);
        const float speed = Parameter(in, 2).GetValFloat32();
        const bool wait = Parameter(in, 3).GetValBool();
        MoveCursor(x, y, speed, wait, out);
        out->SetStatusParameterValue(0);
        return true;
    }
    case kEnableUserInput: {
        const bool driven = Parameter(in, 0).GetValBool();
        const bool keyboard = in->CompareParameterString(1, "keyboard", false) || in->CompareParameterString(2, "keyboard", false);
        const bool mouse = in->CompareParameterString(1, "cursor", false) || in->CompareParameterString(2, "cursor", false) ||
                           in->CompareParameterString(1, "mouse", false) || in->CompareParameterString(2, "mouse", false);
        EnableUserInput(driven, keyboard, mouse);
        return true;
    }
    case kGenerateInputEvent: {
        static const char* const kTypes[] = {"key", "cursorKey", "char", "cursorMove", "cursorWheel"};
        static const char* const kActions[] = {"stroke", "up", "down", "move"};
        int eventType = 0, action = 0;
        for (int i = 0; i < 5 && eventType == 0; ++i)
            if (in->CompareParameterString(0, kTypes[i], false)) eventType = i + 1;
        for (int i = 0; i < 4 && action == 0; ++i)
            if (in->CompareParameterString(1, kActions[i], false)) action = i + 1;
        const int code = Parameter(in, 2).GetValSint32();
        // the key and button names (parameters 2 and 3 as text) feed only the events the port drops; a cursor move
        // takes its x from parameter 2 and 0 for y, as the original does
        const int second = 0;
        std::uint32_t modifiers = 0;
        for (std::uint32_t id = 4; id <= 6; ++id) {
            cIGZVariant* value = in->GetParameter(id);
            if (!value) continue;
            cRZString word;
            value->GetValString(word);
            if (word.FindChars("con", 0, false) == 0) modifiers |= 2;
            else if (word.FindChars("shi", 0, false) == 0) modifiers |= 1;
            else if (word.FindChars("alt", 0, false) == 0) modifiers |= 4;
        }
        GenerateInputEvent(eventType, action, code, second, modifiers);
        return true;
    }
    case kMoveWindow: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        window->GZWinMoveTo(Parameter(in, 2).GetValSint32(), Parameter(in, 3).GetValSint32());
        out->SetStatusParameterValue(0);
        return true;
    }
    case kWaitForWindow:
        if (Parameter(in, 2).GetValBool()) {
            // waits as long as it takes: the game runs on in 100 ms delays until the window is there
            while (!FindWindow(in)) {
                if (!g_winHost) break;
                g_winHost->GameDelay(100, true);
            }
        } else if (!FindWindow(in)) {
            out->SetStatusParameterValue(1);
        }
        return true;
    case kMessageBox: {
        const cRZString text = StringParameter(in, 0), title = StringParameter(in, 1);
        const std::uint32_t style = Parameter(in, 2).GetValUint32();
        const bool flag = Parameter(in, 3).GetValBool();
        if (windowManager_) windowManager_->GZMsgBox(text, title, style, flag, 0);
        return true;
    }
    case kCreateWindow: {
        const std::uint32_t id = Parameter(in, 0).GetValUint32();
        const std::uint32_t parentId = Parameter(in, 1).GetValUint32();
        const std::uint32_t instance = Parameter(in, 2).GetValUint32();
        out->SetStatusParameterValue(2);
        cIGZWin* parent = mainWindow_;
        if (!parent) return true;
        if (parentId != 0) parent = parent->GetChildWindowFromIDRecursive(parentId);
        if (!parent || !g_winHost) return true;
        cIGZWin* window = g_winHost->CreateWindowFromScript(instance, parent, id);
        if (!window) return true;
        std::int32_t result = 0;
        if (in->CompareParameterString(kGZAnyParameterID, "Modal", false)) {
            result = std::int32_t(g_winHost->DoModalWin(window));
            if (!in->CompareParameterString(kGZAnyParameterID, "NoDestroy", false) && windowManager_)
                windowManager_->DestroyWindow(window);
        }
        cRZVariant value;
        value.SetValSint32(result);
        out->SetParameter(0, value);
        out->SetStatusParameterValue(0);
        window->Release();
        return true;
    }
    case kShowWindow: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        if (Parameter(in, 2).GetValBool()) window->ShowWindow();
        else window->HideWindow();
        out->SetStatusParameterValue(0);
        return true;
    }
    case kIsWindowPresent:
        out->SetStatusParameterValue(FindWindow(in) ? 0 : 2);
        return true;
    case kClickButton: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        void* raw = nullptr;
        if (!window->QueryInterface(gz::kGZIID_cIGZWinBtn, &raw) || !raw) return true;
        if (g_winHost) {
            // a left press and release at the button's center, sent to it through the window manager (slot 0x3c)
            g_winHost->SendMessageToWindow(window, kGZMsgMouseDownL, window->GetW() / 2, window->GetH() / 2);
            g_winHost->SendMessageToWindow(window, kGZMsgMouseUpL, window->GetW() / 2, window->GetH() / 2);
        }
        out->SetStatusParameterValue(0);
        static_cast<cIGZUnknown*>(raw)->Release();
        return true;
    }
    case kDestroyWindow: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        if (windowManager_) windowManager_->DestroyWindow(window);
        out->SetStatusParameterValue(0);
        return true;
    }
    case kSetWindowText: {
        cIGZWin* window = FindWindow(in);
        out->SetStatusParameterValue(2);
        if (!window) return true;
        const cRZString text = StringParameter(in, 2);
        window->SetCaption(text);
        out->SetStatusParameterValue(0);
        return true;
    }
    case kUnregisteredA:
    case kUnregisteredB:
        out->SetStatusParameterValue(2);
        return true;
    default:
        return true;
    }
}

}  // namespace sc4
