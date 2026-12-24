// What the vehicle, day / night and signs menus show and change, a part of the city view's host (app/NativeView3DWinHost.cpp).
#pragma once

#include "app/ShownCity.h"
#include "platform/ToolEvents.h"

namespace native {

// The city's owner asks the city. The main thread without it (built-in mod "simthread") gets the published values, which the view corrects
// behind the clicks and keys that wait (cSC4View3DWin::AskMenuToggle), and its change goes to the city as a call.
template <class Host> class MenuFlagsHost : public Host {
public:
    bool CitySituationIndicatorVisible() override { return platform::OwnsCityLock() ? LiveIndicator() : g_shownCity.Now().situationIndicator; }
    void SetCitySituationIndicatorVisible(bool visible) override {
        if (platform::OwnsCityLock()) return SetLiveIndicator(visible);
        platform::CityCall([this, visible] { SetLiveIndicator(visible); });
    }
    int VisualTimeMode() override { return platform::OwnsCityLock() ? LiveVisualTimeMode() : g_shownCity.Now().visualTimeMode; }
    bool SignsAndLabelsVisible() override { return platform::OwnsCityLock() ? LiveSignsAndLabels() : g_shownCity.Now().signsVisible; }

protected:
    virtual bool LiveIndicator() = 0;   // the city's owner's
    virtual void SetLiveIndicator(bool visible) = 0;
    virtual int LiveVisualTimeMode() = 0;
    virtual bool LiveSignsAndLabels() = 0;
};

}  // namespace native
