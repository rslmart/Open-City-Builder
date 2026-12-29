// The "Search" window (ours): a small panel with one text line and a list of every building that the menus could offer; the words typed
// narrow it, Enter or a click takes a building's place tool. The city is read by its owner, in parts (sc4::SearchRead).
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

class cIGZWin;
namespace sc4 { class cSC4View3DWin; }

namespace native {

// The UI script of the window (no package holds this instance: app/NativeMods.cpp makes it from the player's own) and the ids in it.
constexpr std::uint32_t kSearchScript = 0x0cbc4f20u;
constexpr std::uint32_t kSearchWindow = 0x0cbc4f21u, kSearchLine = 0x0cbc4f22u, kSearchList = 0x0cbc4f23u, kSearchScroll = 0x0cbc4f24u,
                        kSearchNote = 0x0cbc4f25u, kSearchPlate = 0x0cbc4f27u;
// Per row: the mark behind it, the icon, the name, the price.
constexpr std::uint32_t kSearchMark = 0x0cbc4f30u, kSearchIcon = 0x0cbc4f40u, kSearchName = 0x0cbc4f50u, kSearchPrice = 0x0cbc4f60u;
constexpr int kSearchRows = 6, kSearchRowHeight = 46, kSearchWidth = 411, kSearchHeight = 412;

// Lower case, without accents (UTF-8 in and out): what a name and the typed words are compared in.
std::string SearchFold(std::string_view text);

// The window's script, from the lines of the Select A Bridge chooser (frame, title, list frame, scroll bar, picture) and of the New
// Region dialog (the name field and a text). False: one of them is not as shipped.
bool SearchScript(const std::string& chooser, const std::string& newRegion, std::string& out);
// Builds the window in the city view from its script and puts it to work.
void OpenSearch(sc4::cSC4View3DWin& view);
// Puts a window that has those ids, a child of the view, to work (a test builds its own).
void AttachSearch(sc4::cSC4View3DWin& view, cIGZWin& window);

}  // namespace native
