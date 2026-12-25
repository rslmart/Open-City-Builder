#include "input_pump_fake.h"

#include <algorithm>
#include <deque>
#include <list>
#include <string>

#if !__has_include(<SDL3/SDL.h>)   // run_tests.sh prints this line for the test
#error "SDL3's headers are missing: install libsdl3-dev (or your system's name for it), on a Mac run packaging/build-macos-deps.sh"
#endif
#include <SDL3/SDL.h>

#include "app/NativeInput.h"
#include "app/NativeSimThread.h"
#include "app/NativeWinMgr.h"

namespace native { sc4::cSC4View3DWin* CityView3DWin(); }   // app/NativeCitySystems.h

namespace {
std::deque<SDL_Event> events;
std::list<std::string> texts;
const char* polledText = nullptr;
SDL_Keymod liveMods = 0;
SDL_MouseButtonFlags liveButtons = 0;
Uint64 now = 0;   // ns
void Come(SDL_Event& e) {
    e.common.timestamp = now;
    events.push_back(e);
}

std::uint32_t Flags(const SDL_Event& e) {
    const std::uint32_t down = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.state : native::g_buttons;
    const std::uint16_t mods = native::InputMods();
    return (mods & SDL_KMOD_SHIFT ? 1 : 0) | (mods & SDL_KMOD_CTRL ? 2 : 0) | (mods & SDL_KMOD_ALT ? 4 : 0) | (down & SDL_BUTTON_LMASK ? 0x10 : 0) | (down & SDL_BUTTON_RMASK ? 0x20 : 0) | (down & SDL_BUTTON_MMASK ? 0x40 : 0);
}
std::uint32_t Type(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN: return kGZMsgKeyDown;
    case SDL_EVENT_KEY_UP: return kGZMsgKeyUp;
    case SDL_EVENT_TEXT_INPUT: return kGZMsgCharacter;
    case SDL_EVENT_MOUSE_MOTION: return kGZMsgMouseMove;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return e.button.button == SDL_BUTTON_LEFT ? kGZMsgMouseDownL : e.button.button == SDL_BUTTON_RIGHT ? kGZMsgMouseDownR : 0;
    case SDL_EVENT_WINDOW_FOCUS_LOST: return e.window.data1 ? 0x4348b111 : 0;
    default: return e.button.button == SDL_BUTTON_LEFT ? kGZMsgMouseUpL : e.button.button == SDL_BUTTON_RIGHT ? kGZMsgMouseUpR : 0;
    }
}
int X(const SDL_Event& e) { return static_cast<int>(e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.x : e.button.x); }
bool IsMouse(const SDL_Event& e) { return e.type >= SDL_EVENT_MOUSE_MOTION; }

cGZMessage Message(const SDL_Event& e) {
    if (e.type == SDL_EVENT_TEXT_INPUT) return {kGZMsgCharacter, 0, 0, 0};
    if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) return {Type(e), e.key.key, e.key.mod, 0};
    return native::WinMgr::InputMouse(Type(e), IsMouse(e) ? X(e) : 0, 10, IsMouse(e) ? Flags(e) : 0);
}
void Handle(const SDL_Event& e) {
    native::WinMgr& mgr = *native::ActiveWinMgr();
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) return e.window.data1 && fakeinput::pause ? fakeinput::pause() : void();
    if (IsMouse(e)) {
        native::NoteButtons(e);
        if (Type(e)) mgr.ProcessInputMouse(Type(e), X(e), 10, Flags(e));
    }
    else if (e.type != SDL_EVENT_TEXT_INPUT) mgr.ProcessInputKeyboard(Type(e), e.key.key, e.key.mod);
    else for (const char* c = e.text.text; *c; ++c) mgr.ProcessInputKeyboard(kGZMsgCharacter, std::uint32_t(*c), 0);
}
constexpr native::InputPump kInput{&native::CityView3DWin, &Message, &Handle};
}  // namespace

extern "C" {
bool SDL_PollEvent(SDL_Event* event) {
    texts.remove_if([](const std::string& text) { return text.c_str() == polledText; });   // as SDL: a polled text lives until the next pump
    polledText = nullptr;
    if (events.empty()) return false;
    *event = events.front();
    events.pop_front();
    if (event->type == SDL_EVENT_TEXT_INPUT) polledText = event->text.text;
    return true;
}
int SDL_PeepEvents(SDL_Event* out, int most, SDL_EventAction action, Uint32 first, Uint32 last) {
    if (action == SDL_ADDEVENT) return events.insert(events.end(), out, out + most), most;
    int count = 0;
    std::erase_if(events, [&](const SDL_Event& e) { return count < most && e.type >= first && e.type <= last && (out[count++] = e, true); });
    return count;
}
Uint64 SDL_GetTicksNS() { return now; }
SDL_Keymod SDL_GetModState() { return liveMods; }
SDL_MouseButtonFlags SDL_GetMouseState(float*, float*) { return liveButtons; }
}

namespace fakeinput {
void Key(bool down, std::uint32_t key, std::uint16_t mods, bool repeat) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.key = key;
    e.key.scancode = static_cast<SDL_Scancode>(key);
    e.key.mod = liveMods = mods;
    e.key.repeat = repeat;
    Come(e);
}
void Text(const char* text) {
    SDL_Event e{};
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = texts.emplace_back(text).c_str();
    Come(e);
}
void Move(int x, std::uint32_t buttons) {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = static_cast<float>(x);
    e.motion.state = liveButtons = buttons;
    Come(e);
}
static void Button(std::uint8_t which, bool down, int x) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = which;
    e.button.down = down;
    e.button.x = static_cast<float>(x);
    liveButtons = down ? liveButtons | SDL_BUTTON_MASK(which) : liveButtons & ~SDL_BUTTON_MASK(which);
    Come(e);
}
void Left(bool down, int x) { Button(SDL_BUTTON_LEFT, down, x); }
void Right(bool down, int x) { Button(SDL_BUTTON_RIGHT, down, x); }
void Middle(bool down, int x) { Button(SDL_BUTTON_MIDDLE, down, x); }
void Focus(bool pauses) {
    SDL_Event e{};
    e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    e.window.data1 = pauses;
    Come(e);
}
void Live(std::uint16_t mods) { liveMods = mods; }
void Later(int ms) { now += SDL_MS_TO_NS(ms); }
void Reset() { events.clear(), liveMods = 0, liveButtons = 0; }
void Pump() { kInput.Pump(); }
void Drain() { kInput.Drain(); }
void Release() { kInput.Release(); }
}  // namespace fakeinput
