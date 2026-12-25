#include "app/NativeInput.h"

#include <algorithm>
#include <limits>
#include <vector>

#include <SDL3/SDL.h>

#include "app/NativeSimThread.h"
#include "app/NativeWinMgr.h"
#include "platform/ToolEvents.h"
#include "sc4/View3DWin.h"

namespace native {
namespace {
bool Threaded() { return platform::CitySimThreadMode() == platform::SimThreadMode::Normal; }   // not in lockstep (tests), nor in a tutorial city

platform::InputKeys LiveKeys() { return {SDL_GetModState(), SDL_GetMouseState(nullptr, nullptr)}; }
std::uint32_t ButtonsAfter(const SDL_Event& e, std::uint32_t down) {
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION: return e.motion.state;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return down | SDL_BUTTON_MASK(e.button.button);
    case SDL_EVENT_MOUSE_BUTTON_UP: return down & ~SDL_BUTTON_MASK(e.button.button);
    default: return down;
    }
}
// What is down with this event, in the events' order: SDL's own state is that after the whole pump, as a handler sees it with the mod off.
platform::InputKeys KeysOf(const SDL_Event& e) {
    if (!Threaded()) return LiveKeys();
    platform::InputKeys keys = platform::polledKeys;
    if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) keys.mods = e.key.mod;
    keys.buttons = ButtonsAfter(e, keys.buttons);
    platform::polledKeys = keys;
    return keys;
}
void KeepLiveKeys() { if (Threaded()) platform::polledKeys = LiveKeys(); }
// A held key's repeat while its last press still waits adds nothing, as in Windows' queue: else they pile up where one takes two frames.
bool RepeatWaits(const SDL_Event& e) {
    if (e.type != SDL_EVENT_KEY_DOWN || !e.key.repeat) return false;
    const SDL_Event* last = HeldInput().Latest([&e](const SDL_Event& other) {
        return (other.type == SDL_EVENT_KEY_DOWN || other.type == SDL_EVENT_KEY_UP) && other.key.scancode == e.key.scancode;
    });
    return last && last->type == SDL_EVENT_KEY_DOWN;
}
}  // namespace

InputQueue<SDL_Event>& HeldInput() {
    static InputQueue<SDL_Event> queue;
    return queue;
}
bool InputHeld() { return !HeldInput().Empty(); }
bool HeldWantsCity() { return InputHeld() && g_heldFor != kWaitsForEarlier && g_heldFor != kWaitsForView; }

void NoteButtons(const SDL_Event& e) { g_buttons = ButtonsAfter(e, g_buttons); }

// The buttons whose press goes, and not its release: that is still to come.
static std::uint32_t DropPlayed() {
    std::uint32_t pressed = 0;
    for (const auto& held : HeldInput().Take(~std::size_t{0}, [&pressed](const SDL_Event& e) {
             if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && !(pressed & SDL_BUTTON_MASK(e.button.button))) return false;
             if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) pressed = ButtonsAfter(e, pressed);
             return e.type >= SDL_EVENT_KEY_DOWN && e.type != SDL_EVENT_KEY_UP;
         }))
        NoteButtons(held.event);
    return pressed;
}
void DropHeldInput() { DropPlayed(); }

std::uint16_t InputMods() {
    return platform::tInputKeys || platform::OnSimThread() ? platform::KeysToSend().mods : SDL_GetModState();
}

std::uint32_t InputButtons(const std::uint32_t& now) {
    return Threaded() && (platform::tInputKeys || platform::OnSimThread()) ? platform::KeysToSend().buttons : now;
}

