// The "Figures" panel (ours): a small window in the city view with the city's figures that the player ticked, always in view. It shows
// the published figures (app/ShownCity.h), so it needs no city, takes no keyboard focus and keeps its place and ticks in display.conf.
#pragma once
#include <cstdint>
#include <string>

#include "app/ShownCity.h"

class cIGZWin;
namespace sc4 { class cSC4View3DWin; }

namespace native {

// The UI script of the window (no package holds this instance: app/NativeMods.cpp makes it from the player's own) and the ids in it.
constexpr std::uint32_t kFiguresScript = 0x0cbc4f80u;
constexpr std::uint32_t kFiguresWindow = 0x0cbc4f81u, kFiguresButton = 0x0cbc4f82u;
// Per figure: its name, its number, its tick in the list. Date, people, money, mayor rating, then the demands, then the three lines
// "Out of work" of the mod "realistic", by wealth (shown with it only).
constexpr std::uint32_t kFigureName = 0x0cbc4f90u, kFigureValue = 0x0cbc4fb0u, kFigureTick = 0x0cbc4fd0u;
constexpr int kFirstWorkFigure = 4 + static_cast<int>(std::size(kShownDemands));
constexpr int kFigureCount = kFirstWorkFigure + 3;
// Ticked from the start: the saved line holds these three the other way round, so that one kept from before them has them ticked.
constexpr std::uint32_t kWorkTicks = 7u << kFirstWorkFigure;
constexpr int kFiguresWidth = 240, kFiguresListWidth = 360;

// What the panel asks of the game: plain values and the language's forms of them.
struct FiguresHost {
    virtual ~FiguresHost() = default;
    virtual CityFigures Shown() = 0;
    virtual std::string Text(std::uint32_t group, std::uint32_t id) = 0;   // a string of the game's
    virtual std::string Number(std::int64_t value) = 0;
    virtual std::string Money(std::int64_t value) = 0;
    virtual std::string Date(int day, int month, int year) = 0;
    virtual std::string LoadSettings() = 0;   // display.conf's figures= line
    virtual void SaveSettings(const std::string& line) = 0;
    virtual cIGZWin* NewWindow(sc4::cSC4View3DWin& view);   // from kFiguresScript; the caller releases it
};

// What is kept: whether it is open, where the player put it (-1: the upper right) and what is ticked (a bit per figure; date, people,
// money, the residents' three demands and "Out of work"). A line that is not as written gives this.
struct FiguresChoice {
    bool open = false;
    int x = -1, y = -1;
    std::uint32_t ticks = 0x77 | kWorkTicks;
};
FiguresChoice ParseFigures(const std::string& line);
std::string FormatFigures(const FiguresChoice& choice);

// The window's script, from the lines of the Select A Bridge chooser (window, title, button) and of Play Options (a text and a check
// box), with a plain frame of the game's for a picture. False: one of them is not as shipped.
bool FiguresScript(const std::string& chooser, const std::string& options, std::string& out);
// The key's command: opens the panel in a founded city, closes it if it is there.
void ToggleFigures(sc4::cSC4View3DWin& view, FiguresHost& host);
// A city view is up: the panel that was left open is there again (hidden until the city is founded).
void RestoreFigures(sc4::cSC4View3DWin& view, FiguresHost& host);

}  // namespace native
