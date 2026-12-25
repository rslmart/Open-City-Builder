// The window's close button under open dialogs (native::WinMgr::RunModalLoop): the innermost ends with the abort code, then the one under it,
// as the original's do with a WM_QUIT (Windows 0x009da84f).
#include <cstdint>
#include <cstdio>

#include "app/NativeWinMgr.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    constexpr std::uint64_t kNone = 0x80000000u, kAbort = 0x80000001u, kStuck = 99;
    native::WinMgr windows;
    bool quit = false;
    windows.quitting = [&] { return quit; };
    int frames = 0;
    std::uint64_t inner = 0;
    windows.modalPump = [&] {
        ++frames;
        if (frames == 1) inner = windows.RunModalLoop(nullptr, nullptr, kNone, kAbort);   // the dialog's own question
        if (frames == 2) quit = true;
        if (frames > 5) windows.PostWinMessage(gz::kWinMgrMsgEndModal, 0, kStuck, 0);   // it still waits for the player
    };
    CHECK(windows.RunModalLoop(nullptr, nullptr, kNone, kAbort) == kAbort);
    CHECK(inner == kAbort && frames == 2);

    // One that was answered in the very frame keeps its answer.
    quit = false;
    windows.modalPump = [&] {
        windows.PostWinMessage(gz::kWinMgrMsgEndModal, 0, 7, 0);
        quit = true;
    };
    CHECK(windows.RunModalLoop(nullptr, nullptr, kNone, kAbort) == 7);
    if (failures == 0) std::printf("app_modalquit: all checks passed\n");
    return failures != 0;
}
