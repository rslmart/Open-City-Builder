// native::WinMgr: a dialog that ends before its modal loop runs (an advice popup that expired while it waited, ended by the
// message that restores the window's place) ends at once with its result, and that request ends no later run.
#include <cstdio>

#include "app/NativeWinMgr.h"
#include "gz/Win.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
// ends itself once more on the first message it gets after its loop returned
struct LateEnder final : cGZWin {
    native::WinMgr& manager;
    bool closing = false;
    int late = 0;
    explicit LateEnder(native::WinMgr& m) : cGZWin(&m), manager(m) {}
    bool DoMessage(cGZMessage& message) override {
        if (closing) { closing = false; ++late; manager.EndModal(this, 7); }
        return cGZWin::DoMessage(message);
    }
};
}  // namespace

int main() {
    native::WinMgr manager;
    manager.Init();
    int pumps = 0;
    LateEnder* closingNow = nullptr;
    manager.modalPump = [&] {   // the player's answer: 99
        ++pumps;
        manager.EndModal(nullptr, 99);
        if (closingNow) closingNow->closing = true;
    };
    auto* dialog = new cGZWin(&manager);
    auto* other = new cGZWin(&manager);
    for (cGZWin* window : {dialog, other}) { window->AddRef(); window->Init(); }

    // the advice popup: its handler ends it and destroys it before DoModalWin
    manager.GetMainWindow()->ChildAdd(dialog);
    manager.EndModal(dialog, 5);
    manager.DestroyWindow(dialog);
    CHECK(manager.DoModalWin(dialog) == 5);
    CHECK(pumps == 0);                              // the loop never ran: nothing of it was painted
    CHECK(dialog->GetParentWin() == nullptr);       // and nothing is left on screen
    CHECK(manager.DoModalWin(dialog) == 99);        // the same window again is not ended by it
    CHECK(pumps == 1);

    // one that keeps its place under the main window is not shown either
    manager.GetMainWindow()->ChildAdd(other);
    manager.EndModal(other, 6);
    CHECK(manager.DoModalWin(dialog) == 99);        // a request for another window does not end this one
    CHECK(manager.DoModalWin(other) == 6);
    CHECK(pumps == 2);
    CHECK(!other->IsVisible());

    // a request no loop picked up before the next frame is gone
    manager.EndModal(other, 8);
    manager.Pump();
    CHECK(manager.DoModalWin(other) == 99);

    // an end asked while a dialog closes does not end its next run
    auto* late = new LateEnder(manager);
    late->AddRef();
    late->Init();
    manager.GetMainWindow()->ChildAdd(late);
    closingNow = late;
    CHECK(manager.DoModalWin(late) == 99);
    CHECK(late->late == 1);
    closingNow = nullptr;
    CHECK(manager.DoModalWin(late) == 99);
    CHECK(pumps == 5);

    for (cGZWin* window : {static_cast<cGZWin*>(late), dialog, other}) {
        manager.DestroyWindow(window);
        window->Release();
    }
    manager.Shutdown();
    if (failures == 0) std::printf("app_nativewinmgr: all passed\n");
    return failures == 0 ? 0 : 1;
}
