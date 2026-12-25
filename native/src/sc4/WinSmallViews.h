// Three tiny windows of the city UI:
//  * cSC4WinGameDelay (0x10003aa12..0x10003ab60): an invisible window that ends itself after N paints or N milliseconds. It tells
//    the window manager "dialog finished" (EndDialog, code 0xf) through the manager's slot 9 (+0x48).
//  * cSC4WinGenTransparent (0x1004640a6..0x10046413c): a cGZWinGen that only counts as hit where one of its visible children is.
//  * cSC4WinRegion3DView moved to WinRegion3DView.h (included below for the callers of this header).
#pragma once
#include "gz/DrawContext.h"
#include "gz/Win.h"
#include "gz/WinGen.h"
#include "rz/cRZTimer.h"
#include "sc4/WinRegion3DView.h"

namespace sc4 {

constexpr std::uint32_t kWinGameDelayEndCode = 0xf;   // EndDialog code sent to the window manager

class cSC4WinGameDelay : public cGZWin {
public:
    enum DelayType : std::uint32_t { kDelayMilliseconds = 0, kDelayPaints = 1 };   // +0x150 (0 = timer, non-zero = paint counter)
    cSC4WinGameDelay(std::uint32_t delay, DelayType type, cIGZWinMgr* mgr);   // @ 0x10003aa12
    ~cSC4WinGameDelay() override = default;                                    // @ 0x10003ab18 / 0x10003ab60

    bool Init() override;       // @ 0x10003aa80
    bool GZPaint() override;    // @ 0x10003aac0

private:
    DelayType type_;                      // +0x150
    cRZTimer timer_{cRZTimer::kMilliseconds};   // +0x158
    std::uint32_t delay_;                 // +0x170
    std::int32_t counter_;                // +0x174: paints left
};

// GOG Windows 0x005f9140 SC4GameDelay: the game runs on for `delay` milliseconds (`timed`) or `delay` paints inside a modal
// cSC4WinGameDelay (the window manager's DoModalWin), which then shuts down.
void SC4GameDelay(int delay, bool timed);

class cSC4WinGenTransparent : public gz::cGZWinGen {
public:
    explicit cSC4WinGenTransparent(cIGZWinMgr* mgr) : gz::cGZWinGen(mgr) {}   // @ 0x1004640a6
    ~cSC4WinGenTransparent() override = default;                           // @ 0x1004640d4 / 0x1004640f6
    bool IsPointInWindowWindowCoordinates(int x, int y) const override;    // @ 0x10046413c
    bool InputFree(const cGZMessage& message) const override { return GenInputFree(message); }   // port
    bool KeyFree(const cGZMessage& message) const override { return GenKeyFree(message); }       // port
};

}  // namespace sc4
