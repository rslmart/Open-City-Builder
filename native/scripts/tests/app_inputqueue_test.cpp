// The city view's input queue (app/InputQueue.h): order, the keys and buttons each event had, the text's own copy, a dialog opened
// by a handler, and the keyboard events taken out by a flush.
#include <cstdio>
#include <string>

#include "app/InputQueue.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    native::InputQueue<char> queue;
    std::string seen;
    char text[] = "typed";
    queue.Hold('m', 0, 0);       // a drag with Shift let go half way
    queue.Hold('d', 1, 1);
    queue.Hold('m', 0, 1);
    queue.Hold('t', 0, 1, text);
    queue.Hold('u', 0, 0);
    text[0] = 'X';               // the window system reuses its text
    queue.Drain([&](auto& held) {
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
            queue.Drain([&](auto& inner) { self(self, inner); });
            CHECK(!queue.Current());
        }
        CHECK(queue.Current() == &held);
        seen += 'O';
    };
    queue.Drain([&](auto& held) { handle(handle, held); });
    CHECK(seen == "aobcO");

    seen.clear();                // a flush from a handler takes the oldest keys that wait, in order; one goes back as it was held, last
    for (const char event : {'f', 'K', 'm', 'L', 'M', 'n'}) queue.Hold(event, event == 'L' ? 5 : 0, 2);
    queue.Drain([&](auto& held) {
        seen += held.event;
        if (held.event == 'L') CHECK(held.mods == 5 && held.buttons == 2);
        if (held.event != 'f') return;
        auto taken = queue.Take(2, [](char event) { return event >= 'A' && event <= 'Z'; });
        CHECK(taken.size() == 2 && taken[0].event == 'K' && taken[1].event == 'L');
        queue.Hold(std::move(taken[1]));
    });
    CHECK(seen == "fmMnL");

    // 'P' waits for a picture: it stays the oldest, as it was held, and no turn is wanted for it nor for what is behind it
    seen.clear();
    for (const char event : {'a', 'P', 'm', 'k'}) queue.Hold(event, event == 'P' ? 3 : 0, 1);
    bool shown = false;
    const auto release = [&] {
        queue.Release([&](auto& held) {
            CHECK(queue.Current() == &held && (held.event != 'P' || held.mods == 3));
            queue.forPicture = held.event == 'P' && !shown;
            if (queue.forPicture) return false;
            seen += held.event;
            return true;
        });
    };
    CHECK(queue.WantsCity());
    release();
    release();
    CHECK(seen == "a" && !queue.Empty() && !queue.WantsCity() && !queue.Current());
    shown = true;
    release();
    CHECK(seen == "aPmk" && queue.Empty() && !queue.WantsCity());
    // the city is left while one waits: neither it nor what the player did after it is for the next screen; what waits for a turn stays
    shown = false;
    const auto input = [](char event) { return event != 'F'; };
    for (const char event : {'P', 'F', 'u'}) queue.Hold(event, 3, 0);
    release();
    queue.DropForPicture(input);
    CHECK(queue.WantsCity());
    queue.DropForPicture(input);
    seen.clear();
    release();
    CHECK(seen == "F" && queue.Empty());

    if (!failures) std::printf("input queue: ok\n");
    return failures != 0;
}
