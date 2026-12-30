// The city's figures as the windows show them (OCB-P5): plain values of one moment, copied by the city's owner. A window's message
// handler or paint takes them from here and never reads the city.
#pragma once

#include <cstdint>
#include <iterator>
#include <string>

#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "render/scene/SceneLink.h"

namespace native {

// The demands of the RCI bars (app/NativeCityPanel.cpp).
inline constexpr std::uint32_t kShownDemands[] = {0x1010, 0x1020, 0x1030, 0x3110, 0x3120, 0x3320, 0x3130, 0x3330, 0x4200, 0x4300, 0x4400};

struct CityFigures {   // as it stands: no city
    bool city = false, simulator = false;   // there is one; the date, the speed and the pause are a simulator's
    bool established = false;   // it has its names: mayor mode
    std::string name, mayor;
    int day = 0, month = 0, year = 0, startYear = 0;
    std::uint32_t dateNumber = 0;
    int population = 0, mayorRating = 0;
    std::int64_t funds = 0;
    int speed = 0, cheetahFactor = 0;
    std::uint32_t paceMs = 0;
    bool paused = false, disaster = false, situation = false;
    bool held = false, saveDisabled = false;   // paused by anybody, a dialog or the view too; no save now
    int cellsX = 0, cellsZ = 0;   // its size: cells and metres
    float sizeX = 0.0f, sizeZ = 0.0f;
    bool target = false;   // the active situation has one, there
    float targetAt[3] = {};
    // what the vehicle, day / night and signs menus show
    bool situationIndicator = false, signsVisible = true;
    int visualTimeMode = 0;
    bool missions = false;   // there is a situation manager; the seconds are its active situation's
    struct Demand { float min = 0, max = 0, value = 0; } demands[std::size(kShownDemands)];
    float missionLimit = 0.0f, missionRemaining = 0.0f;
    // Realistic City: the workers without a job of those a job was searched for, by wealth, in per cent; -1 nobody searched for yet,
    // -2 the mod is off.
    int outOfWork[3] = {-2, -2, -2};
};

class ShownCity {
public:
    explicit ShownCity(void (*fill)(CityFigures&)) : fill_(fill) {}

    // One packet of one moment. Who owns the city gets this moment's, so a handler called by a change shows that change. Everyone else (a
    // paint that must not touch the city) gets the last published one: main thread only.
    CityFigures Take() {
        const platform::ShowScope city(false);
        return Now();
    }
    // A window's notification: Take once at its start; what the handler shows until its end is that packet. A notification inside it
    // takes a new one, which the outer one goes on with: it is the later.
    void BeginNotice() {
        held_.figures = Take();
        ++held_.depth;
    }
    void EndNotice() { --held_.depth; }
    // For the windows' getters. A handler that shows without a packet reads the live city here, and the check lists it.
    CityFigures Now() {
        if (platform::tShowing && held_.depth > 0) return held_.figures;
        if (platform::OwnsCityLock() && !platform::PaintsWithoutCity()) return Copy();
        if (!platform::OnMainThread()) platform::ThreadCheckFail("the shown city read off the main thread");
        published_.Acquire();
        return published_.Front();
    }
    // The end of a tick, by the city's owner, and of what the main thread does with the city (a tool, a pause, another city).
    void Publish() {
        const platform::ShowScope city(false);
        published_.Back() = Copy();
        published_.Publish();
    }

private:
    CityFigures Copy() const {
        CityFigures figures;
        fill_(figures);
        return figures;
    }

    struct Held {
        CityFigures figures;
        int depth;
    };
    static inline thread_local Held held_;
    void (*fill_)(CityFigures&);
    scene::PacketSlots<CityFigures> published_;
};

extern ShownCity g_shownCity;   // app/NativeView3DWinHost.cpp

}  // namespace native
