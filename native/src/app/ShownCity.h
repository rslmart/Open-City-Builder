// The city's figures as the windows show them (OCB-P5): plain values of one moment, copied by the city's owner. A window's message
// handler or paint takes them from here and never reads the city.
#pragma once

#include <cstdint>
#include <string>

#include "app/CityInbox.h"
#include "platform/CityLock.h"
#include "render/scene/SceneLink.h"

namespace native {

struct CityFigures {   // as it stands: no city
    bool city = false, simulator = false;   // there is one; the date, the speed and the pause are a simulator's
    std::string name;
    int day = 0, month = 0, year = 0, startYear = 0;
    int population = 0, mayorRating = 0;
    std::int64_t funds = 0;
    int speed = 0, cheetahFactor = 0;
    std::uint32_t paceMs = 0;
    bool paused = false, disaster = false, situation = false;
};

class ShownCity {
public:
    explicit ShownCity(void (*fill)(CityFigures&)) : fill_(fill) {}

    // Who owns the city gets its figures of this moment, so a handler called by a change shows that change. Everyone else (a paint that
    // must not touch the city; later, the windows' handlers) gets those of the end of the city's last turn: main thread only.
    CityFigures Now() {
        if (platform::OwnsCityLock() && !PaintsWithoutCity()) return Copy();
        if (!platform::OnMainThread()) platform::ThreadCheckFail("the shown city read off the main thread");
        published_.Acquire();
        return published_.Front();
    }
    // The end of a turn of the city's, by its owner: a tick, and the main thread's own turn (a tool, a pause, another city).
    void Publish() {
        published_.Back() = Copy();
        published_.Publish();
    }

private:
    CityFigures Copy() const {
        const platform::ShowScope city(false);
        CityFigures figures;
        fill_(figures);
        return figures;
    }

    void (*fill_)(CityFigures&);
    scene::PacketSlots<CityFigures> published_;
};

extern ShownCity g_shownCity;   // app/NativeView3DWinHost.cpp

}  // namespace native
