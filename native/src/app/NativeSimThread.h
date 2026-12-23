// The simulation thread (built-in mod "simthread", OCB-P5 slice 1): the city simulator ticks on its own thread under the city
// lock (platform/CityLock.h). The worker's view of the city: its gates (a simulator registered and not hidden-paused), the
// cadence rule (a tick at once while work is due, else at most one filler tick per tick period) and one framework tick.
#pragma once

class cIGZMessageTarget2;

namespace native {

// Once, after the renderer is chosen (rendererIsGL: the OpenGL driver runs, after any Vulkan fallback): decides whether the
// thread runs (platform::SimThreadModeFor), says so in the session log when the mod is on, and starts it.
void StartSimThread(bool rendererIsGL);

// The city view's tools (platform/ToolEvents.h), by the city's owner: what waits for them, and what the main thread may know of them.
void HandleToolEvents();
void PublishToolState();

// A listener or animation object of the main thread, also while the simulation thread does the city's work: the windows, their procedures,
// the city view's tools and what platform/MainSide.h marks. All others are the city's,
// and the window procedures that it marks so.
bool IsMainSide(cIGZMessageTarget2* target);

}  // namespace native
