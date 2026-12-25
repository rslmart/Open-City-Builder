// The game's audio on the native application (see NativeAudioDirector.cpp).
#pragma once
#include <string>

class cGZFramework;
class cSC4App;

namespace native {

// Before the application's PreFrameWorkInit: opens the platform's sound output and puts the game's audio director behind
// cSC4App::AddCOMDirectors (which adds it when the player's audio option is on). `dataDirectory` is GameData/ with the
// trailing slash. Without a sound output nothing is installed and the game runs silent.
void InstallAudioDirector(cSC4App& app, const std::string& dataDirectory);
// After the application's PreFrameWorkInit, where the framework's PreAppInit runs: starts the sound services the directors
// added and runs the directors' PreAppInit. Does nothing when the director was not installed or not added.
void AudioPreAppInit(cGZFramework& framework);
// After the application's PostFrameWorkInit (and the exemplar factories): the directors' PostAppInit, i.e. the sound
// configuration and the game's own sound services. True when they all started.
bool AudioPostAppInit(cGZFramework& framework);
// One frame: the framework's tick of the radio, the soundscape manager and the ambience manager. The last one walks the city around the
// camera. With the simulation thread the city's step does it: all sound work has the city lock, a click with the city too.
void TickAudio();
void TickScriptServer();                       // app/NativeLuaScriptServer.cpp: the framework tick of the script server
bool ScriptsRun();                             // ... has a script that waits to go on; main thread, where scripts start and end
int NativeRunScriptServerLua(const char* code);   // the slua kit command
// The directors' PreAppShutdown, the sound services' Shutdown and the sound output's end (before the platform's audio closes).
void AudioPreAppShutdown();
bool AudioRunning();   // the sound services are up
void NativeAudioReport();
void NativeRadioPick(int count);   // kit command `radiopick N`: the current station picks its next N music selections, each printed   // kit command `audio`: the radio, the sound manager and the listener
void NativeAmbienceReport();   // kit command `ambience`: the ambience layers' freshness scores (app/NativeAudioAmbience.cpp)

}  // namespace native
