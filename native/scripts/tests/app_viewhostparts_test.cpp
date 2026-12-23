// The parts of the city view's native host that need no city (app/NativeViewHostParts.h): the toolbar's texts follow the
// game's language, and a dialog opens only when the game allows one.
#include <cstdio>
#include <cstring>

#include "app/NativeViewHostParts.h"
#include "rz/cRZString.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
cRZLanguageManager* g_languages = nullptr;
bool g_safe = true, g_enabled = true;   // the game's own answers

// the slots of IView3DWinHost the parts fill
struct Seam {
    virtual ~Seam() = default;
    virtual void FormatDate(int day, int month, int year, cIGZString& out) = 0;
};
struct PopupSeam {   // IView3DWinHost and IAdvisorPopupTrackerHost
    virtual ~PopupSeam() = default;
    virtual bool PopupModalDialogsSafe() = 0;
    virtual bool PopupModalDialogsEnabled() = 0;
};
}  // namespace
cIGZLanguageManager* RZ::LM() { return g_languages; }
cIGZMessageServer* RZ::MS() { return nullptr; }
IMessageServerFramework* GetMessageServerFramework() { return nullptr; }
bool sc4::SC4GetPopupModalDialogsSafe() { return g_safe; }   // its rules: sc4_commandsupport
bool sc4::SC4GetPopupModalDialogsEnabled() { return g_enabled; }

int main() {
    g_languages = new cRZLanguageManager;
    g_languages->AddRef();
    CHECK(g_languages->SetCurrentLanguage(1));
    native::ViewTextHost<Seam> host;
    cRZString text;
    auto shows = [&](const char* expected) { return std::strcmp(text.ToChar(), expected) == 0; };

    // the date of a new city: day 1, month 1, year 0 (German puts the day first, with dots)
    host.FormatDate(1, 1, 0, text);
    CHECK(shows("1/1/00"));
    host.FormatDate(25, 3, 7, text);
    CHECK(shows("3/25/07"));
    CHECK(g_languages->SetCurrentLanguage(4));
    host.FormatDate(1, 1, 0, text);
    CHECK(shows("1.1.00"));
    CHECK(g_languages->SetCurrentLanguage(1));

    // Dialogs: a held mouse button, a dialog that is already up or a locked city makes it unsafe, the game's switch turns them
    // off, and a scripted run has none whatever the game says.
    native::PopupDialogsHost<PopupSeam> popups;
    CHECK(!popups.PopupModalDialogsSafe() && !popups.PopupModalDialogsEnabled());   // no window manager yet
    {
        native::WinMgr manager;
        native::SetActiveWinMgr(&manager);
        CHECK(!popups.PopupModalDialogsSafe() && !popups.PopupModalDialogsEnabled());
        manager.modalDialogs = true;
        CHECK(popups.PopupModalDialogsSafe() && popups.PopupModalDialogsEnabled());
        g_safe = false;
        CHECK(!popups.PopupModalDialogsSafe() && popups.PopupModalDialogsEnabled());
        g_safe = true;
        g_enabled = false;
        CHECK(popups.PopupModalDialogsSafe() && !popups.PopupModalDialogsEnabled());
        native::SetActiveWinMgr(nullptr);
    }

    g_languages->Release();
    std::printf(failures ? "FAILED\n" : "app_viewhostparts ok\n");
    return failures ? 1 : 0;
}
