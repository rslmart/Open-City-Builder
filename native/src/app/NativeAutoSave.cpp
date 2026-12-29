#include "app/NativeAutoSave.h"

#include <algorithm>
#include <ctime>
#include <regex>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>

#include <SDL3/SDL_events.h>

#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeCitySystems.h"
#include "app/NativeCityView.h"
#include "app/NativeGamePause.h"
#include "app/NativeInput.h"
#include "app/SaveBeside.h"
#include "app/ShownCity.h"
#include "gz/WinBtn.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "platform/ToolEvents.h"
#include "rz/cRZString.h"
#include "sc4/App.h"
#include "sc4/ISC4City.h"
#include "sc4/SC4UI.h"
#include "sc4/SaveGame.h"
#include "sc4/SLString.h"
#include "sc4/Simulator.h"
#include "sc4/View3DWin.h"

namespace native {

namespace {

std::string SettingsPath() { return SettingsDirectory() + "/autosave.conf"; }

int ClampMinutes(int minutes) {
    const int steps = (minutes + kAutoSaveStepMinutes / 2) / kAutoSaveStepMinutes;
    return std::clamp(steps, 1, kAutoSaveMaxMinutes / kAutoSaveStepMinutes) * kAutoSaveStepMinutes;
}

bool gCached = false;   // the tick's copy of the file; Accept refreshes it
AutoSaveSettings gSettings;

const AutoSaveSettings& Settings() {
    if (!gCached) {
        gSettings = LoadAutoSaveSettings();
        gCached = true;
    }
    return gSettings;
}

template <typename T>
T* Child(cIGZWin* dialog, std::uint32_t id, std::uint32_t iid) {
    T* child = nullptr;
    if (!dialog || !dialog->GetChildAsRecursive(id, iid, reinterpret_cast<void**>(&child)) || !child) return nullptr;
    child->Release();   // borrowed: the dialog keeps it
    return child;
}

// The caption beside the slider, as the slider stands (one slider step = kAutoSaveStepMinutes).
void ShowInterval(cIGZWin* dialog) {
    gz::cIGZWinSlider* slider = Child<gz::cIGZWinSlider>(dialog, kAutoSaveSliderId, gz::kGZIID_cIGZWinSlider);
    gz::cIGZWinText* text = Child<gz::cIGZWinText>(dialog, kAutoSaveAmountId, gz::kGZIID_cIGZWinText);
    if (slider && text) text->SetCaption(cRZString(AutoSaveCaption(slider->GetValue() * kAutoSaveStepMinutes).c_str()));
}

}  // namespace

AutoSaveSettings ParseAutoSaveSettings(const std::string& text) {
    AutoSaveSettings settings;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("on=", 0) == 0) settings.on = line.substr(3) == "1";
        else if (line.rfind("minutes=", 0) == 0) settings.minutes = ClampMinutes(std::atoi(line.c_str() + 8));
        else if (line.rfind("intro=", 0) == 0) settings.introVideos = line.substr(6) != "0";
        else if (line.rfind("smaller=", 0) == 0) settings.smallerSaves = line.substr(8) != "0";
    }
    return settings;
}

std::string FormatAutoSaveSettings(const AutoSaveSettings& settings) {
    return "# Play Options: Auto Save, and the minutes of play between saves\non=" + std::string(settings.on ? "1" : "0") +
           "\nminutes=" + std::to_string(ClampMinutes(settings.minutes)) + "\n# Intro Videos at start-up\nintro=" +
           std::string(settings.introVideos ? "1" : "0") + "\n# Smaller saves for large cities\nsmaller=" + std::string(settings.smallerSaves ? "1" : "0") + "\n";
}

AutoSaveSettings LoadAutoSaveSettings() {
    std::ifstream in(SettingsPath());
    std::stringstream text;
    text << in.rdbuf();
    return ParseAutoSaveSettings(text.str());
}

void SaveAutoSaveSettings(const AutoSaveSettings& settings) {
    std::error_code error;
    std::filesystem::create_directories(SettingsDirectory(), error);
    std::ofstream(SettingsPath(), std::ios::trunc) << FormatAutoSaveSettings(settings);
    gSettings = settings;
    gSettings.minutes = ClampMinutes(settings.minutes);
    gCached = true;
    sc4::g_packLargeCities = settings.smallerSaves;
}

// Two spaces per word break, as the Mods window's captions (the interface fonts draw a single space a pixel narrow).
std::string AutoSaveCaption(int minutes) { return "Every  " + std::to_string(ClampMinutes(minutes)) + "  minutes"; }

