// The modifier keys and the mouse's buttons that an input came with (built-in mod "simthread", port). An input may wait, and so may its later
// step on the other thread: it keeps its own from the poll to its end, whatever is pressed, let go or handled meanwhile.
#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

namespace platform {

struct InputKeys {
    std::uint16_t mods = 0;      // SDL_Keymod
    std::uint32_t buttons = 0;   // SDL_MouseButtonFlags
};

// Those of the input that this thread now handles; null: none, a question is about now (app/NativeInput.h InputMods).
inline thread_local const InputKeys* tInputKeys = nullptr;
struct InputScope {
    const InputKeys* const before;
    explicit InputScope(const InputKeys* keys) : before(std::exchange(tInputKeys, keys)) {}
    ~InputScope() { tInputKeys = before; }
    InputScope(const InputScope&) = delete;
    InputScope& operator=(const InputScope&) = delete;
};

// As the last event that was polled left them; the main thread's to write. What is sent or posted outside any input's handler comes with these,
// and they are what is down now for a tool's tick, which the city's step makes.
inline std::atomic<InputKeys> polledKeys{};
inline InputKeys KeysToSend() { return tInputKeys ? *tInputKeys : polledKeys.load(std::memory_order_relaxed); }

}  // namespace platform
