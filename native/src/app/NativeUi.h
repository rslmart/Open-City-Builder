// Platform glue of the native Metal application (no recovered counterpart on macOS); derived from the early host.
// The game's own UI path: the recovered UI script service reads the window scripts of the game data (the same scripts
// the game uses) and builds the windows through GZCOM and the recovered control classes. This file supplies what those
// recovered classes reach through seams: class makers for GZCOM, the vocabulary / control / interpreter hosts and the
// image loader.
#pragma once
#include <functional>
#include <cstdint>
#include <string>
#include <vector>

#include "app/UiLook.h"
#include "gz/Win.h"
#include "gz/cGZPersistResourceKey.h"

class cGZBuffer;
namespace sc4 { class cISCPropertyHolder; class cSCStringDetokenizer; }
namespace native {
class WinMgr;

// PNG bytes -> a CPU buffer with one reference (the host's ImageIO code supplies it).
using PngDecoder = cGZBuffer* (*)(const std::vector<std::uint8_t>&);
void SetPngDecoder(PngDecoder decoder);

// A bitmap resource {0x856ddbac, group, instance} of the game data as a CPU buffer (ARGB8888), one counted reference; null when no
// package has it. The same decoder serves files (DecodeFunction).
// The bytes of one resource from the game's .dat packages (false when none has it). `from`: the file that had it (empty before the
// game's resource manager is up: a shipped package).
bool LoadResourceBytes(std::uint32_t type, std::uint32_t group, std::uint32_t instance, std::vector<std::uint8_t>& bytes, std::string* from = nullptr);
// A string resource (type 0x2026960b, LTEXT) as UTF-8; false when there is none.
bool LoadLocalizedString(std::uint32_t group, std::uint32_t instance, cIGZString& out);
// SC4LoadExemplarString (Mac i386 0x000d5d94): the string the exemplar's resource-key property points at, run through
// `detokenizer` (the game's string detokenizer when null), as SC4LoadString (0x000d5adc) does. False when the property or
// the string is missing; `out` is then emptied.
bool LoadExemplarString(cIGZString& out, sc4::cISCPropertyHolder* holder, std::uint32_t property,
                        sc4::cSCStringDetokenizer* detokenizer = nullptr);
cGZBuffer* LoadBitmapResource(std::uint32_t group, std::uint32_t instance);
// cSC4App::SetupWinCtrlMgr's stock images (the dialog background, button, slider and scroll bar art) registered with the
// window control manager (SetSystemBMP): each image is loaded and handed to `use`, which takes its own reference.
void ForEachStockControlImage(const std::function<void(std::uint32_t stockId, cGZBuffer* image)>& use);
PngDecoder DecodeFunction();

// Registers the makers, seams and the script service. Needs RunBoot(.., keepAlive = true) to have run (GZCOM, the
// resource manager). Returns false when a step fails (the reason is printed).
bool InitUiScripts(WinMgr* mgr);
// SC4CreateWindowFromScript: the window of script `key` (control id `id`) inside `parent`, one reference, or null.
cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id);
// The modal "Game Options" dialog (cSC4GamePreferencesWinProc); `preferences` is the blob its check boxes mirror.
void RunGameOptionsDialog(std::function<std::uint8_t*()> preferences);
// The modal "Audio Options" dialog (cSC4AudioPreferencesWinProc) over the same blob.
void RunAudioOptionsDialog(std::function<std::uint8_t*()> preferences);
// The modal "Graphic Options" dialog (cSC4VideoPreferencesWinProc) over the same blob.
void RunGraphicOptionsDialog(std::function<std::uint8_t*()> preferences);
// cSC4View3DWin::DoEstablishCityDialog: the city and mayor names and the difficulty, then the city is established. True on OK.
bool RunEstablishCityDialog(cIGZWin* view);
// The game's logical height for the next start (<documents>/display.conf; 0 = none chosen).
int LoadDisplayHeight();
// The window's size and the game's logical height (the main sets them); the resolution choices offered for them.
void SetDisplayGeometry(int windowWidth, int windowHeight, int gameHeight);
bool ResolutionChoice(int index, int& width, int& height);
int CurrentGameHeight();
void SaveDisplayHeight(int height);

// Graphic Options > Display: how the window covers the screen. Kept in display.conf with the logical height.
enum class DisplayMode { Windowed = 0, Borderless = 1, Fullscreen = 2 };
struct FullscreenSize {
    int width = 0, height = 0;
    float refresh = 0;   // Hz; 0 = unknown
    bool operator==(const FullscreenSize&) const = default;
};
// Graphic Options > Renderer: the graphics driver of the next start. Automatic = Vulkan where it runs the game, else OpenGL.
enum class RendererChoice { Automatic = 0, OpenGL = 1, Vulkan = 2 };
struct DisplaySettings {
    int gameHeight = 0;                       // game-height= (0 = none chosen)
    DisplayMode mode = DisplayMode::Windowed;   // display-mode= windowed | borderless | fullscreen
    FullscreenSize size;                      // fullscreen-size= WxH@HZ (Fullscreen only; 0x0 = none chosen)
    RendererChoice renderer = RendererChoice::Automatic;   // renderer= opengl | vulkan (none: automatic)
    std::string effects;                      // effects= the built-in visual effects on (gd::ParseViewEffects: "ao,sharpen,grade,bloom")
    UiLook look = UiLook::Original;           // interface= faithful: the interface's look of the next start (SessionUiLook: the one in use)
};
DisplaySettings LoadDisplaySettings();
void SaveDisplaySettings(const DisplaySettings& settings);
// The platform's window, set by the main: the display's fullscreen sizes (largest first, one per size at its highest refresh),
// the mode it runs in now, and the switch (true when the window took the mode). Unset: the dialog offers no Display choice.
struct DisplayModeHost {
    std::function<std::vector<FullscreenSize>()> sizes;
    std::function<DisplayMode(FullscreenSize& size)> current;
    std::function<bool(DisplayMode mode, const FullscreenSize& size)> apply;
};
void SetDisplayModeHost(DisplayModeHost host);
const DisplayModeHost& GetDisplayModeHost();
}  // namespace native
