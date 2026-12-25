// What the vehicle, day / night and signs menus show and the panel buttons ask, a part of the city view's host (app/NativeView3DWinHost.cpp).
#pragma once

#include "app/ShownCity.h"
#include "platform/CityLock.h"

namespace native {

// The city's owner asks the city. The main thread without it (built-in mod "simthread") gets the published values, which the view corrects
// behind the clicks and keys that wait (cSC4View3DWin::AskMenuToggle). The city's owner alone changes them.
template <class Host> class MenuFlagsHost : public Host {
public:
    bool CitySituationIndicatorVisible() override { return platform::OwnsCityLock() ? LiveIndicator() : g_shownCity.Now().situationIndicator; }
    int VisualTimeMode() override { return platform::OwnsCityLock() ? LiveVisualTimeMode() : g_shownCity.Now().visualTimeMode; }
    bool SignsAndLabelsVisible() override { return platform::OwnsCityLock() ? LiveSignsAndLabels() : g_shownCity.Now().signsVisible; }

    bool CanInvokeZoningTool() override { return platform::OwnsCityLock() ? LiveEstablished() : g_shownCity.Now().established; }   // SL::spCity vslot 0xb0: GetEstablished

protected:
    virtual bool LiveIndicator() = 0;   // the city's owner's
    virtual int LiveVisualTimeMode() = 0;
    virtual bool LiveSignsAndLabels() = 0;
    virtual bool LiveEstablished() = 0;
};

}  // namespace native
