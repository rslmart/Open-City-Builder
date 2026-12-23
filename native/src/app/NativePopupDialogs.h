// Whether a modal dialog may open now, as the game's hosts answer it. The view (0x100785f64, 0x100781701, 0x100781732,
// 0x10078f1a2) and the advisor popups (0x10032f6dc, 0x10032f726) ask SC4GetPopupModalDialogsSafe and Enabled; nSC4UI's
// scripted dialogs (0x10030ba8f) ask only Enabled. A scripted run (modalDialogs false) has nobody to answer a dialog: it is
// never safe there.
#pragma once

#include "app/NativeWinMgr.h"
#include "sc4/CommandSystemSupport.h"
#include "sc4/MissingPluginDataReporter.h"   // SC4GetPopupModalDialogsEnabled

namespace native {

inline bool DialogsCanRun() { return ActiveWinMgr() && ActiveWinMgr()->modalDialogs; }
inline bool GamePopupDialogsSafe() { return DialogsCanRun() && sc4::SC4GetPopupModalDialogsSafe(); }
inline bool GamePopupDialogsEnabled() { return DialogsCanRun() && sc4::SC4GetPopupModalDialogsEnabled(); }

}  // namespace native
