// SC4GamePause's services on the native build (sc4/AutoHelpers.h GamePauseServices). The original (i386 0x000248cc) looks each
// one up when it runs: the graphic system (PauseDraw / UnpauseDraw), the animation tick manager (PauseAnimationSystem), the
// simulator (HiddenPause / HiddenResume) and the app's city's 24-hour clock (HiddenPause). Installed with the app's services.
#pragma once

#include "app/InputQueue.h"

union SDL_Event;

namespace native {

// The city view's input queue (built-in mod "simthread"); empty while the mod is off. FlushInputMessageQueue clears it too.
InputQueue<SDL_Event>& HeldInput();
// The city view goes: what the player did in the city is not for what comes after it. The focus of the game's window and the keys' releases stay.
void DropHeldInput();
// SDL's modifier keys (SDL_Keymod): until an event of that queue is finished (platform/ToolEvents.h), as they were when it arrived; else as now.
std::uint16_t InputMods();

void InstallGamePauseServices();
// cGZGraphicSystem's draw pause (+0x64, i386 IsDrawPaused 0x0043146c): while it is held the frame does not draw the windows.
bool GraphicsDrawPaused();

}  // namespace native
