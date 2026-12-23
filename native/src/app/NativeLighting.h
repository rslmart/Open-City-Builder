// The native ILightingHost: the game's own cSC4LightingManager running on the recovered terrain, the lighting exemplar and
// the four time-of-day colour maps of the game data.
#pragma once
#include "sc4/DrawContext.h"

namespace sc4 {
class cSTETerrain;
class cSC43DRender;
class cSC4Simulator;
class cSC4LightingManager;
class cSC424HourClock;
}  // namespace sc4

namespace native {

// Creates the manager for the renderer (IRender3DHost::CreateLightingManager); the renderer owns the returned view.
IS4LightingManager* CreateNativeLightingManager();
// The manager once the city's terrain exists: Init, noon, then light the whole terrain. Safe to call again.
void InitCityLighting(sc4::cSTETerrain* terrain, sc4::cSC43DRender* render, sc4::cSC4Simulator* simulator);
// Advances the 24-hour clock with real time and relights the terrain after a lighting change; call once per frame
// (built-in mod "simthread": the city's step does, on the simulation thread).
void TickLighting();
// cSC4View3DWin::UpdateAmbientLightLevel (i386 0x0051e134), on the clock's visual-minute message (0x44778233): the lighting
// manager's time of day from the clock's visual hour and minute, and a full redraw when the light changed.
void UpdateAmbientLightLevel();
// The city's renderer shut down: the manager and the city pointers go, the next city builds its own.
void ShutdownCityLighting();
// The city's 24-hour clock (a plain cSC424HourClock; null: fall back to the simulator's counters). Its visual time is the sun's.
void SetLightingClock(sc4::cSC424HourClock* clock);
sc4::cSC4LightingManager* LightingManager();
void NativeClockReport();           // the kit's `clock`: the city clock's game time and its pause counts
void NativeSetClockHour(int hour);   // the kit's `hour N`: the city clock jumps to the hour (SetHour, its messages included)
bool NativeClockTime(std::uint32_t& hour, std::uint32_t& minute);   // the city clock's game hour and minute (false without a clock)
int NativeClockHour();               // the city clock's hour (-1 without a clock)
// The day / night menu (cSC4View3DWin::DoDayNightMenu through the host): the clock's visual time mode (0 cycle, 1 day, 2 night; -1 keeps it).
void SetCityDayNightMode(int mode);
void ApplyDayNightPreference();   // DoPostCityInit: the clock's visual time mode from preference byte 0
int NativeVisualTimeMode();   // the clock's visual time mode (SL::sp24HourClock vslot 0x30; 0 without a clock)

}  // namespace native
