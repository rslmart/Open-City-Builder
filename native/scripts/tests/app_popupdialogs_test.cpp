// Whether the game's hosts let a dialog open (app/NativePopupDialogs.h): a held mouse button, a dialog that is already up or
// a locked city makes it unsafe, the game's switch turns dialogs off, and a scripted run has none whatever the game says.
#include <cstdio>

#include "app/NativePopupDialogs.h"
#include "gz/RZServices.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
bool g_safe = true, g_enabled = true;   // the game's own answers
}  // namespace
cIGZMessageServer* RZ::MS() { return nullptr; }
IMessageServerFramework* GetMessageServerFramework() { return nullptr; }
bool sc4::SC4GetPopupModalDialogsSafe() { return g_safe; }   // its rules: sc4_commandsupport
bool sc4::SC4GetPopupModalDialogsEnabled() { return g_enabled; }

int main() {
    CHECK(!native::GamePopupDialogsSafe() && !native::GamePopupDialogsEnabled());   // no window manager yet
    {
        native::WinMgr manager;
        native::SetActiveWinMgr(&manager);
        CHECK(!native::GamePopupDialogsSafe() && !native::GamePopupDialogsEnabled());   // a scripted run
        manager.modalDialogs = true;
        CHECK(native::GamePopupDialogsSafe() && native::GamePopupDialogsEnabled());
        g_safe = false;
        CHECK(!native::GamePopupDialogsSafe() && native::GamePopupDialogsEnabled());
        g_safe = true;
        g_enabled = false;
        CHECK(native::GamePopupDialogsSafe() && !native::GamePopupDialogsEnabled());
        native::SetActiveWinMgr(nullptr);
    }
    std::printf(failures ? "FAILED\n" : "app_popupdialogs ok\n");
    return failures ? 1 : 0;
}
