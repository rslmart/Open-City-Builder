// NativeWinMgr — the platform half of the window manager (cGZWinMgrBase supplies everything else). The original's W32 manager
// turns raw window-system messages into cGZMessages and runs the modal loop; this one does the same for the Cocoa event pump.
// Not game code: there is no recovered counterpart on macOS.
#pragma once
#include <cstdint>
#include <map>
#include <vector>
#include <functional>

#include "gz/WinMgrBase.h"
#include "gz/cGZMessageServer.h"
#include "platform/InputKeys.h"
#include "platform/Painting.h"

namespace native {

class WinMgr final : public gz::cGZWinMgrBase, private gz::IWinMgrBaseHost {
public:
    WinMgr();
    ~WinMgr() override;

    void PostWinMessage(std::uint32_t type, std::uint64_t p1, std::uint64_t p2, std::uint64_t p3) override;
    std::uint64_t RunModalLoop(cIGZWin* window, cIGZFrameWork* framework, std::uint32_t noResult, std::uint32_t abortCode) override;
    // A held request (below) ends with this run: the one that answered it, or one asked while the dialog closes, does not end
    // the window's next run.
    std::uint64_t DoModalWin(cIGZWin* window) override {
        const std::uint64_t result = gz::cGZWinMgrBase::DoModalWin(window);
        earlyEnds_.erase(window);
        return result;
    }

    // cGZWin::Plot ends with mgr->Plot() for every window drawing to the screen buffer and cGZWinMgrBase::Plot has no re-entry
    // guard, so a plain call recurses; the guard lives here (whether the original guards elsewhere is still to be checked).
    void Plot() override {
        if (plotting_) return;
        plotting_ = true;
        const platform::PaintScope painting(true);
        gz::cGZWinMgrBase::Plot();
        plotting_ = false;
    }

    // The simulation thread's (an effect, the query tool): where the mouse was at the last event that the city's view, the whole screen, has heard.
    void GetCursorScreenPosition(int& x, int& y) override;

    // The window system's own input (the original's window procedure path): processed now.
    bool ProcessInputMouse(std::uint32_t type, int x, int y, std::uint32_t flags);
    bool ProcessInputKeyboard(std::uint32_t type, std::uint32_t key, std::uint32_t modifiers);
    static cGZMessage InputMouse(std::uint32_t type, int x, int y, std::uint32_t flags);
    // The one gate of input (built-in mod "simthread", platform/ToolEvents.h), the window system's and the posted: whether what is before it is
    // finished. Under an open dialog all is its input, for the event that opened it is still running.
    bool InputMayGo(bool move);
    // What was posted before the next event of the line (built-in mod "simthread"): it goes first, and so do the commands that it posts in turn.
    // False: one of the mouse (a button that lets the capture go posts a move) or a key waits for its own place in the line.
    bool PumpBefore() {
        DispatchPostedMouse();
        const bool none = postedMouse_.empty();
        do ProcessPostedMessages();
        while (CommandPosted());
        return none;
    }
    // Posted messages, the mouse ones first: GZWinMsgPost_Mouse goes through the window system's queue in the original, so
    // a move a handler posts (GZReleaseCapture re-posts the pointer) is seen after that handler returns, not inside it.
    void Pump() { earlyEnds_.clear(); DispatchPostedMouse(); ProcessPostedMessages(); }
    bool MessagesWait() const { return PostedMessageCount() != 0 || !postedMouse_.empty(); }   // Pump has something to do
    std::function<void()> modalPump;   // keeps the host painting and pumping events while a modal window is up
    std::function<bool()> quitting;    // the game ends: no dialog waits for its answer any more (RunModalLoop)
    int modalCount = -1;               // the 0-based number of the dialog running now (RunModalLoop entries; test kits)
    bool modalDialogs = false;         // SC4GetPopupModalDialogsEnabled / Safe: true once modalPump can run a dialog

private:
    cIGZFrameWork* Framework() override { return nullptr; }
    bool GetCOMObject(std::uint32_t, std::uint32_t, void**) override { return false; }
    cIGZMessageServer* MessageServer() override;   // RZ::MS(); the manager's own server only before the framework has one
    int GraphicSystemShowCursor(bool) override { return 0; }

    bool PostedMayGo() { return !postedMouse_.empty() && InputMayGo(postedMouse_.front().message.type == kGZMsgMouseMove); }
    struct Posted {
        cGZMessage message;
        platform::InputKeys keys = platform::KeysToSend();
    };
    void DispatchPosted();        // the first of the posted mouse and keyboard messages
    void DispatchPostedMouse();   // all of them that may go

    cGZMessageServer messages_;
    bool plotting_ = false;
    std::vector<Posted> postedMouse_;   // posted mouse and keyboard messages, in posting order (one queue, as the window system's)
    // One frame per running modal loop, innermost last: EndModal ends the loop of its window (null = the innermost), so a
    // dialog's own popup (a combo's list) ending does not end the dialog under it.
    struct ModalFrame { cIGZWin* window = nullptr; bool done = false; std::uint64_t result = 0; };
    std::vector<ModalFrame*> modalStack_;
    // Ends asked for a window whose loop is not running (yet): a dialog can end before its loop starts (an advice that expired
    // while it waited, ended by the message that restores the window's place). The original's request waits in the message
    // queue and counts when the loop starts (Windows 0x009da87a..0x009da8db); here it is held until the next Pump.
    std::map<cIGZWin*, std::uint64_t> earlyEnds_;
};

// The game's window manager (RZ::WM()): set once by the host at boot, for the services that reach it outside the window tree.
WinMgr* ActiveWinMgr();
// May the game open a modal dialog (app/NativeCommandSupport.cpp): the window manager can run one (a scripted run has none),
// and the game says yes. Safe is SC4GetPopupModalDialogsSafe (Windows 0x005f9000: no mouse button held, no modal window up,
// the city's interface not locked); Enabled is SC4GetPopupModalDialogsEnabled (0x005f9090: the app's popup switch).
bool PopupDialogsSafe();
void NoteDialogsSafe();   // port: the first two of them, for the simulation thread that asks (each frame; ToolEvents::dialogWaits)
bool PopupDialogsEnabled();
void SetActiveWinMgr(WinMgr* manager);

}  // namespace native
