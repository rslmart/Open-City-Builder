// NativeLuaExtensions — _SC4LuaExtensions.dll's Lua functions, natively (phase 11c), on when the DLL is in a Plugins folder.
#pragma once

#include <cstdint>

#include "gz/CheatCodeManager.h"
#include "platform/ToolEvents.h"
#include "rz/cRZString.h"

namespace native {

// game.execute_cheat's cheat, as from the cheat box: on the main thread with the city, for it may open a window or change a tool. Port (simthread):
// the window commands of a script go the same way (sc4/WinCommandSystemSupport.cpp), so all come in the script's order.
inline void SendScriptCheat(cGZCheatCodeManager* cheats, const cRZString& text, std::uint32_t id) {
    platform::AskPlayer([cheats, text, id] { return cheats->SendCheatNotifications(text, id); });
}

// Hooks the package script loader and the Lua script server, hears city init / shutdown and the two Maxis Lua debug text
// cheats. Call once the message server and the cheat code manager exist, after InstallDllMods().
void InstallLuaExtensions();

}  // namespace native