void AutoSaveOptionsShown(cIGZWin* dialog) {
    const AutoSaveSettings& settings = Settings();
    if (gz::cIGZWinBtn* box = Child<gz::cIGZWinBtn>(dialog, kAutoSaveCheckBoxId, gz::kGZIID_cIGZWinBtn)) {
        if (settings.on) box->ToggleOn(); else box->ToggleOff();
    }
    if (gz::cIGZWinSlider* slider = Child<gz::cIGZWinSlider>(dialog, kAutoSaveSliderId, gz::kGZIID_cIGZWinSlider)) {
        slider->SetValue(ClampMinutes(settings.minutes) / kAutoSaveStepMinutes);
        slider->AsIGZWin()->SetNotificationTarget(dialog);
    }
    if (gz::cIGZWinBtn* box = Child<gz::cIGZWinBtn>(dialog, kIntroVideosCheckBoxId, gz::kGZIID_cIGZWinBtn)) {
        if (settings.introVideos) box->ToggleOn(); else box->ToggleOff();
    }
    if (gz::cIGZWinBtn* box = Child<gz::cIGZWinBtn>(dialog, kSmallerSavesCheckBoxId, gz::kGZIID_cIGZWinBtn)) {
        if (settings.smallerSaves) box->ToggleOn(); else box->ToggleOff();
    }
    ShowInterval(dialog);
}

bool IntroVideosEnabled() { return Settings().introVideos; }

bool AutoSaveOptionsMessage(cIGZWin* dialog, const cGZMessage& message) {
    if (message.type != kGZMsgCommand || message.param1 != gz::kGZSliderValueChanged ||
        static_cast<std::uint32_t>(message.param2) != kAutoSaveSliderId)
        return false;
    ShowInterval(dialog);
    return true;
}

void AutoSaveOptionsAccepted(cIGZWin* dialog) {
    gz::cIGZWinBtn* box = Child<gz::cIGZWinBtn>(dialog, kAutoSaveCheckBoxId, gz::kGZIID_cIGZWinBtn);
    gz::cIGZWinSlider* slider = Child<gz::cIGZWinSlider>(dialog, kAutoSaveSliderId, gz::kGZIID_cIGZWinSlider);
    if (!box || !slider) return;   // the dialog was laid out without our rows
    gz::cIGZWinBtn* intro = Child<gz::cIGZWinBtn>(dialog, kIntroVideosCheckBoxId, gz::kGZIID_cIGZWinBtn);
    gz::cIGZWinBtn* smaller = Child<gz::cIGZWinBtn>(dialog, kSmallerSavesCheckBoxId, gz::kGZIID_cIGZWinBtn);
    SaveAutoSaveSettings({box->IsOn(), slider->GetValue() * kAutoSaveStepMinutes, intro ? intro->IsOn() : Settings().introVideos,
                          smaller ? smaller->IsOn() : Settings().smallerSaves});
}

std::string AutoSaveFolder(const std::string& cityFile) {
    const std::filesystem::path file(cityFile), region = file.parent_path(), regions = region.parent_path();
    if (region.empty() || regions.filename() != "Regions") return "";
    return (regions.parent_path() / "Autosaves" / region.filename()).string();
}

std::string AutoSaveFileName(const std::string& cityFile, const std::string& timestamp) {
    return std::filesystem::path(cityFile).stem().string() + " " + timestamp + ".sc4";
}

std::vector<std::string> AutoSavesBeyond(const std::string& folder, const std::string& cityFile, int keep) {
    const std::string stem = std::filesystem::path(cityFile).stem().string();
    static const std::regex stamp(R"( \d{4}-\d{2}-\d{2} \d{2}\.\d{2}\.\d{2}\.sc4$)");
    std::vector<std::string> mine;
    std::error_code error;
    for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {   // (++ would throw)
        const std::string name = entry->path().filename().string();
        if (name.size() > stem.size() && name.compare(0, stem.size(), stem) == 0 && std::regex_match(name.substr(stem.size()), stamp))
            mine.push_back(entry->path().string());
    }
    std::sort(mine.begin(), mine.end());   // the stamps sort by time
    if (int(mine.size()) <= keep) return {};
    mine.resize(mine.size() - std::size_t(keep));
    return mine;
}

