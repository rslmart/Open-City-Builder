// Port (OCB-P5 N17): the name of an adviser or of a sim's work place, cut to fit a width of the font 0x68963c4c. That font is the main thread's: a name
// that the simulation thread writes (built-in mod "simthread") is cut at once too, with that thread's own copy of the font.
#pragma once
#include <cstdint>

#include "gz/WinCtrlFactory.h"
#include "gz/WinCtrlMgr.h"
#include "gz/WinFont.h"
#include "platform/ToolEvents.h"
#include "rz/cRZString.h"

namespace sc4 {

// Set by the application at its start: the simulation thread's font of a style (app/NativeFonts.h, CityFont). Null in the tests.
inline gz::IWinFont* (*gCityNameFont)(std::uint32_t styleId) = nullptr;

// RZ::WCM() SystemFont(0x68963c4c), FormatForEllipsis(name, DefaultText(0x5377be31), {0, 0, width, glyph height}, false); whole without a control manager.
inline void FitName(cIGZString& name, int width = 200) {
    gz::cIGZWinCtrlMgr* controls = gz::WinCtrlMgr();
    if (!controls) return;
    gz::IWinFont* font = gCityNameFont && platform::OnSimThread() ? gCityNameFont(0x68963c4c) : controls->SystemFont(0x68963c4c);
    if (!font) return;
    cRZString ellipsis;
    if (const cIGZString* e = controls->DefaultText(0x5377be31)) ellipsis.Copy(*e);
    font->FormatForEllipsis(name, ellipsis, cRZRect{0, 0, width, font->GlyphHeight()}, false);
}

}  // namespace sc4
