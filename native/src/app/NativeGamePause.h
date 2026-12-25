// SC4GamePause's services on the native build (sc4/AutoHelpers.h GamePauseServices). The original (i386 0x000248cc) looks each
// one up when it runs: the graphic system (PauseDraw / UnpauseDraw), the animation tick manager (PauseAnimationSystem), the
// simulator (HiddenPause / HiddenResume) and the app's city's 24-hour clock (HiddenPause). Installed with the app's services.
#pragma once

#include "app/InputQueue.h"

union SDL_Event;

namespace native {

// The city view's input queue (built-in mod "simthread"); empty while the mod is off. FlushInputMessageQueue clears it too.
InputQueue<SDL_Event>& HeldInput();
bool InputHeld();   // whether it has any; for a caller that needs no SDL
void DropInputForPicture();   // the city view goes: a press that waits for its picture, and what the player did after it, is not for what comes next
// SDL's modifier keys (SDL_Keymod): while an event of that queue is handled, as they were when it arrived; else as they are now.
std::uint16_t InputMods();

void InstallGamePauseServices();
// cGZGraphicSystem's draw pause (+0x64, i386 IsDrawPaused 0x0043146c): while it is held the frame does not draw the windows.
bool GraphicsDrawPaused();

}  // namespace native
