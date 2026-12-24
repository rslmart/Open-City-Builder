// SC4GamePause's services on the native build (sc4/AutoHelpers.h GamePauseServices). The original (i386 0x000248cc) looks each
// one up when it runs: the graphic system (PauseDraw / UnpauseDraw), the animation tick manager (PauseAnimationSystem), the
// simulator (HiddenPause / HiddenResume) and the app's city's 24-hour clock (HiddenPause). Installed with the app's services.
#pragma once

namespace native {

void InstallGamePauseServices();
// cGZGraphicSystem's draw pause (+0x64, i386 IsDrawPaused 0x0043146c): while it is held the frame does not draw the windows.
bool GraphicsDrawPaused();

}  // namespace native
