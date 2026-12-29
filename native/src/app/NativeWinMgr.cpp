#include "app/NativeWinMgr.h"

#include "platform/CityLock.h"
#include "platform/ToolEvents.h"

#include "gz/WinInterfaces.h"
#include "gz/RZServices.h"

namespace native {

namespace {
WinMgr* g_active = nullptr;
}  // namespace
WinMgr* ActiveWinMgr() { return g_active; }
void SetActiveWinMgr(WinMgr* manager) { g_active = manager; }

WinMgr::WinMgr() : gz::cGZWinMgrBase(this) {}
WinMgr::~WinMgr() = default;

void WinMgr::GetCursorScreenPosition(int& x, int& y) {
    if (!platform::OnSimThread()) return gz::cGZWinMgrBase::GetCursorScreenPosition(x, y);
    x = platform::ToolEventQueue().pointerX;
    y = platform::ToolEventQueue().pointerY;
}

void WinMgr::PostWinMessage(std::uint32_t type, std::uint64_t p1, std::uint64_t p2, std::uint64_t p3) {
    cGZMessage message;
    message.type = type;
    if (type == gz::kWinMgrMsgEndModal) {   // EndModal(window, result): the posted words are (window, result, result)
        postedEnds_.push_back({reinterpret_cast<cIGZWin*>(static_cast<std::uintptr_t>(p1)), p2});
        return;
    }
    if (type >= kGZMsgMouseDownL && type <= kGZMsgMouseWheel) {
        // GZWinMsgPost_Mouse packs (flags, x | y << 16, flags): unpack to the (x, y, flags << 16) form the manager reads.
        const std::int32_t packed = std::int32_t(p2);
        message.param1 = std::uint64_t(std::int64_t(std::int16_t(packed & 0xffff)));
        message.param2 = std::uint64_t(std::int64_t(std::int16_t(packed >> 16)));
        message.param3 = std::uint64_t(p1) << 16;
        // The wheel posts the Windows wParam shape (delta in the high word, key state in the low one); the window reads
        // the key state from param3's high half and the signed delta from its low half.
        if (type == kGZMsgMouseWheel) message.param3 = ((std::uint64_t(p1) & 0xffffu) << 16) | ((std::uint64_t(p1) >> 16) & 0xffffu);
        postedMouse_.push_back({message});   // the window system's queue: seen at the next pump
        return;
    }
    message.param1 = p1; message.param2 = p2; message.param3 = p3;
    if (type == kGZMsgKeyDown || type == kGZMsgKeyUp || type == kGZMsgCharacter) { postedMouse_.push_back({message}); return; }   // same queue
    PostMessageToTarget(GetMainWindow(), message);
}

// The original's host answers RZ::MS() (@ 0x100127b18): DoModalWin's begin / end broadcasts (0x62ba7b42 / 0x62ba7b43) go to the
// framework's message server 1, where the audio event handler and the other listeners subscribe.
cIGZMessageServer* WinMgr::MessageServer() {
    cIGZMessageServer* framework = RZ::MS();
    return framework ? framework : &messages_;
}

cGZMessage WinMgr::InputMouse(std::uint32_t type, int x, int y, std::uint32_t flags) {
    cGZMessage message;
    message.type = type;
    message.param1 = std::uint64_t(std::int64_t(std::int16_t(x & 0xffff)));
    message.param2 = std::uint64_t(std::int64_t(std::int16_t(y & 0xffff)));
    message.param3 = std::uint64_t(flags) << 16;
    if (type == kGZMsgMouseWheel) message.param3 = ((std::uint64_t(flags) & 0xffffu) << 16) | ((std::uint64_t(flags) >> 16) & 0xffffu);
    return message;
}

bool WinMgr::ProcessInputMouse(std::uint32_t type, int x, int y, std::uint32_t flags) {
    DispatchPostedMouse();   // what was posted before this input comes first, as in the window system's queue
    cGZMessage message = InputMouse(type, x, y, flags);
    return ProcessMouseMessage(message);
}

bool WinMgr::ProcessInputKeyboard(std::uint32_t type, std::uint32_t key, std::uint32_t modifiers) {
    DispatchPostedMouse();
    cGZMessage message;
    message.type = type;
    message.param1 = key;
    message.param2 = modifiers;
    message.param3 = 0;
    return ProcessKeyboardMessage(message);
}

void WinMgr::ProcessInputText(const char* text) {
    for (auto* c = reinterpret_cast<const unsigned char*>(text); *c; ++c)
        if (*c >= 0x20) ProcessInputKeyboard(kGZMsgCharacter, *c, 0);
}

void WinMgr::DispatchPostedMouse() {
    // Messages posted while these are processed join the end and are seen in the same pump; the cap stops a handler that
    // posts on every message from spinning the frame.
    for (std::size_t i = 0, limit = 256; PostedMayGo() && i < limit; ++i) DispatchPosted();
}

bool WinMgr::InputMayGo(bool move) {
    if (!platform::CityWorkerExists() || ModalWindow()) return true;
    const bool waits = platform::ToolEventQueue().Unfinished(move);
    platform::ToolReplyQueue().Run();   // what a finished one left for the windows (the capture's end, a key's command) comes before the next
    return !waits;
}

void WinMgr::DispatchPosted() {
    Posted posted = postedMouse_.front();
    postedMouse_.erase(postedMouse_.begin());
    const platform::InputScope keys(platform::CitySimThreadMode() == platform::SimThreadMode::Normal ? &posted.keys : platform::tInputKeys);   // it may have waited
    cGZMessage& message = posted.message;
    if (message.type == kGZMsgKeyDown || message.type == kGZMsgKeyUp || message.type == kGZMsgCharacter) ProcessKeyboardMessage(message);
    else ProcessMouseMessage(message);
}

std::uint64_t WinMgr::RunModalLoop(cIGZWin* window, cIGZFrameWork*, std::uint32_t noResult, std::uint32_t abortCode) {
    platform::AssertMainSide("WinMgr::RunModalLoop");
    if (!modalPump) return abortCode;   // nothing can end the dialog
    const platform::PaintScope live(false);   // the dialog's frames are not part of a paint or a handler that opened it
    const platform::ShowScope noPicture(false);
    ++modalCount;
    // Windows 0x009da84f: the loop looks at the posted messages before it idles, so a dialog that was ended before its loop
    // started ends without being drawn. A WM_QUIT is posted again and answers the abort code, so that the dialogs under this one
    // end too, then the framework's loop. A dialog that has its answer keeps it.
    // Known limit: the My Sims vehicle chooser and the label editor take the abort code for an answer, as in the original; the game ends unsaved then.
    std::uint64_t result = noResult;
    ++modalDepth_;
    while (!TakePostedEnd(window, result)) {
        if (quitting && quitting()) { result = abortCode; break; }
        modalPump();
    }
    --modalDepth_;
    // Its further requests go with it. Taxes' Cancel ends twice (Windows 0x00764850, then 0x007680d0); the original's main loop takes the
    // second before any input, but here a window that opens again before such a Pump would end at once.
    std::erase_if(postedEnds_, [window](const PostedEnd& end) { return end.window == window; });
    return result;
}

bool WinMgr::TakePostedEnd(cIGZWin* window, std::uint64_t& result) {
    for (auto it = postedEnds_.begin(); it != postedEnds_.end(); ++it) {
        if (it->window && it->window != window) continue;   // another dialog's: it stays posted (0x009da88f)
        result = it->result;
        postedEnds_.erase(it);
        return true;
    }
    return false;
}

void WinMgr::Pump() {
    if (modalDepth_ == 0) postedEnds_.clear();   // the main loop takes them off the queue and nothing answers (0x008795bd)
    DispatchPostedMouse();
    ProcessPostedMessages();
}

}  // namespace native
