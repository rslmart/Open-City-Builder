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
// DoAnimationTick (the region screen's GZPaint, the city frame), without the objects that the test names; TickAnimationOnly: with those
std::uint32_t TickAnimation(bool (*skip)(cIGZMessageTarget2*) = nullptr);
void TickAnimationOnly(bool (*pick)(cIGZMessageTarget2*));
bool AnimatesAny(bool (*pick)(cIGZMessageTarget2*));   // TickAnimationOnly would tick one
// The windows that need no city for it (platform/MainSide.h, TicksWithoutCity), once in each frame of the simulation thread's mode; city:
// this frame has a turn. WindowTickWaits: one that is due does need the city this time, and the last pass had none.
void TickWindows(bool city);
bool WindowTickWaits();
cIGZMessageServer2* AnimationTickServerView();            // the manager seen as a message server (AddNotification = AddTickableObject)

}  // namespace native
