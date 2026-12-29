// The look of the game's interface (port): Original; Faithful, the port's own drawings in the places and sizes of the old
// pictures; or Modern, the same drawings with the city's windows in one low bar (app/UiPlaces.h). A picture is ours when the look is
// not Original, there is a recipe for it (UiLook.cpp) and the game's own files would have given it: a picture from a player's pack
// always wins. With Original every function here answers at once.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "app/UiKit.h"

namespace native {

enum class UiLook { Original = 0, Faithful = 1, Modern = 2 };   // display.conf: interface= faithful, modern (none or unknown: Original)

// The look in use, set once at start; the choice for the next start is DisplaySettings::look.
UiLook SessionUiLook();
void SetSessionUiLook(UiLook look);

// Our picture for {group, instance}, one counted reference, or null: the caller shows the game's or the pack's.
cGZBuffer* UiLookPicture(std::uint32_t group, std::uint32_t instance);
// The same for the city view's button that brings a hidden panel back; UiLookPicture leaves its picture as it is.
cGZBuffer* UiLookPanelArrow(std::uint32_t group, std::uint32_t instance);

// A window script about to be read: the buttons that show one of our pictures blend its smooth edges with what is under them.
bool UiLookScript(std::string& text);

const std::vector<uikit::Recipe>& UiLookRecipes();

// The game's own packages give this resource: SimCity_1.dat and its like, right in the game's folder. Any other file that has it (a pack
// in a Plugins folder or next to the packages, a mod, another language) wins.
bool UiLookShipped(std::uint32_t type, std::uint32_t group, std::uint32_t instance);

}  // namespace native
