// NativeAutoSave — Auto Save (not in the original): the city is saved every few minutes of play, as the Save menu item
// saves it but without the "saved" message. Set in the Play Options dialog under Expanded Tooltips (a check box and an
// interval slider, laid out by app/NativeMods.cpp from the dialog's own controls); kept in <documents>/autosave.conf, not
// in the retail preferences. Off out of the box. The same file keeps Intro Videos (on out of the box; off skips the start-up
// movies as the -intro:off switch does) and Smaller saves for large cities (on out of the box).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

class cIGZWin;
struct cGZMessage;
union SDL_Event;

namespace native {

// The Play Options dialog's Auto Save controls (ids of our own, next to the Mods window's).
constexpr std::uint32_t kAutoSaveLabelId = 0x4f43b0f0, kAutoSaveCheckBoxId = 0x4f43b0f1, kAutoSaveAmountId = 0x4f43b0f2,
                        kAutoSaveSliderId = 0x4f43b0f3, kIntroVideosLabelId = 0x4f43b0f4, kIntroVideosCheckBoxId = 0x4f43b0f5,
                        kSmallerSavesLabelId = 0x4f43b0f6, kSmallerSavesCheckBoxId = 0x4f43b0f7;
// The interval: the slider steps in kAutoSaveStepMinutes, from one step to kAutoSaveMaxMinutes.
constexpr int kAutoSaveStepMinutes = 5, kAutoSaveMaxMinutes = 60, kAutoSaveDefaultMinutes = 10;

struct AutoSaveSettings {
    bool on = false;
    int minutes = kAutoSaveDefaultMinutes;   // clamped to the slider's range, in whole steps
    bool introVideos = true;                 // Intro Videos (the same file): off = the -intro:off switch
    bool smallerSaves = true;                // Smaller saves for large cities: a city of more than 256 cells is saved packed (sc4/SaveGame.h)
};
bool IntroVideosEnabled();   // the Play Options setting (the start-up reads it before the intro)
AutoSaveSettings LoadAutoSaveSettings();
void SaveAutoSaveSettings(const AutoSaveSettings& settings);
AutoSaveSettings ParseAutoSaveSettings(const std::string& text);   // the file's text; unknown lines are ignored
std::string FormatAutoSaveSettings(const AutoSaveSettings& settings);
std::string AutoSaveCaption(int minutes);                           // "Every 10 minutes"

// The Play Options dialog: sets the controls from the file when it opens, updates the caption as the slider moves (true
// when the message was the slider's), writes the file on Accept.
void AutoSaveOptionsShown(cIGZWin* dialog);
bool AutoSaveOptionsMessage(cIGZWin* dialog, const cGZMessage& message);
void AutoSaveOptionsAccepted(cIGZWin* dialog);

// Each autosave is a file of its own (the city's own file keeps the player's last save): <save folder>/Autosaves/<region>/
// <city file name> YYYY-MM-DD HH.MM.SS.sc4, outside the region's folder (the region screen takes every .sc4 there for a city
// tile); the last kAutoSaveKeep of a city are kept. AutoSaveFolder: "" when the city's file is not in <save folder>/Regions/<region>/.
constexpr int kAutoSaveKeep = 5;
std::string AutoSaveFolder(const std::string& cityFile);
std::string AutoSaveFileName(const std::string& cityFile, const std::string& timestamp);   // timestamp "YYYY-MM-DD HH.MM.SS"
// The autosaves of the city in `folder` beyond the newest `keep` (oldest first): the ones to delete.
std::vector<std::string> AutoSavesBeyond(const std::string& folder, const std::string& cityFile, int keep);

// Once a frame. Play time counts while a city is open, its saves are allowed and the simulation runs (paused by the player
// or by a dialog, or a save of its own: no count); the save waits while the left mouse button is held (a drag under way).
// SC4_AUTOSAVEMS replaces the interval in milliseconds (kits).
// Port (simthread): the city stands while that save is collected, so a due one first waits for 1.5 s without a zoom, turn, click, drag or key
// (scrolling is none of these), for 30 s of play at most (a left button still held keeps it waiting, as ever). It counts as asked for meanwhile. AutoSaveSawInput: every input that is handled.
// Port (built-in mod "simthread"): the region's pictures are those of the last full save; a city whose file has none yet (a new one) gets the
// stock picture. To draw the whole city takes most of the time, and nobody sees them before the save is taken back. The simulation thread writes
// the file, and the picture goes on meanwhile; one that it still has to write when the city is left is written then. SC4_PERFLOG says who
// wrote it, how long it took and how long the main thread waited.
void TickAutoSave(double nowMs, bool mouseHeld, void (*over)() = nullptr);
void AutoSaveSawInput(const SDL_Event& e);
// The script word autosavenow: the next TickAutoSave makes one, due or not, on or off, also in a paused city. onMain: by the main
// thread, with the same pictures, so that the files of both ways can be compared. AutoSaveNowWaits: until it is written, or found impossible.
void AutoSaveNow(bool onMain);
bool AutoSaveNowWaits();

}  // namespace native
