// The windows and the city's view in them, drawn (built-in mod "simthread", port): one way for an ordinary frame and for a dialog's
// (app/linux/game_main_linux.cpp). The picture may be drawn again (SetFreeDraw), so the first frame after a dialog starts from the dialog's
// last one and does not wait for the city.
#pragma once

#include "platform/CityLock.h"
#include "platform/TurnCause.h"
#include "sc4/Render3D.h"

namespace native {

// current: the city's renderer. free: the city may be let go while it is drawn. take: what the picture brings up to date first.
// The renderer with a picture of the city, else null: the mod off, no city, or one that went or came in the plot.
template <class Current, class Take, class Plot>
sc4::cSC43DRender* PlotWindows(Current&& current, bool free, Take&& take, Plot&& plot) {
    sc4::cSC43DRender* const render = platform::CityWorkerExists() ? current() : nullptr;
    const bool movers = render && render->Movers();
    if (movers) {
        render->SetFreeDraw(free);
        take(*render);
        if (render->AwaitsStep() && !platform::OwnsCityLock()) {   // after a load: what is on the screen stays until the first step's picture
            render->SetFreeDraw(false);
            return nullptr;
        }
    }
    plot();
    if (!movers || render != current()) return nullptr;
    render->SetFreeDraw(false);
    return render;
}

// What the main thread does with the whole city, taken by name between two frames that go by turns, left no picture that can be drawn again (a save
// draws the region's), or it was taken for one (causes): one is drawn before the city goes, as under a dialog, and the steps go on from it.
template <class Draw>
void PlotWhole(const sc4::cSC43DRender* render, std::uint32_t causes, Draw&& draw) {
    if (!platform::CityLockData().turnsAround || !render || render->AwaitsStep()) return;
    if (((causes | render->DrawingCauses()) & platform::kPictureCauses & ~platform::Bit(platform::TurnCause::Input)) == 0) return;
    const platform::CityExclusive picture("picture", true);
    draw();
}

}  // namespace native
