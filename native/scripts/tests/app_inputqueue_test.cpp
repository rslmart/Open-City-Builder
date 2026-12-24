// The city view's input queue (app/InputQueue.h): order, the keys and buttons each event had, the text's own copy, a dialog opened
// by a handler, the keyboard events taken out by a flush, and what may not go yet.
#include <cstdio>
#include <string>

#include "app/InputQueue.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    native::InputQueue<char> queue;
    const auto drain = [&](auto&& handle) { queue.Release([&](auto& held) { return handle(held), true; }); };
    std::string seen;
    char text[] = "typed";
    queue.Hold('m', 0, 0);       // a drag with Shift let go half way
    queue.Hold('d', 1, 1);
    queue.Hold('m', 0, 1);
    queue.Hold('t', 0, 1, text);
    queue.Hold('u', 0, 0);
    text[0] = 'X';               // the window system reuses its text
    drain([&](auto& held) {
        CHECK(queue.Current() == &held);
        seen += held.event + std::to_string(held.mods) + std::to_string(held.buttons) + held.text + ' ';
    });
    CHECK(seen == "m00 d11 m01 t01typed u00 ");
    CHECK(!queue.Current());

    // 'o' opens a dialog: its loop sees the keys as they are now, handles what waits behind 'o' and what arrives, then 'o' ends
    seen.clear();
    for (const char event : {'a', 'o', 'b'}) queue.Hold(event, 4, 0);
    const auto handle = [&](auto& self, auto& held) -> void {
        seen += held.event;
        if (held.event != 'o') return;
        {
            const native::InputQueue<char>::Handling live(queue);
            CHECK(!queue.Current());
            queue.Hold('c', 0, 0);
            drain([&](auto& inner) { self(self, inner); });
            CHECK(!queue.Current());
        }
        CHECK(queue.Current() == &held);
        seen += 'O';
    };
    drain([&](auto& held) { handle(handle, held); });
    CHECK(seen == "aobcO");

    seen.clear();                // a flush from a handler takes the oldest keys that wait, in order; one goes back as it was held, last
    for (const char event : {'f', 'K', 'm', 'L', 'M', 'n'}) queue.Hold(event, event == 'L' ? 5 : 0, 2);
    drain([&](auto& held) {
        seen += held.event;
        if (held.event == 'L') CHECK(held.mods == 5 && held.buttons == 2);
        if (held.event != 'f') return;
        auto taken = queue.Take(2, [](char event) { return event >= 'A' && event <= 'Z'; });
        CHECK(taken.size() == 2 && taken[0].event == 'K' && taken[1].event == 'L');
        queue.Hold(std::move(taken[1]));
    });
    CHECK(seen == "fmMnL");

    seen.clear();                // what may not go yet stays at the front, with all behind it
    for (const char event : {'g', 'h', 'i'}) queue.Hold(event, 0, 0);
    queue.Release([&](auto& held) {
        if (held.event == 'h') return false;
        seen += held.event;
        return true;
    });
    drain([&](auto& held) { seen += held.event; });
    CHECK(seen == "ghi");

    if (!failures) std::printf("input queue: ok\n");
    return failures != 0;
}
