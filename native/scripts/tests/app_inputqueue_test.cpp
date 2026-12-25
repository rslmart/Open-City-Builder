// The city view's input queue (app/InputQueue.h): order, the keys and buttons each event had, the text's own copy, a dialog opened
// by a handler, the keyboard events taken out by a flush, what may not go yet, and what goes while it is asked for.
#include <cstdio>
#include <string>

#include "app/InputQueue.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    native::InputQueue<char> queue;
    const auto go = [](const auto&) { return true; };
    const auto capital = [](char event) { return event >= 'A' && event <= 'Z'; };
    std::string seen;
    const auto see = [&](auto& held) { seen += held.event; };
    char text[] = "typed";
    queue.Hold('m', {0, 0});       // a drag with Shift let go half way
    queue.Hold('d', {1, 1});
    queue.Hold('m', {0, 1});
    queue.Hold('t', {0, 1}, text);
    queue.Hold('u', {0, 0});
    text[0] = 'X';                 // the window system reuses its text
    queue.Release(go, [&](auto& held) {
        seen += held.event + std::to_string(platform::tInputKeys->mods) + std::to_string(platform::tInputKeys->buttons) + held.text + ' ';
    });
    CHECK(seen == "m00 d11 m01 t01typed u00 " && !platform::tInputKeys);

    seen.clear();                  // 'o' opens a dialog: its loop handles what waits behind 'o' and what arrives, then 'o' ends, with its own keys
    for (const char event : {'a', 'o', 'b'}) queue.Hold(event, {4, 0});
    queue.Release(go, [&](auto& held) {
        see(held);
        if (held.event != 'o') return;
        queue.Hold('c', {});
        queue.Release(go, see);
        CHECK(platform::tInputKeys == &held.keys);
        seen += 'O';
    });
    CHECK(seen == "aobcO");

    seen.clear();                  // a flush from a handler takes the oldest keys that wait, in order; what stays goes to its place, or last
    for (const char event : {'f', 'K', 'm', 'L', 'M', 'n', 'f', 'N', 'o'}) queue.Hold(event, {std::uint16_t(event == 'L' ? 5 : 0), 2});
    bool place = true;
    queue.Release(go, [&](auto& held) {
        see(held);
        if (held.event == 'L') CHECK(held.keys.mods == 5 && held.keys.buttons == 2);
        if (held.event != 'f') return;
        auto taken = queue.Take(2, capital);
        CHECK(taken.size() == (place ? 2 : 1));
        queue.Return(std::move(taken.back()), std::exchange(place, false));
    });
    CHECK(seen == "fmLMnfoN");

    seen.clear();                  // what may not go yet stays at the front, with all behind it
    for (const char event : {'g', 'h', 'i'}) queue.Hold(event, {});
    queue.Release([](const auto& held) { return held.event != 'h'; }, see);
    CHECK(seen == "g" && *queue.Latest([](char) { return true; }) == 'i');
    queue.Release(go, see);
    CHECK(seen == "ghi" && !queue.Latest([](char) { return true; }));

    seen.clear();                  // what is taken out while it is asked for is not handled, the next is asked for in its turn
    for (const char event : {'K', 'm', 'L'}) queue.Hold(event, {});
    queue.Release([&](const auto& held) { return held.event != 'K' || (queue.Take(1, capital), true); }, see);
    CHECK(seen == "mL" && queue.Empty());

    if (!failures) std::printf("input queue: ok\n");
    return failures != 0;
}
