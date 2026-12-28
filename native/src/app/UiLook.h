// The look of the game's interface (port): Original, or Faithful, the port's own drawings in the places and sizes of the old
// pictures. A picture is ours when the look is not Original, there is a recipe for it (UiLook.cpp) and the game's own files would
// have given it: a picture from a player's pack always wins. With Original every function here answers at once.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "app/UiKit.h"

namespace native {

enum class UiLook { Original = 0, Faithful = 1 };   // display.conf: interface= faithful (none or unknown: Original)

// The look in use, set once at start; the choice for the next start is DisplaySettings::look.
UiLook SessionUiLook();
void SetSessionUiLook(UiLook look);

// Our picture for {group, instance}, one counted reference, or null: the caller shows the one it found. `file` is where that one
// is (empty: the shipped packages, read before the game's resource manager is up), `gameData` the folder of the game's own files,
// with its last slash.
cGZBuffer* UiLookPicture(std::uint32_t group, std::uint32_t instance, const std::string& file, const std::string& gameData);

// A window script about to be read: the buttons that show one of our pictures blend its smooth edges with what is under them.
bool UiLookScript(std::string& text);

const std::vector<uikit::Recipe>& UiLookRecipes();

}  // namespace native
