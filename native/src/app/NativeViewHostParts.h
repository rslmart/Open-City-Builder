// The parts of the city view's and the advisor popups' hosts (NativeView3DWinHost.cpp) that need no city: here, apart from the
// rest of the application, a test can link them.
#pragma once
#include <cstdint>

#include "app/NativeWinMgr.h"
#include "app/ShownCity.h"
#include "gz/RZServices.h"
#include "gz/cIGZString.h"
#include "platform/ToolEvents.h"
#include "sc4/CommandSystemSupport.h"
#include "sc4/MissingPluginDataReporter.h"
#include "sc4/SC4Utilities.h"

namespace native {

// RZ::LM() vslot 0x128 with language 0: the utility of the game's language.
inline cIGZLanguageUtility* GameLanguageUtility() {
    cIGZLanguageManager* languages = RZ::LM();
    return languages ? languages->GetLanguageUtility(0) : nullptr;
}

// The utility's vslot 0x90: the number with the language's thousands separator.
inline void FormatLanguageNumber(std::int64_t value, cIGZString& out) {
    if (cIGZLanguageUtility* utility = GameLanguageUtility()) utility->MakeNumberString(value, out);
}

// The view (0x100785f64, 0x100781701, 0x100781732, 0x10078f1a2) and the advisor popups (0x10032f6dc, 0x10032f726) ask the same two
// functions; nSC4UI's dialogs (0x10030ba8f) ask only the second. A scripted run (modalDialogs false) has nobody to answer a dialog:
// it is never safe there.
template <class Host> class PopupEnabledHost : public Host {
public:
    bool PopupModalDialogsEnabled() override { return DialogsCanRun() && sc4::SC4GetPopupModalDialogsEnabled(); }

protected:
    static bool DialogsCanRun() { return ActiveWinMgr() && ActiveWinMgr()->modalDialogs; }
};
template <class Host> class PopupDialogsHost : public PopupEnabledHost<Host> {
public:
    bool PopupModalDialogsSafe() override { return this->DialogsCanRun() && sc4::SC4GetPopupModalDialogsSafe(); }
};

// What the vehicle, day / night and signs menus show and change. The city's owner asks the city. The main thread without it (built-in mod
// "simthread") shows the published value, and its change goes to the city behind the tools' events.
template <class Host> class MenuFlagsHost : public Host {
public:
    bool CitySituationIndicatorVisible() override { return platform::OwnsCityLock() ? LiveIndicator() : g_shownCity.Now().situationIndicator; }
    void SetCitySituationIndicatorVisible(bool visible) override {
        if (platform::OwnsCityLock()) return SetLiveIndicator(visible);
        platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = [this, visible] {
            SetLiveIndicator(visible);
            g_shownCity.Publish();
        }});
    }
    int VisualTimeMode() override { return platform::OwnsCityLock() ? LiveVisualTimeMode() : g_shownCity.Now().visualTimeMode; }
    bool SignsAndLabelsVisible() override { return platform::OwnsCityLock() ? LiveSignsAndLabels() : g_shownCity.Now().signsVisible; }

protected:
    virtual bool LiveIndicator() = 0;   // the city's owner's
    virtual void SetLiveIndicator(bool visible) = 0;
    virtual int LiveVisualTimeMode() = 0;
    virtual bool LiveSignsAndLabels() = 0;
};

// The toolbar's texts, in the game's language.
template <class Host> class ViewTextHost : public Host {
public:
    void FormatNumber(std::int64_t value, cIGZString& out) override { FormatLanguageNumber(value, out); }   // UpdatePopulation 0x100788036
    // UpdateBudget 0x10078882c, RenderCostIndicator 0x100791979
    void MakeMoneyString(std::int64_t value, cIGZString& out) override { sc4::SC4MakeMoneyString(value, out); }
    // UpdateSimulationClock (0x100787f42, Windows 0x007ea7b1): the language utility's vslot 0x50 with format 0, "1/1/00".
    void FormatDate(int day, int month, int year, cIGZString& out) override {
        if (cIGZLanguageUtility* utility = GameLanguageUtility())
            utility->MakeDateString(static_cast<std::uint32_t>(month), static_cast<std::uint32_t>(day), static_cast<std::uint32_t>(year), out,
                                    cIGZLanguageUtility::kDateNumeric);
    }
};

}  // namespace native
