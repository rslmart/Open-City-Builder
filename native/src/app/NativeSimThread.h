// The simulation thread (built-in mod "simthread", OCB-P5 slice 1): the city simulator ticks on its own thread under the city
// lock (platform/CityLock.h). The worker's view of the city: its gates (a simulator registered and not hidden-paused), the
// cadence rule (a tick at once while work is due, else at most one filler tick per tick period) and one framework tick.
#pragma once

#include <string>

class cIGZMessageTarget2;
struct cGZMessage;
namespace sc4 { class cSC4View3DWin; }

namespace native {
class WinMgr;

// Once, after the renderer is chosen (rendererIsGL: the OpenGL driver runs, after any Vulkan fallback): decides whether the
// thread runs (platform::SimThreadModeFor), says so in the session log when the mod is on, and starts it.
// cityServices: the main loop's services that go with the city's step, beside the sound.
void StartSimThread(bool rendererIsGL, void (*cityServices)());

// The city view's tools (platform/ToolEvents.h), by the city's owner: what waits for them, and what the main thread may know of them.
void HandleToolEvents();
void PublishToolState();

// Why the oldest input cannot be handled now, the main thread: empty, it can. kWaitsForEarlier: the one before it is not finished
// (WinMgr::InputMayGo), which is no reason to take the city. Any other answer, only without the city, is the name to take it under
// (platform/LeftAllowed.h). `message`: the mouse's or a key's in ProcessMouseMessage's form; type 0, another. Before it goes what was posted earlier.
inline constexpr const char* kWaitsForEarlier = "earlier";
// A click for a zoomed or turned view whose picture is still to come (cSC4View3DWin::PressWaits), with the city and without it. That picture comes
// from a step: no reason to take the city either. waitedMs: since the event came.
inline constexpr const char* kWaitsForView = "view";
std::string WhyHeld(WinMgr& mgr, sc4::cSC4View3DWin* view, const cGZMessage& message, double waitedMs = 0.0);

// A listener or animation object of the main thread, also while the simulation thread does the city's work: the windows, their procedures,
// the city view's tools and what platform/MainSide.h marks. All others are the city's,
// and the window procedures that it marks so.
bool IsMainSide(cIGZMessageTarget2* target);
// Those of them whose animation tick is the main thread's too: not the tools', which are ticked in the city's step. The messages to a tool
// wait for the main thread all the same.
bool TicksOnMain(cIGZMessageTarget2* target);
// ... and those of these that are ticked in turns only: not the windows that need no city for it (platform/MainSide.h, TicksWithoutCity).
bool TicksInTurns(cIGZMessageTarget2* target);
// The main thread, once a frame: where the city view's windows are, for the dispatch and mission arrows in the next step's picture, which
// avoid them (app/NativeDispatchVehicleView.cpp).
void PublishDispatchWindows();

}  // namespace native