namespace {
bool gFailureShown = false;   // a failed autosave was reported; reset by the next one that works and by a new city

// A failed autosave tells the player once, in the game's own save-failure message ("Save" / "Error saving city.") with the
// autosave's name, as the original reports a failed save; later failures stay quiet until an autosave works again.
void ReportFailedAutoSave(const std::string& target) {   // main thread
    if (std::exchange(gFailureShown, true)) return;
    constexpr std::uint32_t kUITextGroup = 0x6a231eaa;
    sc4::cSLString title(kUITextGroup, 0x2a56cda8, true), text(kUITextGroup, 0x4a56ce71, true);
    const std::string name = " (" + std::filesystem::path(target).filename().string() + ")";
    text.AppendChars(name.c_str(), static_cast<std::uint32_t>(name.size()));
    std::printf("autosave: failure shown: %s - %s\n", title.ToChar(), text.ToChar());
    nSC4UI::GenericNotificationDialog(title, text);
}

// The save: the folder made, the city written into its new file. The rest: when that file is whole, and only then, the oldest beyond kAutoSaveKeep are
// removed. Its answer: the file that could not be written, else nothing.
SaveBeside::Rest SaveAutoSave(cSC4App* app, cISC4City* city, sc4::SavePictures pictures) {
    if (std::getenv("SC4_DEBUG")) CityStateReport("autosave");   // the state the file holds (the reload kit compares)
    cRZString path;
    city->GetCitySaveFilePath(path);
    const std::string cityFile = path.ToChar();
    const std::string folder = AutoSaveFolder(cityFile);
    if (folder.empty()) {
        std::fprintf(stderr, "autosave: %s is not in a region folder; not saved\n", cityFile.c_str());
        return {};
    }
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H.%M.%S", &local);
    const std::string target = (std::filesystem::path(folder) / AutoSaveFileName(cityFile, stamp)).string();
    std::function<bool()> rest;
    sc4::cSC4View3DWin* const view = CityView3DWin();
    if (view) view->SuspendViewInputControls();   // the player keeps the tool in hand
    const bool collected = app->SaveCityCopy(cRZString(target.c_str()), pictures, rest);
    if (view) view->ResumeViewInputControls();
    if (view && std::getenv("SC4_DEBUG")) {
        sc4::cSC4ViewInputControl* tool = view->GetCurrentViewInputControl();
        std::printf("autosave: tool in hand %08x\n", tool ? tool->GetID() : 0u);
    }
    return [collected, rest = std::move(rest), folder, cityFile, target] {
        const bool saved = collected && (!rest || rest());
        std::error_code failed;
        if (saved)
            for (const std::string& old : AutoSavesBeyond(folder, cityFile, kAutoSaveKeep)) std::filesystem::remove(old, failed);
        if (std::getenv("SC4_DEBUG")) std::printf("autosave: %s %s\n", saved ? "saved" : "not saved", target.c_str());
        return saved ? std::string() : target;
    };
}

SaveBeside gBeside;   // port (simthread): the auto save that the simulation thread writes
enum class Now { No, Beside, OnMain } gNow = Now::No;   // the main thread's: a script wants one at once (AutoSaveNow)

bool gActed = false;   // AutoSaveSawInput, until the next tick

void NoteAutoSave(const SaveBeside::Written& written) {   // main thread
    const char* const thread = written.byMain ? "main" : "simulation";
    platform::PerfNote("autosave: written by the %s thread in %.1f ms, the main thread waited %.1f ms", thread, written.ms, written.waited);
    if (gNow != Now::No) std::printf("autosavenow: written by the %s thread in %.1f ms, the main thread waited %.1f ms\n", thread, written.ms, written.waited);
    gNow = Now::No;
    if (written.failed.empty()) return void(gFailureShown = false);
    const platform::CityExclusive whole("save");   // the simulation stands while a dialog is open
    ReportFailedAutoSave(written.failed);
}

void KeepAutoSave(cSC4App* app, cISC4City* city) {   // wanted: leaving writes it, also before it is asked for
    app->CityHooks().cityCloses = [] {
        if (const auto written = gBeside.Finish()) NoteAutoSave(*written);
    };
    gBeside.Keep({.may = [always = gNow != Now::No] {   // else not in a pause
                      const sc4::cSC4Simulator* simulator = CitySimulatorObject();
                      if (platform::ToolEventQueue().Captured()) return false;   // nor in a drag, which has its preview in the city
                      return always || (simulator && !simulator->IsAnyPaused());
                  },
                  .write = [app, city] { return SaveAutoSave(app, city, sc4::SavePictures::AllOfFile); }});
}
}  // namespace

void AutoSaveNow(bool onMain) { gNow = onMain ? Now::OnMain : Now::Beside; }
bool AutoSaveNowWaits() { return gNow != Now::No; }

// Not what scrolls (an arrow key, the right button), nor a mouse that only moves (the screen's edge).
void AutoSaveSawInput(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_MOUSE_WHEEL: break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: if (e.button.button == SDL_BUTTON_RIGHT) return; break;
    case SDL_EVENT_MOUSE_MOTION: if (!(e.motion.state & (SDL_BUTTON_LMASK | SDL_BUTTON_MMASK))) return; break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: if (e.key.key >= SDLK_RIGHT && e.key.key <= SDLK_UP) return; break;
    default: return;
    }
    gActed = true;
}

