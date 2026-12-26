#include "sc4/EdgeReconcileDialogs.h"

#include "gz/WinBtn.h"

namespace sc4 {

namespace {
std::uint32_t ScriptOf(EdgeReconcileDialog kind) {
    switch (kind) {
        case EdgeReconcileDialog::kNoMismatch: return 0x0a4d0c43;
        case EdgeReconcileDialog::kMismatch: return 0x8a4d0a17;
        case EdgeReconcileDialog::kDamage: return 0xca4d0b22;
    }
    return 0;
}
}  // namespace

cSTEEdgeReconcileDialog::cSTEEdgeReconcileDialog(EdgeReconcileDialog kind)
    : cSC4DialogWinProcBase(ScriptOf(kind), kWindowId), kind_(kind) {}

// The no-mismatch dialog only ends on yes (its OK); the other two on yes or no. The mismatch box is read as the button is
// pressed (the original reads it after the popup, before the window goes; the box cannot change in between).
bool cSTEEdgeReconcileDialog::GZOnButtonActivate(std::uint32_t id) {
    if (id != kYes && (id != kNo || kind_ == EdgeReconcileDialog::kNoMismatch)) return false;
    if (kind_ == EdgeReconcileDialog::kMismatch) {
        if (gz::cIGZWinBtn* box = GetBtnControl(kCheckEdgesBox)) {   // borrowed
            boxSeen_ = true;
            boxChecked_ = box->IsChecked();
        }
    }
    EndDialog(id);
    return true;
}

bool cSTEEdgeReconcileDialog::DoDialog(cIGZWin* appWindow, std::uint8_t* preferences, void (*savePreferences)()) {
    if (!appWindow) return false;
    AddRef();
    // Windows 0x734fe0 / 0x734e10 / 0x735120: the window with the focus is remembered and gets it back when the box ends (Display
    // gives it to the desktop), else the arrow keys no longer reach the city.
    cIGZWinMgr* windows = appWindow->GetWindowManager();
    cIGZWin* focus = windows->GZGetFocus();
    if (focus) focus->AddRef();
    const bool yes = Display(appWindow) == kYes;
    if (focus) {
        if (windows->IsWindowValid(focus)) windows->GZSetFocus(focus);
        focus->Release();
    }
    if (kind_ == EdgeReconcileDialog::kMismatch && boxSeen_ && preferences) {
        const std::uint8_t before = preferences[kPreferenceCheckEdges];
        preferences[kPreferenceCheckEdges] = boxChecked_ ? 0 : 1;
        if (before != preferences[kPreferenceCheckEdges] && savePreferences) savePreferences();
    }
    Release();
    return yes;
}

}  // namespace sc4
