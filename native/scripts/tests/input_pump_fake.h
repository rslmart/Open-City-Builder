// The window system's side of app/NativeInput.h, for a test without SDL: its queue, its live keys and buttons, and the game's own handler and
// message for its events (app/linux/game_main_linux.cpp HandleEvent, InputMessage), a virtual key and the height 10 being given. A file of its
// own: SDL's header and the tests' stub SDL.h do not go together.
#pragma once

#include <cstdint>

namespace fakeinput {

// What is live is so at once, as SDL has it after a pump: for all events that are still to be polled.
void Key(bool down, std::uint32_t key, std::uint16_t mods = 0, bool repeat = false);
void Text(const char* text);
void Move(int x, std::uint32_t buttons = 0);
void Left(bool down, int x);
void Right(bool down, int x);
void Middle(bool down, int x);
void Focus(bool pauses);         // the window's, which pauses the game or not
inline void (*pause)() = nullptr;   // ... what that does
void Live(std::uint16_t mods);   // without an event
void Later(int ms);              // so much time goes by
void Reset();                    // nothing is down, nothing is to come
void Pump();                     // the game's (native::InputPump)
void Drain();
void Release();

}  // namespace fakeinput
