// The zoning tool on the native application: the services of the recovered cSC4ViewInputControlZone and of
// cSC4ZoneManager::PlaceZone (funds, lots, occupants, terrain, the drag highlight) over the loaded city.
#pragma once
#include <cstdint>

class cISC4City;
class cIGZMessageTarget2;
namespace sc4 { class cSC4View3DWin; class cSC43DRender; class cSC4ViewInputControl; }

namespace native {

// Installs the hosts for the loaded city and puts the zone overlay on the renderer.
void InstallZoneTool(sc4::cSC4View3DWin& view, cISC4City* city, sc4::cSC43DRender& render);
// A zoning tool for zone type `type` (0 = de-zone, 1..9 R/C/I, 14 = landfill), one reference.
sc4::cSC4ViewInputControl* CreateZoneTool(int type);
// A window's animation timer that the port pumps itself (the budget panel's), all of it the main thread's and without the city: call once a frame with the
// elapsed milliseconds.
void PumpToolTicks(int elapsedMs);
void StartToolTick(cIGZMessageTarget2* target, std::uint32_t interval);
void StopToolTick(cIGZMessageTarget2* target, std::uint32_t interval = 0xffffffffu);   // 0xffffffff: whatever its interval
// The same for the tools, which need the city alone: pumped in the frame, or with the simulation thread in the city's step. With that thread
// also for the data view and the mini map, which make there of the city what their windows show, without the city.
void StartStepTick(cIGZMessageTarget2* target, std::uint32_t interval);
void StopStepTick(cIGZMessageTarget2* target, std::uint32_t interval = 0xffffffffu);
void PumpStepTicks(int elapsedMs);
// Kit verb `zonerect TYPE X0 Z0 X1 Z1`: a zoning tool of that type places the inclusive cell rectangle as its mouse-up does
// (cSC4ViewInputControlZone::PlaceZone on the selected area; no input events, no sound).
void NativeZoneRect(int type, int x0, int z0, int x1, int z1);
void NativeZoneAlpha(int alpha);   // the kit's `zonealpha N`: SetZoneDisplayAlpha(N) as a data view's 0x4a0b47e6 would (-1: the default)

}  // namespace native
