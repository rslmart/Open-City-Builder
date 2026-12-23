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
    virtual void FormatNumber(std::int64_t value, cIGZString& out) = 0;
    virtual void MakeMoneyString(std::int64_t value, cIGZString& out) = 0;
};
// what the game installs at boot (NativeBudgetUi.cpp): the utility of the game's language
struct Formatter final : sc4::ILanguageFormatter {
    void FormatMoney(std::int64_t value, cIGZString& out, const cRZString& symbol) override { g_languages->GetLanguageUtility(0)->MakeMoneyString(value, out, &symbol); }
    void FormatMoney(double, cIGZString&, const cIGZString&, const cRZString&) override {}
    void FormatNumber(std::int64_t, cRZString&) override {}
};
struct PopupSeam {   // IView3DWinHost and IAdvisorPopupTrackerHost
    virtual ~PopupSeam() = default;
    virtual bool PopupModalDialogsSafe() = 0;
    virtual bool PopupModalDialogsEnabled() = 0;
};
struct UiSeam {   // nSC4UI::INSC4UIHost, whose dialogs (the budget failure's among them) ask only this
    virtual ~UiSeam() = default;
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

    // the population, the treasury and the cost at the cursor: English, then German
    Formatter formatter;
    sc4::SetLanguageFormatter(&formatter);
    host.FormatNumber(1234567, text);
    CHECK(shows("1,234,567"));
    host.MakeMoneyString(-1290385, text);
    CHECK(shows("-\xc2\xa7" "1,290,385"));
    CHECK(g_languages->SetCurrentLanguage(4));
    host.FormatNumber(1234567, text);
    CHECK(shows("1.234.567"));
    host.MakeMoneyString(1290385, text);
    CHECK(std::strstr(text.ToChar(), "1.290.385") && std::strstr(text.ToChar(), "\xc2\xa7"));
    CHECK(g_languages->SetCurrentLanguage(1));

    // Dialogs: a held mouse button, a dialog that is already up or a locked city makes it unsafe, the game's switch turns them
    // off, and a scripted run has none whatever the game says.
    native::PopupDialogsHost<PopupSeam> popups;
    native::PopupEnabledHost<UiSeam> ui;
    CHECK(!popups.PopupModalDialogsSafe() && !popups.PopupModalDialogsEnabled());   // no window manager yet
    {
        native::WinMgr manager;
        native::SetActiveWinMgr(&manager);
        CHECK(!popups.PopupModalDialogsSafe() && !popups.PopupModalDialogsEnabled());
        manager.modalDialogs = true;
        CHECK(popups.PopupModalDialogsSafe() && popups.PopupModalDialogsEnabled() && ui.PopupModalDialogsEnabled());
        g_safe = false;
        CHECK(!popups.PopupModalDialogsSafe() && popups.PopupModalDialogsEnabled());
        g_safe = true;
        g_enabled = false;
        CHECK(popups.PopupModalDialogsSafe() && !popups.PopupModalDialogsEnabled() && !ui.PopupModalDialogsEnabled());
        native::SetActiveWinMgr(nullptr);
    }

    g_languages->Release();
    std::printf(failures ? "FAILED\n" : "app_viewhostparts ok\n");
    return failures ? 1 : 0;
}
