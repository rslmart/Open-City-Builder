// What painting may not do itself: the painting mark, and a dialog opened by a paint.
#include <cstdio>

#include "app/NativeWinMgr.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    {   // a dialog opened by a paint: its frames do not paint, and the paint goes on when it ends
        native::WinMgr windows;
        int frames = 0;
        windows.modalPump = [&] {
            CHECK(!platform::Painting());
            ++frames;
            windows.PostWinMessage(gz::kWinMgrMsgEndModal, 0, 7, 0);
        };
        const platform::PaintScope painting(true);
        CHECK(windows.RunModalLoop(nullptr, nullptr, 0, 0) == 7 && frames == 1 && platform::Painting());
    }
    CHECK(!platform::Painting());

    if (!failures) std::printf("city inbox: ok\n");
    return failures != 0;
}
