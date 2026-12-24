// The simulation thread (built-in mod "simthread", OCB-P5 slice 1): the city simulator ticks on its own thread under the city
// lock (platform/CityLock.h). The worker's view of the city: its gates (a simulator registered and not hidden-paused), the
// cadence rule (a tick at once while work is due, else at most one filler tick per tick period) and one framework tick.
#pragma once

#include <functional>
#include <string>

class cIGZMessageTarget2;
struct cGZMessage;
namespace gz { class cGZWinMgrBase; }
namespace sc4 { class cSC4View3DWin; }

namespace native {

// Once, after the renderer is chosen (rendererIsGL: the OpenGL driver runs, after any Vulkan fallback): decides whether the
// thread runs (platform::SimThreadModeFor), says so in the session log when the mod is on, and starts it.
// cityServices: the main loop's services that go with the city's step, beside the sound.
void StartSimThread(bool rendererIsGL, void (*cityServices)());

// The city view's tools (platform/ToolEvents.h), by the city's owner: what waits for them, and what the main thread may know of them.
void HandleToolEvents();
void PublishToolState();

// The order of input (platform/ToolEvents.h), the main thread. Why a mouse or key message, in ProcessMouseMessage's form, cannot be handled
// now without the city: empty, it can. kWaitsForEarlier: only because an earlier input is not finished, which is no reason to take the city;
// any other answer is the name to take it under (platform/LeftAllowed.h). `pumpFree` hands on what was posted before (WinMgr::PumpFree).
inline constexpr const char* kWaitsForEarlier = "earlier";
std::string WhyHeld(gz::cGZWinMgrBase& mgr, sc4::cSC4View3DWin& view, const cGZMessage& message, const std::function<bool()>& pumpFree);
// ... with the city: whether the next held event may be handled. Under an open dialog all is its input, and its answer finishes what is earlier.
bool HeldMayGo(const gz::cGZWinMgrBase& mgr);

// A listener or animation object of the main thread, also while the simulation thread does the city's work: the windows, their procedures,
// the city view's tools and what platform/MainSide.h marks. All others are the city's,
// and the window procedures that it marks so.
bool IsMainSide(cIGZMessageTarget2* target);
// Those of them that are ticked in turns only: not the windows that need no city for it (platform/MainSide.h, TicksWithoutCity).
bool TicksInTurns(cIGZMessageTarget2* target);
// The main thread, once a frame: where the city view's windows are, for the dispatch and mission arrows in the next step's picture, which
// avoid them (app/NativeDispatchVehicleView.cpp).
void PublishDispatchWindows();

}  // namespace native
