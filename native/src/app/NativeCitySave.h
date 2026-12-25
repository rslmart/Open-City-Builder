// The city's place among the listeners of the save-started message (NativeCity.cpp's stand-in for the city).
#pragma once
#include <cstdint>

#include "gz/cIGZMessage2.h"

namespace native {

constexpr std::uint32_t kMessageSaveStarted = 0x26c63343;

// Once per city, at the start of its Init, where cSC4City::Init subscribes (Windows 0x0045bd3f). The server calls listeners in
// the order they subscribed, so the stand-in leaves the list and joins its end: the city's view and model maker, made before
// the city's Init, hear the message first, and the pictures are drawn with the whole city's models.
inline void SubscribeCitySave(cIGZMessageServer2& server, cIGZMessageTarget2* target) {
    server.RemoveNotification(target, kMessageSaveStarted);
    server.AddNotification(target, kMessageSaveStarted);
}

}  // namespace native
