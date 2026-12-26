// The player's own save (Save City, Ctrl+S, the script word savecity) without a standing picture (built-in mod "simthread", port). The simulation
// thread writes the whole city into a file beside the city's own (app/SaveBeside.h, cSC4App::WriteCityAside), with the region's pictures of that
// one. Then the main thread puts it in the old one's place, between two frames, and tells the player. The old file is whole until the new one is.
// The pictures are drawn anew when the city goes (cSC4App::DrawOldPictures), where the picture stands anyway. Until then the first save of a new
// city has the stock picture.
// With the mod off, in lockstep, in a tutorial city, and for a city that may not be saved, it is cSC4App::RequestSaveCity as ever. So is the save that a leave, a quit or a load asks for.
// Main thread.
#pragma once
#include <cstdint>

#include "gz/cIGZMessage2.h"

namespace native {

// One that is asked for while another is on its way waits for that, and is made once, however often it was asked for.
void SavePlayersCity(bool announce, bool alternate);
bool SavesBeside();            // it would be the simulation thread's now. That thread may ask too, with the city
void TickPlayersSave();        // once a frame
bool PlayersSaveWaits();       // one is on its way
bool PlayersSaveWorked();      // the last one that ended

// The city's place among the listeners of the save-started message (NativeCity.cpp's stand-in for the city).
constexpr std::uint32_t kMessageSaveStarted = 0x26c63343;

// Once per city, at the start of its Init, where cSC4City::Init subscribes (Windows 0x0045bd3f). The server calls listeners in
// the order they subscribed, so the stand-in leaves the list and joins its end: the city's view and model maker, made before
// the city's Init, hear the message first, and the pictures are drawn with the whole city's models.
inline void SubscribeCitySave(cIGZMessageServer2& server, cIGZMessageTarget2* target) {
    server.RemoveNotification(target, kMessageSaveStarted);
    server.AddNotification(target, kMessageSaveStarted);
}

}  // namespace native
