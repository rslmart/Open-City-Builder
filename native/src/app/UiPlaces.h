// The places of the look "Modern" (app/UiLook.h): the city's own windows in one low bar along the bottom, and what they open on top of
// it. Only the texts of the window scripts change, as the last step before they are read (NativeMods.cpp ScriptSource): the areas of the
// bar's parts, the grounds behind them, and the hidden child (id 0xaaaa) by which the game lays a window against another or against an
// edge of the screen. Every control keeps its id, and so its command, key and tip.
#pragma once
#include <cstdint>
#include <string>

namespace native {

// Decides, before a city's first window: with "Modern" the city has the bar, if the screen has room for it (1280 x 720), no tutorial
// runs (its pages point at the old places) and the bar's scripts are the game's own (a pack that brings its own panel has its own
// places). A pack may bring the texts for one size of the screen alone: then there is no bar at that size. Without the bar the city looks "Faithful". Answers gz::g_lowBar.
int StartLowBar(int width, int height, bool tutorial);

// Gives the windows of one script their places; of what the bar opens, a pack's own text keeps all but its anchor. False: not one of the table's, or no bar; the text is as it was.
bool UiPlaces(std::uint32_t group, std::uint32_t script, std::string& text);

namespace lowbar {
constexpr int kHeight = 84, kPanelWidth = 500, kRise = 110;   // the panel's round map stands out above the bar by kRise
constexpr int kMinWidth = 1280, kMinHeight = 720, kWideFrom = 1440;

// Our pictures for the bar alone (UiLook.cpp): in no package of the game, so only the table asks for them.
constexpr std::uint32_t kPictures = 0x0cb0ba84;
enum Picture : std::uint32_t { kGround = 1, kPanel, kNarrow, kWide, kGod, kMayor, kSims, kAsk, kTrips, kMore, kDemand, kBox, kMarked, kPointed, kScrollUp, kScrollDown };

// The demand bars: their windows (UiPlaces.cpp) and the tracks behind them (UiLook.cpp). Clear of the pause frame along the edge.
constexpr int kBarsTop = 25, kBarsHeight = 52;

constexpr int kGap = 4, kEdge = 8;   // between the bar and what stands on it; between a box's edge and what is in it

// The shelf (sc4/View3DWin.cpp): a tool's buildings in columns, a few rows of them, between the panel's map and the windows at the right.
// The tool's groups are one row of buttons, on the bar or, while a list is open, on the shelf. A menu with the window `kMark` is such a
// row: the mark lies behind the open group's button.
constexpr std::uint32_t kMark = 0x0cb0ba85;
constexpr int kShelfRows = 3, kEntryHeight = 50, kGroupsHeight = 54, kScrollWidth = 24;
struct Shelf { int left, top, right, bottom, columns; };
constexpr Shelf ShelfFor(int width, int height, int rows = kShelfRows) {
    const int left = 196, right = width - 554, bottom = height - kHeight - kGap;
    return {left, bottom - rows * kEntryHeight - 2 * kEdge, right, bottom, (right - left - 2 * kEdge - kScrollWidth) / 160};
}

// The mayor's figures at the bar's right end: in one column, or in two where there is room.
struct Figures { int width, fundsX, fundsY, peopleX, peopleY, ratingX, ratingY, meterY, demandX, buttonsX; Picture ground; };
constexpr Figures kNarrowFigures{340, 16, 40, 30, 61, 4, 2, 27, 178, 226, kNarrow}, kWideFigures{506, 14, 16, 28, 48, 168, 12, 42, 342, 392, kWide};
constexpr const Figures& FiguresFor(int width) { return width < kWideFrom ? kNarrowFigures : kWideFigures; }
}  // namespace lowbar

}  // namespace native
