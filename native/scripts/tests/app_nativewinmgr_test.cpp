// native::WinMgr: the posted end-of-dialog requests (Windows 0x009da84f). A modal loop ends on the first request for its own
// window, also one that was posted before the loop started; requests for other windows stay posted; the main loop drops them.
#include <cstdio>

#include "app/NativeWinMgr.h"
#include "gz/Win.h"

static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_failures; } } while (0)

int main() {
    native::WinMgr manager;
    manager.Init();
    cGZWin* outer = new cGZWin(&manager);
    cGZWin* inner = new cGZWin(&manager);
    for (cGZWin* window : {outer, inner}) { window->AddRef(); window->Init(); manager.GetMainWindow()->ChildAdd(window); }

    // ended before its loop starts: the loop returns the result without a single turn
    int turns = 0;
    manager.modalPump = [&] { ++turns; manager.EndModal(outer, 99); };
    manager.EndModal(outer, 5);
    CHECK(manager.DoModalWin(outer) == 5);
    CHECK(turns == 0);

    // the request was used up: the next run of the same window waits for its own
    CHECK(manager.DoModalWin(outer) == 99);
    CHECK(turns == 1);

    // a popup over a dialog: the dialog's request, posted while the popup runs, waits until the popup has ended
    turns = 0;
    std::uint64_t innerResult = 0;
    manager.modalPump = [&] {
        ++turns;
        if (turns == 1) innerResult = manager.DoModalWin(inner);
        else if (turns == 2) { manager.EndModal(outer, 11); manager.Pump(); }
        else if (turns == 3) manager.EndModal(inner, 22);
        else manager.EndModal(nullptr, 1000);   // a lost request fails the checks below, it does not hang the test
    };
    CHECK(manager.DoModalWin(outer) == 11);
    CHECK(innerResult == 22);
    CHECK(turns == 3);

    // two requests for one dialog: the first one posted counts
    manager.modalPump = [&] { manager.EndModal(inner, 1); manager.EndModal(inner, 2); };
    CHECK(manager.DoModalWin(inner) == 1);

    // the second request went with its dialog: opened again under an outer one, where no Pump drops it, it waits for its own
    std::uint64_t first = 0, again = 0;
    turns = 0;
    manager.Pump();
    manager.modalPump = [&] {
        ++turns;
        if (turns == 1) { first = manager.DoModalWin(inner); again = manager.DoModalWin(inner); manager.EndModal(outer, 6); }
        else if (turns == 2) { manager.EndModal(inner, 1); manager.EndModal(inner, 2); }
        else manager.EndModal(inner, 3);
    };
    CHECK(manager.DoModalWin(outer) == 6);
    CHECK(first == 1);
    CHECK(again == 3);

    // the main loop drops what no dialog took
    turns = 0;
    manager.EndModal(inner, 9);
    manager.Pump();
    manager.modalPump = [&] { ++turns; manager.EndModal(nullptr, 7); };   // no window: the innermost loop
    CHECK(manager.DoModalWin(inner) == 7);
    CHECK(turns == 1);

    for (cGZWin* window : {outer, inner}) { manager.DestroyWindow(window); window->Release(); }
    manager.Shutdown();
    if (g_failures == 0) std::printf("app_nativewinmgr: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
