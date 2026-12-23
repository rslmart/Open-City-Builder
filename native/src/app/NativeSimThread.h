// The simulation thread (built-in mod "simthread", OCB-P5 slice 1): the city simulator ticks on its own thread under the city
// lock (platform/CityLock.h). The worker's view of the city: its gates (a simulator registered and not hidden-paused), the
// cadence rule (a tick at once while work is due, else at most one filler tick per tick period) and one framework tick.
#pragma once

namespace native {

// Once, after the renderer is chosen (rendererIsGL: the OpenGL driver runs, after any Vulkan fallback): decides whether the
// thread runs (platform::SimThreadModeFor), says so in the session log when the mod is on, and starts it.
void StartSimThread(bool rendererIsGL);

}  // namespace native
