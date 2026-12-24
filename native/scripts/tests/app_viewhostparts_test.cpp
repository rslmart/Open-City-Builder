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
// the city behind the menus' flags, and the slots of IView3DWinHost the flags' part fills
struct City {
    bool indicator = false, signs = true;
    int timeMode = 0;
} g_city;
struct FlagSeam {
    virtual ~FlagSeam() = default;
    virtual bool CitySituationIndicatorVisible() = 0;
    virtual void SetCitySituationIndicatorVisible(bool visible) = 0;
    virtual int VisualTimeMode() = 0;
    virtual bool SignsAndLabelsVisible() = 0;
    virtual void SignsToggleSent() = 0;
};
struct Flags final : native::MenuFlagsHost<FlagSeam> {
    bool LiveIndicator() override { return g_city.indicator; }
    void SetLiveIndicator(bool visible) override { g_city.indicator = visible; }
    int LiveVisualTimeMode() override { return g_city.timeMode; }
    bool LiveSignsAndLabels() override { return g_city.signs; }
};
// A simulation thread that takes none of the main thread's events: they stay until a turn.
struct IdleWorker final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    void HandleToolEvents() override {
        if (platform::OnMainThread()) platform::ToolEventQueue().Drain([](const auto&) { return true; }, [](const platform::ToolEvent& e) { e.call(); });
    }
};
}  // namespace
native::ShownCity native::g_shownCity([](native::CityFigures& out) {
    out.situationIndicator = g_city.indicator;
    out.signsVisible = g_city.signs;
    out.visualTimeMode = g_city.timeMode;
});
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

    {   // the menus' flags: the city's owner asks the city; without it the published values show, and a change is queued for the city
        Flags flags;
        platform::MarkMainThread();
        IdleWorker worker;
        platform::CityStartWorker(platform::SimThreadMode::Normal, &worker);
        g_city = {true, false, 2};
        native::g_shownCity.Publish();
        g_city = {false, true, 1};   // the city since then
        CHECK(!flags.CitySituationIndicatorVisible() && flags.SignsAndLabelsVisible() && flags.VisualTimeMode() == 1);
        {
            const platform::CityReleaseWindow free;
            CHECK(flags.CitySituationIndicatorVisible() && !flags.SignsAndLabelsVisible() && flags.VisualTimeMode() == 2);
            flags.SetCitySituationIndicatorVisible(true);
            CHECK(!g_city.indicator && !platform::ToolEventQueue().Empty());
        }
        worker.HandleToolEvents();
        CHECK(g_city.indicator);
        {
            const platform::CityReleaseWindow free;
            CHECK(flags.CitySituationIndicatorVisible() && flags.VisualTimeMode() == 1);   // published again by the change
        }
        flags.SetCitySituationIndicatorVisible(false);   // with the city: at once
        CHECK(!g_city.indicator && platform::ToolEventQueue().Empty());
        g_city = {false, true, 0};
        native::g_shownCity.Publish();
        {   // asked for and not published yet: the button shows what was asked, a palette opened again too, and a second click asks the reverse
            const platform::CityReleaseWindow free;
            flags.SetCitySituationIndicatorVisible(true);
            const auto toggleSigns = [&] {   // the view's command, then what the view tells the host
                platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = [] { g_city.signs = !g_city.signs; }});
                flags.SignsToggleSent();
            };
            toggleSigns();
            CHECK(flags.CitySituationIndicatorVisible() && !flags.SignsAndLabelsVisible());
            toggleSigns();
            CHECK(flags.SignsAndLabelsVisible());
        }
        worker.HandleToolEvents();
        CHECK(g_city.indicator && g_city.signs);
        {
            const platform::CityReleaseWindow free;
            flags.SetCitySituationIndicatorVisible(false);
        }
        platform::ToolEventQueue().Drop();   // the city view goes (with the city): nothing stays asked for
        {
            const platform::CityReleaseWindow free;
            CHECK(flags.CitySituationIndicatorVisible());
        }
        platform::CityShutdownRelease();
    }

    g_languages->Release();
    std::printf(failures ? "FAILED\n" : "app_viewhostparts ok\n");
    return failures ? 1 : 0;
}