// cGZCanvasW32::FlushInputMessageQueue (Windows 0x0098cdb0), reached through RZ::WM() vslot 0x4c (cGZWinMgrW32 0x009da98d: the
// canvas the window manager keeps from Init 0x009daa1c). Windows takes up to 1,024 queued keyboard messages (PeekMessageA,
// 0x100..0x108, PM_REMOVE), walks them newest first, drops every character message and every key-up together with the nearest
// earlier key-down of the same key (the search stops at any other key-up, which keeps the pair), then posts the rest back in
// order. The same on the SDL queue: text input = the character messages, the scancode = the virtual key. The events the city view's
// line holds are the older part of the same queue; what stays of them goes back there as it was held, with the simulation thread to its place
// among the mouse's (the window system's queue has been polled empty then).
void FlushInputMessageQueue() {
    std::vector<SDL_Event> events(1024);
    auto held = HeldInput().Take(events.size(), [](const SDL_Event& e) { return e.type >= SDL_EVENT_KEY_DOWN && e.type <= SDL_EVENT_TEXT_INPUT; });
    const int own = static_cast<int>(held.size());
    for (int i = 0; i < own; ++i) events[i] = held[i].event;
    const int count = own + std::max(0, SDL_PeepEvents(events.data() + own, static_cast<int>(events.size()) - own, SDL_GETEVENT,
                                                       SDL_EVENT_KEY_DOWN, SDL_EVENT_TEXT_INPUT));
    if (count <= 0) return;
    std::vector<bool> dropped(static_cast<std::size_t>(count), false);
    for (int i = count - 1; i >= 0; --i) {
        if (dropped[i]) continue;
        if (events[i].type == SDL_EVENT_TEXT_INPUT) {
            dropped[i] = true;
            continue;
        }
        if (events[i].type != SDL_EVENT_KEY_UP) continue;
        for (int j = i - 1; j >= 0; --j) {
            if (dropped[j]) continue;
            if (events[j].type == SDL_EVENT_KEY_UP) break;
            if (events[j].type == SDL_EVENT_KEY_DOWN && events[j].key.scancode == events[i].key.scancode) {
                dropped[j] = true;
                dropped[i] = true;
                break;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        if (dropped[i]) continue;
        if (i < own) HeldInput().Return(std::move(held[i]), Threaded());
        else SDL_PeepEvents(&events[i], 1, SDL_ADDEVENT, 0, 0);
    }
}

void InputPump::Poll(bool free) const {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        const platform::InputKeys keys = KeysOf(e);
        if (free && RepeatWaits(e)) continue;
        switch (e.type) {
        case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: handle(e); break;   // at once
        case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_FOCUS_LOST: case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL: case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT:
            HeldInput().Hold(e, keys, e.type == SDL_EVENT_TEXT_INPUT ? e.text.text : nullptr);
            break;
        default: break;   // `handle` has no use for it
        }
    }
    KeepLiveKeys();   // all is polled: also what changed without an event
}

// The oldest event is handled as soon as the one before it is finished. With the city that is all; without it (native::WhyHeld) only one that nobody
// who hears of it needs the city for, and it asks for no turn: the windows of a mouse message (cGZWinMgrBase::NeedsCity; the city view says free for
// the moves and the left button while its tools can hear of them from the simulation thread), and the keys while the view has the keyboard and its
// tools hear them through their queue. A character is no tool's then.
void InputPump::Release() const {
    HeldInput().Release([this](const auto& held) {
        const auto sent = [&] { const platform::InputScope keys(&held.keys); return message(held.event); }();
        // The player has gone to another window since: a click waits for its picture no longer, nor does the pause.
        const bool gone = HeldInput().Latest([](const SDL_Event& e) { return e.type == SDL_EVENT_WINDOW_FOCUS_LOST; }) != nullptr;
        const auto waited = gone ? std::numeric_limits<Sint64>::max() : static_cast<Sint64>(SDL_GetTicksNS() - held.event.common.timestamp);
        g_heldFor = WhyHeld(*ActiveWinMgr(), view(), sent, static_cast<double>(waited) * 1e-6);
        if (!g_heldFor.empty()) g_moveHeld = g_heldFor;
        return g_heldFor.empty();
    }, [this](auto& held) {
        if (held.event.type == SDL_EVENT_TEXT_INPUT) held.event.text.text = held.text.c_str();   // the window system frees its own at the next pump
        if (timed) timed(&held.event);   // the ones before it are finished (the gate)
        handle(held.event);
    });
    if (timed) timed(nullptr);
    if (!platform::OwnsCityLock() && HeldInput().Empty()) ActiveWinMgr()->PumpFree();   // what the last one posted
}

void InputPump::Drain() const {
    HandleToolEvents();   // these came before what is held
    Release();
}

// A dialog came up first: those clicks are not for it, nor is a release of an earlier press.
void InputPump::GiveUpClicks() const {
    const std::uint32_t pressed = DropPlayed();
    for (const auto& up : HeldInput().Take(~std::size_t{0}, [](const SDL_Event& e) { return e.type == SDL_EVENT_MOUSE_BUTTON_UP; })) {
        const platform::InputScope keys(&up.keys);
        NoteButtons(up.event);
        if (view()) view()->EndPress(message(up.event));
    }
    g_buttons |= pressed;   // the newest of all
    if (view()) view()->LosePress(pressed & SDL_BUTTON_LMASK, pressed & SDL_BUTTON_RMASK);
}

void InputPump::Pump() const {
    if (InputHeld() && g_heldFor == kWaitsForView && ActiveWinMgr()->ModalWindow()) GiveUpClicks();
    if (!platform::OwnsCityLock()) {
        Poll(true);
        return Release();
    }
    HandleToolEvents();   // before any input reaches the city
    if (platform::SimThreadActive() && view()) {   // lockstep (tests) goes the same way, so its pictures and saves check the line
        Poll(false);
        return Drain();
    }
    Drain();   // a dialog's loop after the city view went: what was held comes first; else empty
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        KeepLiveKeys();
        handle(e);
    }
}

bool InputPending() {
    platform::ToolEvents& tools = platform::ToolEventQueue();
    return !HeldInput().Empty() || !tools.Empty() || tools.Unfinished() || ActiveWinMgr()->MessagesWait();
}

}  // namespace native
