// The animation tick manager (SL::ATM()) on the native application: NativeAnimationTicks.cpp.
#pragma once

#include <cstdint>

class cIGZMessageServer2;
class cIGZMessageTarget2;
namespace sc4 { class cSC4AnimationTickManager; }

namespace native {

sc4::cSC4AnimationTickManager* AnimationTickManager();   // created on first use (GZCOM 0xa9c73857), not initialised
bool StartAnimationTicks();                               // Init: joins the framework (SL::ATM()), creates the tick message
void StopAnimationTicks();                                // Shutdown and Release: the next use makes a new one
void NoteFramePresented();                               // one frame went to the screen (the SC4_SIMDEBUG pace line counts them)
// DoAnimationTick (the region screen's GZPaint, the city frame), without the objects that the test names
std::uint32_t TickAnimation(bool (*skip)(cIGZMessageTarget2*) = nullptr);
// The windows (platform/MainSide.h, TicksWithoutCity), once in each frame of the simulation thread's mode.
void TickWindows();
// Called after each tick that reached the objects, on its thread, until StopAnimationTicks; null: nothing. For a decoration that must
// not change the city: one more object in the manager's hashed lists changes the order in which the others tick, and with it who draws
// which random number.
void CallAfterTicks(void (*call)());
cIGZMessageServer2* AnimationTickServerView();            // the manager seen as a message server (AddNotification = AddTickableObject)

}  // namespace native