void TickAutoSave(double nowMs, bool mouseHeld, void (*over)()) {
    constexpr double kQuietMs = 1500, kLatestMs = 30000;
    static double last = 0, played = 0, acted = -kQuietMs;
    static const cISC4City* city = nullptr;
    const double step = last > 0 ? std::clamp(nowMs - last, 0.0, 1000.0) : 0;   // a long stall (a load, a save) is not play
    last = nowMs;
    if (std::exchange(gActed, false)) acted = nowMs;
    cSC4App* app = BootApplication();
    cISC4City* current = app ? app->GetCity() : nullptr;
    if (current != city) {   // a new city (or none) starts its own count
        city = current;
        played = 0;
        gFailureShown = false;
        if (current && std::getenv("SC4_DEBUG"))
            std::printf("autosave: a new city: count from 0, every %.0f ms\n",
                        std::getenv("SC4_AUTOSAVEMS") ? std::atof(std::getenv("SC4_AUTOSAVEMS")) : Settings().minutes * 60000.0);
    }
    bool disabled = false, counts = false;   // counts: not in the player's pause, a dialog's, or the loader's hidden one
    const auto look = [&] {
        if (platform::OwnsCityLock()) {
            const sc4::cSC4Simulator* simulator = CitySimulatorObject();
            disabled = current && current->IsSaveDisabled();
            counts = simulator && !simulator->IsAnyPaused();
        } else {
            const CityFigures shown = g_shownCity.Now();
            disabled = shown.saveDisabled;
            counts = shown.simulator && !shown.held;
        }
    };
    look();
    if (!platform::ToolEventQueue().dialogWaits)   // what failed is told at once: not over a drag or another dialog
        if (const auto written = gBeside.Take()) played = 0, NoteAutoSave(*written);
    if (gBeside.OnItsWay()) return;
    const bool now = gNow != Now::No;
    if ((!Settings().on && !now) || !current || disabled) {
        played = 0;
        gBeside.Forget();
        if (now) std::printf("autosavenow: no city, or one that may not be saved now\n");
        gNow = Now::No;
        return;
    }
    if (!counts && !now) return;
    played += step;
    static const char* testInterval = std::getenv("SC4_AUTOSAVEMS");
    const double interval = testInterval ? std::atof(testInterval) : Settings().minutes * 60000.0;
    if (played < interval && !now) return;
    const bool beside = gNow != Now::OnMain && platform::CityRunsAlone();
    if (beside) KeepAutoSave(app, current);   // kept before it waits for anything
    if (!now && (mouseHeld || (beside && nowMs - acted < kQuietMs && played - interval < kLatestMs))) return;
    // Port (simthread): the save comes behind all input made before it. What is still held for the city, and a tool's dialog that has no answer
    // yet, keep it due.
    const platform::CityLockState& lock = platform::CityLockData();
    if (InputHeld() || lock.asking) return;
    static bool saving = false;   // the failure message runs a modal loop: no second autosave from inside it
    if (saving) return;
    if (beside) return gBeside.Ask();
    if (platform::ToolEventQueue().Unfinished()) return;   // a click or a key: SuspendViewInputControls would make it inside the save, and it may leave the city
    const double asked = platform::PerfNowMs();
    const platform::CityExclusive whole("save");   // port (simthread): this is the frame's input boundary; the city is taken for the save
    TakeCameraMail();   // where the drawing's camera went
    platform::FinishCityCalls();   // as every save: what waits for the city comes first
    if (app->GetCity() != current) return;
    look();   // again, as the city is now: a call may have paused it, or a tool asked for a dialog. The save then stays due.
    if (lock.asking || disabled || (!counts && !now)) return;
    played = 0;
    gBeside.Forget();
    saving = true;
    const double began = platform::PerfNowMs();
    // Port (simthread): while the city runs by itself only the script word comes here, with the pictures that the simulation thread would write.
    const SaveBeside::Rest rest = SaveAutoSave(app, current, platform::CityRunsAlone() ? sc4::SavePictures::AllOfFile : sc4::SavePictures::Drawn);
    const std::string failed = rest ? rest() : "";
    NoteAutoSave({.ms = platform::PerfNowMs() - began, .waited = platform::PerfNowMs() - asked, .byMain = true, .failed = failed});
    saving = false;
    if (over) over();   // while the city is still this thread's
}

}  // namespace native
