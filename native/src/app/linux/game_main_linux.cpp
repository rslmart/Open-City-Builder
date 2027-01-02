// sc4_game on Linux — game_main.mm's twin: the recovered cSC4App boots against the game data; its application window
// (cWinSC4App) creates the splash and region screens from the game's own UI scripts; every window draws through the game's
// own draw context into cIGZGDriver, here cGLGDriver (OpenGL 3.3 core) in an SDL3 window. No audio output yet.
//
//   sc4_game                      open a window
//   sc4_game --shot out.png [--frames N]   run N frames (default 120) in a hidden window and write the frame as a PNG
//   sc4_game --script scenarios/first_city.txt   run a scenario in a hidden window (see RunScenario); exit code 0 = it held
//
// The game data: $SC4_GAME_CONTENTS (a folder with GameData/ inside), else game/ in the repository (platform/GameDataPath).
#include "platform/CityLock.h"
#include "app/NativeSimThread.h"
#include "platform/CrashLog.h"
#include "platform/SystemInfo.h"
#if defined(_WIN32)
#include "ocb_windows.h"
// On a laptop with two graphics cards the drivers hand the dedicated one to a program that exports these two values.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif
#include <deque>
#include <SDL3/SDL.h>
#include <epoxy/gl.h>
#ifdef __APPLE__
#include <CoreVideo/CVDisplayLink.h>
#include <OpenGL/OpenGL.h>
#endif
#include <png.h>

#include <algorithm>
#include <atomic>
#include <ctime>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <filesystem>
#include <sys/stat.h>
#include <fnmatch.h>
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define OCB_ASAN 1
#endif
#endif
#if !defined(OCB_ASAN) && defined(__SANITIZE_ADDRESS__)
#define OCB_ASAN 1
#endif
#if defined(OCB_ASAN)
#include <sanitizer/lsan_interface.h>
#else
#define OCB_ASAN 0
#endif
#include <fstream>
#include <iterator>
#include <map>
#include <tuple>
#include <typeinfo>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "gz/CheatCodeManager.h"
#include "gz/GZCOMDirector.h"
#include "rz/cRZCOMDllDirector.h"
#include "rz/cRZCallbackTimer.h"
#include "platform/GameDataPath.h"
#include "platform/PointerState.h"
#include "platform/RefreshWait.h"
#include "sc4/MotionLog.h"
#include "sc4/PowerLineTool.h"
#include "sc4/WinMapView.h"
#include "sc4/EffectsManager.h"
#include "sc4/AutoHelpers.h"
#include "sc4/SLString.h"
#include "sc4/DynamicParticleEffect.h"
#include "sc4/DynamicParticleSystem.h"
#include "rz/LanguageManager.h"
#include "rz/cRZSysServPtr.h"
#include "sc4/Simulator.h"
#include "sc4/RegionDialogs.h"
#include "sc4/ModelMaker.h"
#include "app/NativeConstruction.h"
#include "app/NativeExemplarPatches.h"
#include "app/NativeAutoSave.h"
#include "app/NativeCitySave.h"
#include "app/NativeCheetahSpeed.h"
#include "app/NativeLotFill.h"
#include "app/NativeFigures.h"
#include "app/NativeMods.h"
#include "app/NativeNam.h"
#include "app/NativeDllMods.h"
#include "app/NativeLuaExtensions.h"
#include "app/NativeCustomBudgetDepartments.h"
#include "app/NativeGamePause.h"
#include "app/NativeInput.h"
#include "app/NativeTerrainView.h"
#include "app/NativeTutorial.h"
#include "app/NativeGlyphTextures.h"
#include "app/NativeCitySystems.h"
#include "app/NativeSnapshot.h"
#include "app/NativeCheats.h"
#include "app/NativeTraffic.h"
#include "app/NativeKeyboard.h"
#include "rz/cRZKeyboard.h"
#include "gz/CommandServer.h"
#include "gz/LogService.h"
#include "sc4/SmallWinProcs.h"
#include "sc4/WinSmallViews.h"
#include "gz/WinUtils.h"
#include "app/NativeNetworkManager.h"
#include "app/NativeNetworkTool.h"
#include "app/NativePlaceLot.h"
#include "app/NativeWinControls.h"
#include "app/NativeNetworkLots.h"
#include "app/NativeUnderground.h"
#include "app/NativeBudgetUi.h"
#include "app/NativeAnimationCoordinator.h"
#include "app/NativeGameData.h"
#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "sc4/cSC4City.h"
#include "sc4/DemandSimulator.h"
#include "app/NativeBuildingDevelopment.h"
#include "app/NativeGrowthDevelopers.h"
#include "app/NativeLotConstruction.h"
#include "app/NativeAnimationTicks.h"
#include "app/NativeIntro.h"
#include "platform/PerfLog.h"
#include "platform/DetTrace.h"
#include "platform/MainThread.h"
#include "platform/SimClock.h"
#include "platform/SimProfile.h"
#include "platform/ToolEvents.h"
#include "sc4/CameraControl.h"
#include "sc4/FittedName.h"
#include "sc4/FloraSimulator.h"
#include "sc4/Render3D.h"
#include "app/NativeCityView.h"
#include "app/NativeSimHosts.h"
#include "app/NativeDisasterTools.h"
#include "app/NativeGroundScene.h"
#include "app/NativeSceneTextures.h"
#include "app/NativeModelMaker.h"
#include "app/NativeFonts.h"
#include "app/NativeGraphics.h"
#include "app/NativeRegion.h"
#include "app/NativeRegionScreen.h"
#include "app/NativeFlora.h"
#include "app/NativeUi.h"
#include "app/NativeWinMgr.h"
#include "app/NativeWinSC4App.h"
#include "gz/BufferFontRenderer.h"
#include "gz/cGZMessageServer.h"
#include "gz/cGZMessageServer2.h"
#include "gz/cGZInputMessages.h"
#include "gz/cGZPersistResourceManager.h"
#include "gz/DrawFontRenderer.h"
#include "gz/GZFont.h"
#include "gz/DrawSystem.h"
#include "gz/GZFramework.h"
#include "app/NativeRenderProperties.h"
#include "gz/Cursor.h"
#include "gz/FontSys.h"
#include "gz/RZServices.h"
#include "gz/WinCtrlMgr.h"
#include "gz/WinFont.h"
#include "rz/COMDirectors.h"
#include "gz/WinTextEdit.h"
#include "gz/WinStyle.h"
#include "render/gd/GLGDriver.h"
#if !defined(OCB_NO_VULKAN)
#include "render/gd/VKGDriver.h"
#include <SDL3/SDL_vulkan.h>
#endif
#include "app/NativeAutomata.h"
#include "app/NativeLighting.h"
#include "app/NativeJobs.h"
#include "app/NativeRuntimeWire.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewInputControlNetworkTool.h"
#include "sc4/ViewInputControlZone.h"
#include "sc4/ViewInputControlPlaceLot.h"
#include "sc4/WinCatalogView.h"
#include "sc4/CatalogItem.h"
#include "gz/WinBtn.h"
#include "gz/WinCombo.h"
#include "gz/WinListBox.h"
#include "gz/WinGrid.h"
#include "gz/WinOptGrp.h"
#include "gz/WinScrollbar.h"
#include "gz/WinSlider.h"
#include "gz/WinSpinner.h"
#include "gz/WinTreeView.h"
#include "sc4/ViewInputControlGameOfLife.h"
#include "sc4/ViewInputControlTollBooth.h"
namespace native { sc4::cSC4ViewInputControl* NativeViewCurrentControl(); }   // NativeView3DWinHost.cpp
#include "sc4/ViewInputControlQuery.h"
#include "gz/FontServices.h"
#include "sc4/App.h"
#include "sc4/RegionalCity.h"
#include "sc4/SC4UI.h"
#include "sc4/SLBuffer.h"
#include "sc4/RenderProperties.h"
#include "sc4/ServiceLocator.h"
#include "sc4/StaticScene.h"
#include "render/gd/CardDifference.h"
#include "render/scene/CityBase.h"
#include "sc4/WinLocationSaver.h"
#include "rz/cRZMessage2Standard.h"
#include "app/NativeEffects.h"
#include "sc4/WinRegionScreen.h"
#include "sc4/WinRegionScroll.h"
#include "sc4/WinSC4App.h"
#include "sc4/WinSplashScreen.h"
#include "app/NativeZoneTool.h"
#include "app/NativeRegionExtras.h"
#include "app/NativeAudio.h"
#include "app/NativeAudioDirector.h"
#include "app/PictureParts.h"
#include "app/PlotWindows.h"
#include "app/ScriptTick.h"
#include "app/ToolDialog.h"
#include "sc4/AudioPreferencesWinProc.h"
#include "app/NativeDemolition.h"
#include "app/NativePower.h"
#include "app/InputTimes.h"
#include "app/ScriptView.h"
#include "app/ShownCity.h"
#include "sc4/Demolition.h"

namespace linuxapp {   // StubClock.cpp: the game's stub SDL clock and timer
double NowMs();
std::uint32_t GameTicks();   // SDL_GetTicks as the recovered code reads it
void InstallStubClock();
void PumpTimers(unsigned sides = ~0u);   // cRZCallbackTimer::Side
}  // namespace linuxapp

namespace {

using linuxapp::NowMs;
using linuxapp::PumpTimers;

// The game's (logical) resolution: the UI lays out in it and every rectangle it draws is in it. The frame target is the
// window's pixel size; the driver scales the game's rectangles onto it (the UI scale = pixels / logical).
int gW = 1024, gH = 768;
float gUiDetailX = 1.0f, gUiDetailY = 1.0f;   // window pixels per game pixel (phase 9: text and windows drawn at that detail)

SDL_Window* gWindow = nullptr;
std::unique_ptr<gd::cHostGDriver> gDriver;
bool gUsingGL = true;   // the OpenGL driver (the window swaps its buffers); false: Vulkan (the driver presents)
std::unique_ptr<native::Graphics> gGraphics;
std::unique_ptr<native::WinMgr> gMgr;

// SC4_SCRIPTPRESENT=1: a scenario run shows its window and presents every frame, so its frames are paced like the interactive
// loop's (the swap) instead of by the 4 ms nap.
bool gScriptPresent = false;
// A scenario or shot run (no player): only the scenario verb `focus` changes the window focus. A real focus change of the
// hidden window under Xvfb comes or not with the machine's load, and the game pauses on focus loss (a gate kit sat paused).
bool gScripted = false;
bool gCloseRequested = false;   // the window's close button, Cmd+Q, the system's quit
bool gScriptedCloseAsks = false;   // the verb closewindow: closed as in a player's run
bool gAsksToClose = false;  // HandleCloseRequest presses the quit button now
constexpr Sint32 kScriptedFocus = 0x0cb5;   // SDL_Event window.data1 of the focus verb's events
void Present();
float GameToWindowX(float x);   // a game point in window points (where FramePlacement puts the frame)
float GameToWindowY(float y);
void RunUploads();
void PaceFrame();
void Nap() {
    if (gScriptPresent) { Present(); return; }
    if (platform::FixedStep()) return;   // a counted clock: nothing waits on the machine's
    if (!platform::OwnsCityLock()) {
        RunUploads();
        PaceFrame();
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
}
// A test script's own waits: the game's clock in a fixed-step run (so a wait is a fixed number of frames), else the machine's.
double ScriptNowMs();

// ---- fonts: the recovered cGZFont over FreeType, drawing through the surface's context --------------------------------------
native::FreeTypeFontHost* gFontHost;

struct DrawFontHost final : IDrawFontRendererHost {
    cIGZFontRenderer* CreateBufferFontRenderer() override { auto* r = new cGZBufferFontRenderer(); r->AddRef(); return r; }
    cIGZBuffer* CreateBuffer() override { auto* b = new cGZBuffer(); b->AddRef(); return b; }
    void NativeColorToRGB(std::uint32_t n, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = n >> 16; g = n >> 8; b = n; }
    bool RasterizeScaled(cIGZFont* font, std::uint32_t character, float scale, cGZScaledGlyph& out) override {
        auto* gzFont = dynamic_cast<cGZFont*>(font);
        return gzFont && gzFont->RasterizeScaled(character, scale, out);
    }
} gDrawFontHost;

// The game's fonts: the .mxf files of GameData/Fonts (FreeType reads them through NativeFonts' MXF decoder). The font
// system service (cGZFontSys, RZ::FO()) and the window control manager (RZ::WCM()) are the original's; cSC4App::
// SetupWinCtrlMgr fills the manager with the system fonts and the [Font Styles] of FontStyle.ini. The HTML windows keep
// their own per-size fonts (HtmlFont below).
std::string GameFontsDirectory() {
    return platform::GameDataDir() + "Fonts/";
}

struct FontFile { std::string path, family; bool bold = false, italic = false; };
const std::vector<FontFile>& GameFontFiles() {
    static std::vector<FontFile> files;
    static bool scanned = false;
    if (scanned) return files;
    scanned = true;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(GameFontsDirectory(), error)) {
        std::string ext = entry.path().extension().string();
        for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".mxf") continue;
        FontFile f;
        f.path = entry.path().string();
        std::unique_ptr<IFontFace> face = gFontHost->NewFace(f.path);
        if (!face) continue;
        f.family = face->FamilyName();
        f.bold = (face->StyleFlags() & kFontStyleFlagBold) != 0;
        f.italic = (face->StyleFlags() & kFontStyleFlagItalic) != 0;
        files.push_back(f);
    }
    std::sort(files.begin(), files.end(), [](const FontFile& a, const FontFile& b) { return a.path < b.path; });   // directory order varies
    return files;
}

std::string Squash(const std::string& s) {   // case and space insensitive family names ("StocletITC TT" = "Stoclet ITC TT")
    std::string out;
    for (char c : s) if (c != ' ') out += char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The file of the first listed face that exists, preferring the requested weight / slant.
std::string FindFontFile(const std::string& faces, bool bold, bool italic) {
    std::stringstream list(faces);
    std::string face;
    while (std::getline(list, face, ',')) {
        const std::string want = Squash(face);
        const FontFile* best = nullptr;
        int bestScore = -1;
        for (const FontFile& f : GameFontFiles()) {
            if (Squash(f.family) != want) continue;
            const int score = (f.bold == bold ? 2 : 0) + (f.italic == italic ? 1 : 0);
            if (score > bestScore) { best = &f; bestScore = score; }
        }
        if (best) return best->path;
    }
    return {};
}

cGZFont* MakeFont(const std::string& path, std::uint32_t size) {
    auto* font = new cGZFont(gFontHost);
    font->AddRef();
    font->SetFilePath(cRZString(path.c_str()));
    font->SetSize(size);
    font->SetAntialiasing(3);
    font->SetCodePage(8);
    font->SetRenderer(new cGZDrawFontRenderer(&gDrawFontHost));
    return font;
}

// What the font system service (cGZFontSys) needs from the platform: files and directories through the standard
// library, the FreeType host for faces, and new cGZFont objects drawn through the surface's context.
class FontSysHost final : public IFontSysHost {
public:
    IFontRasterizer* Rasterizer() override { return gFontHost->Rasterizer(); }
    bool FileExists(const cIGZString& path) override { return gFontHost->FileExists(path); }
    bool GetPathExtension(const cIGZString& path, cIGZString& extension) override { return gFontHost->GetPathExtension(path, extension); }
    std::uint32_t GetCurrentLanguage() override { return gFontHost->GetCurrentLanguage(); }
    void NativeColorToRGB(std::uint32_t n, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { gFontHost->NativeColorToRGB(n, r, g, b); }
    std::uint32_t RGBToNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return gFontHost->RGBToNativeColor(r, g, b); }
    bool ReadFileHeader(const cIGZString& path, void* buffer, std::uint32_t count) override {
        std::ifstream file(std::string(path.ToChar(), path.Strlen()), std::ios::binary);
        return file.read(static_cast<char*>(buffer), count) && std::uint32_t(file.gcount()) == count;
    }
    // cRZDirectory's entry filter: '*' any run, '?' any one character, compared without case.
    void ListDirectoryFiles(const cIGZString& directory, const cIGZString& filter, std::list<cRZString>& out) override {
        std::string pattern(filter.ToChar(), filter.Strlen());
        for (char& c : pattern) c = char(std::tolower(static_cast<unsigned char>(c)));
        std::error_code error;
        std::vector<std::string> names;
        for (const auto& entry : std::filesystem::directory_iterator(std::string(directory.ToChar(), directory.Strlen()), error)) {
            if (!entry.is_regular_file(error)) continue;
            std::string name = entry.path().filename().string();
            std::string lower = name;
            for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (fnmatch(pattern.c_str(), lower.c_str(), 0) == 0) names.push_back(name);
        }
        std::sort(names.begin(), names.end());   // directory order varies between file systems
        for (const std::string& name : names) out.emplace_back(name.c_str());
    }
    cIGZFont* CreateFontObject() override {
        auto* font = new cGZFont(gFontHost);
        font->AddRef();
        return font;
    }
    int GetCurrentFrameworkCodePage() override { return 8; }
} gFontSysHost;

bool InitFont() {
    gFontHost = new native::FreeTypeFontHost();
    return gFontHost->Ok();
}

// The cursor platform of the recovered cursor classes (gz/Cursor.h) over SDL: a loaded game cursor becomes a named SDL
// color cursor (the Mac build's named cursor path: ARGB pixels, the masked ones transparent), the system cursor indices
// map to SDL's system cursors, a buffer handed in as a hardware cursor becomes a color cursor of its pixels.
class CursorPlatform final : public gz::ICursorPlatform {
public:
    cIGZBuffer* CreateBuffer() override { auto* b = new cGZBuffer(); b->AddRef(); return b; }
    void SetHardwareCursor(cIGZBuffer* buffer, int hotX, int hotY) override {
        if (!buffer) return;
        auto* gz = static_cast<cGZBuffer*>(buffer);
        const int w = int(gz->Width()), h = int(gz->Height());
        std::vector<std::uint32_t> pixels(std::size_t(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) pixels[std::size_t(y) * w + x] = gz->GetPixel(x, y);
        SDL_Cursor* cursor = MakeCursor(pixels.data(), w, h, w * 4, hotX, hotY);
        if (!cursor) return;
        if (hardware_) SDL_DestroyCursor(hardware_);
        hardware_ = cursor;
        SDL_SetCursor(cursor);
        gz::gMacHardwareCursorSet = true;
    }
    void SetSystemCursor(int index) override {
        // the Windows-95 style stock cursors in cRZSystemCursorW95's order: arrow, I-beam, wait, cross, up arrow, the four
        // sizing shapes, size all, no, app starting, help
        static constexpr SDL_SystemCursor kMap[] = {SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_WAIT,
            SDL_SYSTEM_CURSOR_CROSSHAIR, SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE,
            SDL_SYSTEM_CURSOR_EW_RESIZE, SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NOT_ALLOWED,
            SDL_SYSTEM_CURSOR_PROGRESS, SDL_SYSTEM_CURSOR_DEFAULT};
        const SDL_SystemCursor which = index >= 0 && index < int(std::size(kMap)) ? kMap[index] : SDL_SYSTEM_CURSOR_DEFAULT;
        SDL_Cursor*& cursor = system_[which];
        if (!cursor) cursor = SDL_CreateSystemCursor(which);
        if (cursor) SDL_SetCursor(cursor);
    }
    void SetNamedCursor(const char* name) override {
        auto it = named_.find(name ? name : "");
        if (it == named_.end()) return;
        SDL_SetCursor(it->second);
        current_ = it->first;
    }
    void AddNamedCursor(const char* name, const std::uint32_t* argb, int width, int height, int stride, double hotX, double hotY) override {
        (void)stride;   // the pixels come packed, one row of `width` after another
        SDL_Cursor* cursor = MakeCursor(argb, width, height, width * 4, int(hotX), int(hotY));
        if (!cursor) return;
        SDL_Cursor*& slot = named_[name ? name : ""];
        if (slot) SDL_DestroyCursor(slot);
        slot = cursor;
    }
    void ShowCursor() override { SDL_ShowCursor(); }
    void HideCursor() override { SDL_HideCursor(); }
    std::size_t NamedCount() const { return named_.size(); }
    const std::string& Current() const { return current_; }
private:
    static SDL_Cursor* MakeCursor(const std::uint32_t* argb, int w, int h, int pitch, int hotX, int hotY) {
        SDL_Surface* surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_ARGB8888, const_cast<std::uint32_t*>(argb), pitch);
        if (!surface) return nullptr;
        SDL_Cursor* cursor = SDL_CreateColorCursor(surface, hotX, hotY);
        SDL_DestroySurface(surface);
        return cursor;
    }
    std::map<std::string, SDL_Cursor*> named_;
    std::map<SDL_SystemCursor, SDL_Cursor*> system_;
    SDL_Cursor* hardware_ = nullptr;
    std::string current_;
} gCursorPlatform;

// The window font of a cIGZFont (gz::MakeWinFont): the controls draw on the platform's surfaces through it. The text and
// shadow colors are the font's own (cIGZFont vslots 0x60 / 0x68 of the original's controls).
class WinFont final : public gz::IWinFont {
public:
    explicit WinFont(cIGZFont* f) : font(f) { font->AddRef(); }
    cIGZFont* font;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (--refs_ != 0) return refs_;
        font->Release();
        delete this;
        return 0;
    }
    cIGZFont* AsFont() override { return font; }
    std::uint32_t DefaultTextColor() override { return font->GetFontColor(); }
    std::uint32_t DefaultShadowColor() override { return font->GetFontBackgroundColor(); }
    // cIGZFont [37] 0x94 CharHeight(0, 0), the glyph height (Windows cGZWinBtn::update_text_size 0x009b09b7); [35] 0x8c
    // GetLineHeight (with the line spacing) is GlyphHeight.
    std::int16_t LineHeight(int, int) override { return std::int16_t(font->CharHeight(nullptr, 0)); }
    int GlyphHeight() override { return font->GetLineHeight(); }
    std::uint32_t FitLength(const char* t, std::uint32_t n, int width, int) override {   // [42] CalculateCharsToFitInWidth
        return font->CalculateCharsToFitInWidth(t, n, std::uint32_t(width), nullptr);
    }
    std::uint32_t MeasureTextWidth(const char* t, std::uint32_t n, std::uint32_t* visible) override {   // [49] GetStringVisibleWidth
        std::uint32_t unused = 0;
        return std::uint32_t(font->GetStringVisibleWidth(t, n, visible ? *visible : unused));
    }
    int CountLines(const char* t, std::uint32_t n, int width) override { return int(font->CalculateNumberOfLines(t, n, std::uint32_t(width))); }
    int WrappedWidth(const char* t, std::uint32_t n, int width) override { return int(font->CalculateWidthOfLines(t, n, std::uint32_t(width))); }
    void MeasureText(const char* t, std::uint32_t n, cRZRect& out) override { font->TextArea(t, n, out); }
    int TextWidth(const char* t, std::uint32_t n) override { return font->GetStringWidth(t, n); }
    void DrawText(IWinBuffer* target, int x, int y, const char* t, std::uint32_t n, std::uint32_t color, std::uint32_t color2,
                  const cRZRect* clip, int) override {
        font->DrawTextLine(static_cast<native::Buffer*>(target)->AsBuffer(), x, y, t, n, color & 0xffffffu,
                           color2 == gz::kWinUnsetTextColor ? kFontDefaultColor : (color2 & 0xffffffu), clip, nullptr);
    }
    void DrawTextBox(IWinBuffer* target, const cRZRect& box, const char* t, std::uint32_t n, std::uint32_t alignment, std::uint32_t color,
                     std::uint32_t color2, const cRZRect* clip, int) override {
        font->DrawTextParagraph(static_cast<native::Buffer*>(target)->AsBuffer(), box, t, n, int(alignment), color & 0xffffffu,
                                color2 == gz::kWinUnsetTextColor ? kFontDefaultColor : (color2 & 0xffffffu), clip, nullptr);
    }
private:
    std::uint32_t refs_ = 1;
};
gz::IWinFont* MakeWinFont(cIGZFont* font) { return new WinFont(font); }

// The controls' font seam (gz::WinFontSource) answers from RZ::WCM(): the system font of a style id (RZ::WCM() vslot 0x28),
// a style id by name from the manager's font mappings. The port's controls ask for a style even when it was never
// registered; those get the default system font 0x68963c4c.
struct FontSource final : gz::IWinFontSource {
    gz::IWinFont* Font(std::uint32_t style) override {
        gz::cIGZWinCtrlMgr* controls = RZ::WCM();
        if (!controls) return nullptr;
        gz::IWinFont* font = controls->SystemFont(static_cast<int>(style));
        return font ? font : controls->SystemFont(static_cast<int>(gz::kWinDefaultFontStyle));
    }
    bool Available() override { return RZ::WCM() && RZ::WCM()->SystemFont(static_cast<int>(gz::kWinDefaultFontStyle)); }
    gz::IWinFont* FontByName(const char* name) override {
        const std::uint32_t id = StyleId(name);
        return id ? Font(id) : nullptr;
    }
    // The names are the [Font Styles] keys SetFontStyle registered as font mappings and as words of the font-style
    // vocabulary; the vocabulary compares without case (cGZScriptVocab), and so does this.
    std::uint32_t StyleId(const char* name) override {
        gz::cIGZWinCtrlMgr* controls = RZ::WCM();
        if (!controls || !name) return 0;
        const cRZString wanted(name);
        if (const int id = controls->GetFontMappingID(&wanted)) return static_cast<std::uint32_t>(id);
        auto* manager = dynamic_cast<gz::cGZWinCtrlMgr*>(controls);
        return manager ? static_cast<std::uint32_t>(manager->FontMappingIDIgnoringCase(wanted)) : 0;
    }
} gFontSource;

// RZ::WCM()'s font styles as the edit controls ask for them (cGZWinTextEdit, cGZWinLineInput): the same fonts as the font
// source, as cIGZFont. Without it the edit boxes had no font and crashed painting.
struct StyleManager final : gz::IWinStyleManager {
    cIGZUnknown* GetFontStyle(std::uint32_t style) override {
        gz::IWinFont* font = gFontSource.Font(style);
        return font ? font->AsFont() : nullptr;
    }
} gStyleManager;

// ---- images: PNG through libpng, uncompressed BMP by hand -> a CPU buffer with straight alpha (B, G, R, A in memory) ------
cGZBuffer* NewBuffer(std::uint32_t w, std::uint32_t h) {
    auto* buffer = new cGZBuffer();
    buffer->AddRef();
    buffer->Init(w, h, cGZBufferColorType{kBufferColorARGB8888, 32});
    return buffer;
}

cGZBuffer* DecodeBmpBytes(const std::vector<std::uint8_t>& b) {
    auto u16 = [&](std::size_t o) { return std::uint32_t(b[o] | b[o + 1] << 8); };
    auto u32 = [&](std::size_t o) { return std::uint32_t(b[o] | b[o + 1] << 8 | b[o + 2] << 16 | std::uint32_t(b[o + 3]) << 24); };
    if (b.size() < 54 || b[0] != 'B' || b[1] != 'M') return nullptr;
    const std::uint32_t offset = u32(10), w = u32(18), bpp = u16(28), compression = u32(30);
    const std::int32_t rawH = std::int32_t(u32(22));
    const std::uint32_t h = std::uint32_t(rawH < 0 ? -rawH : rawH);
    if ((bpp != 24 && bpp != 32) || compression != 0 || w == 0 || h == 0 || w > 8192 || h > 8192) return nullptr;
    const std::size_t rowBytes = (std::size_t(w) * (bpp / 8) + 3) & ~std::size_t(3);
    if (offset + rowBytes * h > b.size()) return nullptr;
    cGZBuffer* buffer = NewBuffer(w, h);
    auto* bits = static_cast<std::uint8_t*>(buffer->GetColorSurfaceBits());
    const std::uint32_t stride = buffer->GetColorSurfaceStride();
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* src = &b[offset + rowBytes * (rawH < 0 ? y : h - 1 - y)];
        std::uint8_t* dst = bits + std::size_t(y) * stride;
        for (std::uint32_t x = 0; x < w; ++x, src += bpp / 8, dst += 4) {
            dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 0xff;
        }
    }
    buffer->SetTransparency(buffer->ConvertRGBValueToNative(0xff, 0, 0xff));
    return buffer;
}

// The application's identity on the desktop. SDL makes the identifier the Wayland app_id and the X11 WM_CLASS; the taskbar
// matches it to scripts/install_desktop_entry.sh's desktop entry of the same name, whose Icon= it shows.
constexpr const char* kAppId = "io.github.codingncaffeine.OpenCityBuilder";
#include "app_icon.inc"   // build/generated: art/logo-256.png
#include "platform/LiveCount.h"

// The window's own icon (the title bar, X11 taskbars, and Wayland compositors with xdg-toplevel-icon).
void SetWindowIconFromLogo(SDL_Window* window) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, app_icon_png, app_icon_png_len)) return;
    image.format = PNG_FORMAT_RGBA;
    SDL_Surface* surface = SDL_CreateSurface(int(image.width), int(image.height), SDL_PIXELFORMAT_RGBA32);
    if (!surface) { png_image_free(&image); return; }
    if (png_image_finish_read(&image, nullptr, surface->pixels, png_int_32(surface->pitch), nullptr)) SDL_SetWindowIcon(window, surface);
    SDL_DestroySurface(surface);
}

cGZBuffer* DecodePngBytes(const std::vector<uint8_t>& png) {
    if (png.size() >= 2 && png[0] == 'B' && png[1] == 'M') return DecodeBmpBytes(png);
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, png.data(), png.size())) return nullptr;
    image.format = PNG_FORMAT_BGRA;   // straight (not premultiplied) alpha
    cGZBuffer* buffer = NewBuffer(image.width, image.height);
    auto* bits = static_cast<std::uint8_t*>(buffer->GetColorSurfaceBits());
    const std::uint32_t stride = buffer->GetColorSurfaceStride();
    if (!png_image_finish_read(&image, nullptr, bits, png_int_32(stride), nullptr)) {
        png_image_free(&image);
        buffer->Release();
        return nullptr;
    }
    // The UI art marks its transparent parts in opaque magenta (the city toolbar's tiled background, for one): every image
    // comes with that colour key, as the shipped game shows them.
    buffer->SetTransparency(buffer->ConvertRGBValueToNative(0xff, 0, 0xff));
    return buffer;
}

// ---- cSLBuffer's loader: every bitmap the UI names by resource key or by file ------------------------------------------------
class BufferHost final : public ISLBufferHost {
public:
    bool GetBufferResource(const cGZPersistResourceKey& key, std::int32_t, bool, cIGZBuffer** out) override {
        cGZBuffer* buffer = native::LoadBitmapResource(key.group, key.instance);   // PNG resources decode to ARGB8888, the display's 32-bit type
        *out = buffer;
        return buffer != nullptr;
    }
    bool HasResource(const cGZPersistResourceKey& key) override {
        cGZBuffer* buffer = native::LoadBitmapResource(key.group, key.instance);
        if (buffer) buffer->Release();
        return buffer != nullptr;
    }
    bool PreferOpaque() override { return native::RenderBool(native::kRenderPreferOpaque); }
    bool LoadBufferFromFile(const std::string& path, std::int32_t, cIGZBuffer** out) override {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        *out = DecodePngBytes(bytes);
        return *out != nullptr;
    }
    cIGZBuffer* CreateBuffer() override { auto* b = new cGZBuffer(); b->AddRef(); return b; }
} gBufferHost;

// nSC4UI's services: the script window builder and the window manager (the default host reaches for engine globals the app lacks)
class UiHost final : public nSC4UI::INSC4UIHost {
public:
    bool PopupModalDialogsEnabled() override { return native::PopupDialogsEnabled(); }
    bool LoadExemplarString(cIGZString& out, sc4::cISCPropertyHolder* holder, std::uint32_t property, sc4::cSCStringDetokenizer* detokenizer) override {
        return native::LoadExemplarString(out, holder, property, detokenizer);
    }
    void MakeNumberString(std::int64_t value, cIGZString& out) override { char t[32]; std::snprintf(t, sizeof t, "%lld", (long long)value); out.AssignFromCString(t); }
    cIGZWinMgr* WindowManager() override { return gMgr.get(); }
    cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) override { return native::CreateWindowFromScript(key, parent, id); }
    bool CreateWindowFromScriptAs(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id, std::uint32_t iid, void** out) override {
        cIGZWin* window = CreateWindowFromScript(key, parent, id);
        if (!window) return false;
        const bool ok = window->QueryInterface(iid, out);
        window->Release();
        return ok;
    }
    cSLWinLocationSaver* WindowLocationSaver() override { return static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver); }
    // cSC4AutoGamePause(false, false, true, true) around the message box / dialog (as the recovered default host, sc4/SC4UI.cpp)
    void BeginGamePause() override { sc4::SC4GamePause(true, false, false, true, true); }
    void EndGamePause() override { sc4::SC4GamePause(false, false, false, true, true); }
} gUiHost;

// Repaints a window and everything below it (a plain InvalidateSelf marks one window only).
bool InvalidateTreeCallback(cIGZWin*, std::uint32_t, void* child, void*);
void InvalidateTree(cIGZWin* window) {
    window->InvalidateSelf();
    window->EnumChildren(0x22ba0121, InvalidateTreeCallback, nullptr);
}
bool InvalidateTreeCallback(cIGZWin*, std::uint32_t, void* child, void*) { InvalidateTree(static_cast<cIGZWin*>(child)); return true; }

// Debug: prints the window tree below `window` (id, visibility, area) to a depth.
void DumpTree(cIGZWin* window, int depth, int maxDepth) {
    const cRZRect a = window->GetArea();
    std::printf("%*s id=%08x vis=%d en=%d area=%d,%d,%d,%d kids=%u caption=\"%s\"\n", depth * 2, "", window->GetID(), window->IsVisible(), window->IsEnabled() ? 1 : 0, a.left, a.top, a.right, a.bottom, window->GetChildCount(), window->GetCaption().ToChar());
    if (depth >= maxDepth) return;
    struct Ctx { int depth, max; };
    Ctx ctx{depth + 1, maxDepth};
    window->EnumChildren(0x22ba0121, [](cIGZWin*, std::uint32_t, void* child, void* c) { auto* x = static_cast<Ctx*>(c); DumpTree(static_cast<cIGZWin*>(child), x->depth, x->max); return true; }, &ctx);
}

// Script harness: the first window with `id` that is on screen (it and every parent visible), for ids several windows
// share (the corner mini-map and the hidden map panel's are both 0x4203). Null when none is shown.
cIGZWin* FindShownWindow(cIGZWin* window, std::uint32_t id) {
    if (!window->IsVisible()) return nullptr;
    if (window->GetID() == id) return window;
    struct Ctx { std::uint32_t id; cIGZWin* found; };
    Ctx ctx{id, nullptr};
    window->EnumChildren(0x22ba0121, [](cIGZWin*, std::uint32_t, void* child, void* c) {
        auto* x = static_cast<Ctx*>(c);
        // EnumChildren visits every child whatever the callback answers: keep the first match
        if (!x->found) x->found = FindShownWindow(static_cast<cIGZWin*>(child), x->id);
        return true;
    }, &ctx);
    return ctx.found;
}

// Script harness (6n press sweep): the first shown button under `w` captioned Close, Cancel, OK or Done: how a player
// closes a dialog the scripted modal cancel left on screen.
cIGZWin* FindCloseButton(cIGZWin* w) {
    if (!w->IsVisible()) return nullptr;
    void* raw = nullptr;
    if (w->QueryInterface(gz::kGZIID_cIGZWinBtn, &raw)) {
        static_cast<gz::cIGZWinBtn*>(raw)->Release();
        const std::string caption = w->GetCaption().ToChar();
        if (caption == "Close" || caption == "Cancel" || caption == "OK" || caption == "Done") return w;
    }
    cIGZWin* found = nullptr;
    w->EnumChildren(0x22ba0121, [](cIGZWin*, std::uint32_t, void* child, void* c) {
        auto* f = static_cast<cIGZWin**>(c);
        if (!*f) *f = FindCloseButton(static_cast<cIGZWin*>(child));
        return true;
    }, &found);
    return found;
}

// SC4_MODALCLOSE: the release of the close click, pushed on the next modal frame
SDL_Event gModalCloseRelease{};
bool gModalCloseReleasePending = false;

// ---- the frame loop ---------------------------------------------------------------------------------------------------------
[[maybe_unused]] native::HostWinSC4App* gAppHost = nullptr;
std::string gIntroSwitch;   // the game's -intro:<value> switch (scenarios and shots default to off)
cGZMessageServer2* gMessages2 = nullptr;   // ticked by the frame loop, as the framework ticks the service in the game
sc4::cWinSC4App* gAppWindow = nullptr;

// ---- phase 6n's press sweep: the state a press is judged by (scenario verbs presssweep and modalsweep) -----------------------
// The outermost windows shown, their parents, every button's toggle, the other input controls' values, the city tool and the
// dialog count, read over the whole main window; SweepStateOf also lists the pressable controls under `root`.
struct SweepState {
    std::set<std::uint32_t> windows;
    std::set<const void*> unnamed;   // shown windows with ID 0 (a catalog menu's frame), by window
    std::map<const void*, const void*> parentOf;   // every shown window's parent, for the outermost new unnamed one
    std::map<std::uint32_t, std::uint32_t> parents;
    std::map<std::uint32_t, bool> toggles;
    std::map<std::uint32_t, std::string> values;
    std::string tool;
    std::string camera;   // the city view's zoom and rotation
    int modal = 0;
};
struct SweepWalk {
    static void Run(cIGZWin* w, SweepState& s, std::vector<std::uint32_t>* buttons) {
        if (!w->IsVisible()) return;
        s.windows.insert(w->GetID());
        if (w->GetID() == 0) s.unnamed.insert(static_cast<const void*>(w));
        s.parentOf[static_cast<const void*>(w)] = static_cast<const void*>(w->GetParentWin());
        if (cIGZWin* parent = w->GetParentWin()) s.parents.emplace(w->GetID(), parent->GetID());
        void* raw = nullptr;
        // SC4_SWEEPKINDS: buttons (default), others (sliders, spinners, list boxes, combos, grids, text
        // fields, scroll bars, tree views, option groups, the mini-map), all
        static const std::string kinds = std::getenv("SC4_SWEEPKINDS") ? std::getenv("SC4_SWEEPKINDS") : "buttons";
        const bool pressable = buttons && w->IsEnabled() && w->GetID() != 0;
        if (w->QueryInterface(gz::kGZIID_cIGZWinBtn, &raw)) {
            auto* button = static_cast<gz::cIGZWinBtn*>(raw);
            // the on state of a button that draws it (style 2, "standard", flips it on every click and never shows it)
            if (button->GetStyle() != 2) s.toggles[w->GetID()] = button->IsOn();
            if (pressable && kinds != "others") buttons->push_back(w->GetID());
            button->Release();
        } else {
            // the other input kinds: each one's value (what a press may change), and a press target when asked
            for (std::uint32_t iid : {0x21325207u /*slider*/, 0x612ce0c3u /*spinner*/, 0x4132242bu /*list box*/,
                                      0x412ce496u /*combo*/, 0xdaa6b9beu /*grid*/, 0x231a1c57u /*text field*/,
                                      0x61325a2du /*scroll bar*/, 0x3ae8bad2u /*tree view*/, 0xa1336cc0u /*option group*/,
                                      0xca318385u /*mini-map*/}) {
                void* other = nullptr;
                if (!w->QueryInterface(iid, &other)) continue;
                std::string value;
                switch (iid) {
                    case 0x21325207u: value = std::to_string(static_cast<gz::cIGZWinSlider*>(other)->GetValue()); break;
                    case 0x612ce0c3u: value = std::to_string(static_cast<gz::cIGZWinSpinner*>(other)->GetValue()); break;
                    case 0x4132242bu: value = std::to_string(static_cast<gz::cIGZWinListBox*>(other)->GetSelection()); break;
                    case 0x412ce496u: value = std::to_string(static_cast<gz::cIGZWinCombo*>(other)->GetSelection()); break;
                    case 0x231a1c57u: { const char* text = static_cast<gz::cIGZWinTextEdit*>(other)->GetText(); value = std::string(text ? text : "").substr(0, 24); break; }
                    case 0x61325a2du: value = std::to_string(static_cast<gz::cIGZWinScrollbar*>(other)->GetValue()); break;
                    case 0x3ae8bad2u: value = std::to_string(static_cast<gz::cIGZWinTreeView*>(other)->GetSelection()); break;
                    case 0xa1336cc0u: value = std::to_string(static_cast<gz::cIGZWinOptGrp*>(other)->GetValue()); break;
                    default: break;
                }
                static_cast<cIGZUnknown*>(other)->Release();
                if (!value.empty() && w->GetID() != 0) s.values[w->GetID()] = value;
                if (pressable && kinds != "buttons") buttons->push_back(w->GetID());
                break;
            }
        }
        std::pair<SweepState*, std::vector<std::uint32_t>*> context(&s, buttons);
        w->EnumChildren(0x22ba0121, [](cIGZWin*, std::uint32_t, void* child, void* c) {
            auto* p = static_cast<std::pair<SweepState*, std::vector<std::uint32_t>*>*>(c);
            Run(static_cast<cIGZWin*>(child), *p->first, p->second);
            return true;
        }, &context);
    }
};
SweepState SweepStateOf(cIGZWin* root, std::vector<std::uint32_t>* buttons) {
    SweepState s;
    SweepWalk::Run(gMgr->GetMainWindow(), s, nullptr);
    if (buttons) { SweepState ignored; SweepWalk::Run(root, ignored, buttons); }
    const platform::CityExclusive onCity("script");   // the city's tool and camera: a sweep's verb runs while the city is free
    sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
    sc4::cSC4ViewInputControl* tool = view ? view->GetCurrentViewInputControl() : nullptr;
    s.tool = tool ? typeid(*tool).name() : "none";
    if (sc4::cSC4CameraControl* camera = view ? view->CameraControl() : nullptr) {
        s.camera = "zoom " + std::to_string(camera->Zoom()) + " rot " + std::to_string(camera->Rotation());
    }
    s.modal = gMgr->modalCount;
    return s;
}
std::string SweepDiff(const SweepState& a, const SweepState& b, bool dialogs = true) {   // dialogs false = a restore check (values left as set)
    std::string out;
    char buffer[32];
    // shown / hidden windows: the outermost of each new or gone subtree (its parent was there before / stays)
    int n = 0;
    for (std::uint32_t id : b.windows) {
        if (a.windows.count(id)) continue;
        auto parent = b.parents.find(id);
        if (parent != b.parents.end() && !a.windows.count(parent->second) && b.windows.count(parent->second)) continue;
        if (n++ < 8) { std::snprintf(buffer, sizeof buffer, " +%08x", id); out += buffer; }
    }
    n = 0;
    for (std::uint32_t id : a.windows) {
        if (b.windows.count(id)) continue;
        auto parent = a.parents.find(id);
        if (parent != a.parents.end() && !b.windows.count(parent->second) && a.windows.count(parent->second)) continue;
        if (n++ < 8) { std::snprintf(buffer, sizeof buffer, " -%08x", id); out += buffer; }
    }
    n = 0;
    for (const auto& [id, on] : b.toggles) {
        auto it = a.toggles.find(id);
        if (it != a.toggles.end() && it->second != on && n++ < 8) { std::snprintf(buffer, sizeof buffer, " t%08x=%d", id, on ? 1 : 0); out += buffer; }
    }
    if (dialogs) {   // values a press changed (a slider, list row, option); a restore does not undo them
        n = 0;
        for (const auto& [id, value] : b.values) {
            auto it = a.values.find(id);
            if (it != a.values.end() && it->second != value && n++ < 8) {
                std::snprintf(buffer, sizeof buffer, " v%08x=", id);
                out += buffer + it->second + ">" + value;
            }
        }
    }
    int shownUnnamed = 0, hiddenUnnamed = 0;
    auto outermost = [](const void* w, const SweepState& now, const SweepState& other) {   // its parent was in `other` too
        auto it = now.parentOf.find(w);
        return it == now.parentOf.end() || other.parentOf.count(it->second) != 0;
    };
    for (const void* w : b.unnamed) shownUnnamed += !a.unnamed.count(w) && outermost(w, b, a) ? 1 : 0;
    for (const void* w : a.unnamed) hiddenUnnamed += !b.unnamed.count(w) && outermost(w, a, b) ? 1 : 0;
    if (shownUnnamed) { std::snprintf(buffer, sizeof buffer, " +%d unnamed", shownUnnamed); out += buffer; }
    if (hiddenUnnamed) { std::snprintf(buffer, sizeof buffer, " -%d unnamed", hiddenUnnamed); out += buffer; }
    if (a.tool != b.tool) out += " tool " + a.tool + "->" + b.tool;
    if (dialogs && a.camera != b.camera) out += " camera " + a.camera + "->" + b.camera;   // a view change stays, as a value does
    if (dialogs && b.modal != a.modal) { std::snprintf(buffer, sizeof buffer, " dialogs %d", b.modal - a.modal); out += buffer; }
    return out;
}

// `w` in game coordinates (its area plus every parent's offset).
cRZRect SweepScreenArea(cIGZWin* w) {
    cRZRect a = w->GetArea();
    const int width = a.right - a.left, height = a.bottom - a.top;
    for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin()) { const cRZRect pa = p->GetArea(); a.left += pa.left; a.top += pa.top; }
    a.right = a.left + width;
    a.bottom = a.top + height;
    return a;
}

// The part of `w` its parents let show (a grid clips its cell windows), in game coordinates; `clipper` = the innermost
// parent that cut it to nothing.
cRZRect SweepVisibleArea(cIGZWin* w, cIGZWin** clipper = nullptr) {
    cRZRect a = SweepScreenArea(w);
    if (clipper) *clipper = nullptr;
    for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin()) {
        const cRZRect pa = SweepScreenArea(p);
        a.left = std::max(a.left, pa.left); a.top = std::max(a.top, pa.top);
        a.right = std::min(a.right, pa.right); a.bottom = std::min(a.bottom, pa.bottom);
        if (a.right - a.left < 3 || a.bottom - a.top < 3) { if (clipper) *clipper = p; break; }
    }
    return a;
}

// The center of the visible part of `w` (where a player clicks) in SDL window points (the game draws at gW x gH logical
// pixels); a window with no visible part gives its own center.
void SweepPoint(cIGZWin* w, float& px, float& py) {
    cIGZWin* clipper = nullptr;
    cRZRect a = SweepVisibleArea(w, &clipper);
    if (clipper) a = SweepScreenArea(w);
    px = GameToWindowX(float((a.left + a.right) / 2));
    py = GameToWindowY(float((a.top + a.bottom) / 2));
}

// A control a parent hides entirely (a grid row scrolled out of view) is scrolled into view one row or column at a time,
// as a player would: 0 = visible, 1 = the grid was scrolled (it lays its rows out again when drawn: wait a frame and ask
// again), 2 = it cannot be shown (the click would land on another window).
int SweepEnsureVisible(cIGZWin* w) {
    cIGZWin* clipper = nullptr;
    SweepVisibleArea(w, &clipper);
    if (!clipper) return 0;
    const cRZRect a = SweepScreenArea(w), pa = SweepScreenArea(clipper);
    if (std::getenv("SC4_SWEEPDEBUG"))
        std::printf("sweep: %08x at %d,%d-%d,%d hidden by %08x %d,%d-%d,%d\n", w->GetID(), a.left, a.top, a.right, a.bottom,
                    clipper->GetID(), pa.left, pa.top, pa.right, pa.bottom);
    void* raw = nullptr;
    if (!clipper->QueryInterface(gz::kGZIID_cIGZWinGrid, &raw) || !raw) return 2;
    auto* grid = static_cast<gz::cIGZWinGrid*>(raw);
    bool scrolled;
    if (a.bottom <= pa.top || a.top >= pa.bottom) scrolled = grid->ScrollCellsVertically(a.bottom <= pa.top ? -1 : 1);
    else scrolled = grid->ScrollCellsHorizontally(a.right <= pa.left ? -1 : 1);
    grid->Release();
    return scrolled ? 1 : 2;
}

// A left click at the center of `w` queued as SDL events (move, press, release); the next PumpEvents delivers it.
void SweepPushClick(cIGZWin* w) {
    float px = 0, py = 0;
    SweepPoint(w, px, py);
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = px; e.motion.y = py;
    SDL_PushEvent(&e);
    for (const SDL_EventType type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
        SDL_Event b{};
        b.type = type; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
        b.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.clicks = 1; b.button.x = px; b.button.y = py;
        SDL_PushEvent(&b);
    }
}

// The dialog sweep (scenario verb `modalsweep FROM ROOT PREPATH`): a dialog runs its own modal loop, under which the scenario
// waits, so its controls are pressed from the modal pump, one step per frame. The next dialog to open after the verb is bound
// (by its window: a dialog it opens is another window and closes on its own as before); after 20 frames the PREPATH buttons
// are clicked (a tab), then every pressable control under ROOT (0 = the dialog) from index FROM is clicked, 10 frames, the
// state compared as presssweep does. Restore = the same control again, then the radio button that was on (no Escape: it
// cancels the dialog). A press that ends the dialog, or a state that will not come back, stops the sweep ("stopped at K");
// sweep.py resumes from K + 1. The dialog's scripted close waits until the sweep is over.
struct ModalSweep {
    enum Phase { Armed, Prepath, Collect, Press, After, Again, Radio, Over };
    Phase phase = Over;
    int from = 0, k = 0, wait = 0, step = 0, scrolls = 0;
    std::uint32_t root = 0, pressed = 0;
    std::vector<std::uint32_t> prepath, buttons;
    cIGZWin* dialog = nullptr;
    SweepState start, before;
    std::string caption, left;
    int stopped = -1;          // the index the sweep stopped at (-1: none)
    bool done = false, unreached = false;
    bool Sweeping() const { return phase != Over && phase != Armed; }
};
ModalSweep gModalSweep;
// Several poses in one run (sweep.py batches): `basecheck` records the state after the city start and later compares with
// it; a difference that Escape does not undo marks the run dirty, and the sweep verbs after it are skipped (the driver runs
// those poses again in a fresh run).
SweepState gSweepBase;
bool gSweepBaseSet = false, gSweepDirty = false;

void ModalSweepStop(int k, const std::string& left) {   // the verb decides: the dialog again from k + 1, or stop
    gModalSweep.stopped = k;
    gModalSweep.left = left;
    gModalSweep.phase = ModalSweep::Over;
}

// One step, from the modal pump of the dialog the sweep is bound to.
void ModalSweepStep() {
    ModalSweep& m = gModalSweep;
    cIGZWin* modal = gMgr->ModalWindow();
    if (m.phase == ModalSweep::Armed && modal) {
        m.dialog = modal;
        m.phase = ModalSweep::Prepath;
        m.wait = 20;
        m.step = 0;
        std::printf("modalsweep: dialog %08x\n", modal->GetID());
    }
    if (!m.Sweeping() || modal != m.dialog) return;
    if (m.wait > 0) { --m.wait; return; }
    auto shown = [&](std::uint32_t id) { return FindShownWindow(m.dialog, id); };
    auto settled = [&](int frames) { m.wait = frames; };
    switch (m.phase) {
        case ModalSweep::Prepath:
            if (m.step < int(m.prepath.size())) {
                if (cIGZWin* w = shown(m.prepath[std::size_t(m.step)])) SweepPushClick(w);
                else std::printf("modalsweep: %08x not shown\n", m.prepath[std::size_t(m.step)]);
                ++m.step;
                settled(10);
                return;
            }
            m.phase = ModalSweep::Collect;
            [[fallthrough]];
        case ModalSweep::Collect: {
            cIGZWin* root = m.root ? shown(m.root) : m.dialog;
            if (!root) { std::printf("presssweep %08x: not shown\n", m.root); m.unreached = true; m.phase = ModalSweep::Over; return; }
            m.buttons.clear();
            m.start = SweepStateOf(root, &m.buttons);
            std::printf("presssweep %08x: %zu buttons, from %d\n", m.root, m.buttons.size(), m.from);
            m.k = m.from;
            m.phase = ModalSweep::Press;
            [[fallthrough]];
        }
        case ModalSweep::Press:
            for (; m.k < int(m.buttons.size()); ++m.k) {
                const std::uint32_t id = m.buttons[std::size_t(m.k)];
                cIGZWin* w = shown(id);
                if (!w || !w->IsEnabled()) { std::printf("press %d %08x: not shown\n", m.k, id); continue; }
                if (const int visible = SweepEnsureVisible(w); visible != 0) {
                    if (visible == 1 && ++m.scrolls < 40) { settled(2); return; }   // the grid scrolled: look again when drawn
                    std::printf("press %d %08x: clipped\n", m.k, id);
                    m.scrolls = 0;
                    continue;
                }
                m.scrolls = 0;
                m.before = SweepStateOf(m.dialog, nullptr);
                m.caption = w->GetCaption().ToChar();
                m.pressed = id;
                SweepPushClick(w);
                m.phase = ModalSweep::After;
                settled(10);
                return;
            }
            m.done = true;
            m.phase = ModalSweep::Over;
            return;
        case ModalSweep::After: {
            const std::string changed = SweepDiff(m.before, SweepStateOf(m.dialog, nullptr));
            std::printf("press %d %08x \"%s\":%s\n", m.k, m.pressed, m.caption.c_str(), changed.empty() ? " nothing" : changed.c_str());
            m.pressed = 0;
            if (changed.empty() || SweepDiff(m.start, SweepStateOf(m.dialog, nullptr), false).empty()) {
                ++m.k;
                m.phase = ModalSweep::Press;
                return;
            }
            if (cIGZWin* again = shown(m.buttons[std::size_t(m.k)])) SweepPushClick(again);   // a toggle or a tab: again
            m.phase = ModalSweep::Again;
            settled(10);
            return;
        }
        case ModalSweep::Again: {
            const std::string left = SweepDiff(m.start, SweepStateOf(m.dialog, nullptr), false);
            std::printf("  after a second click:%s\n", left.empty() ? " restored" : left.c_str());
            if (left.empty()) { ++m.k; m.phase = ModalSweep::Press; return; }
            const SweepState now = SweepStateOf(m.dialog, nullptr);
            for (const auto& [other, on] : m.start.toggles) {   // a radio group: the button that was on
                auto it = now.toggles.find(other);
                if (!on || it == now.toggles.end() || it->second) continue;
                if (cIGZWin* was = shown(other)) SweepPushClick(was);
            }
            m.phase = ModalSweep::Radio;
            settled(10);
            return;
        }
        case ModalSweep::Radio: {
            const std::string left = SweepDiff(m.start, SweepStateOf(m.dialog, nullptr), false);
            std::printf("  after the radio button that was on:%s\n", left.empty() ? " restored" : left.c_str());
            if (left.empty()) { ++m.k; m.phase = ModalSweep::Press; return; }
            std::printf("  the dialog is opened again for the next control\n");
            ModalSweepStop(m.k, left);
            return;
        }
        default:
            return;
    }
}

// After each scenario command: a press that ended the bound dialog (its loop returned mid-press) is reported and stops the
// sweep; a sweep armed for a dialog that never opened says so.
void ModalSweepAfterCommand() {
    ModalSweep& m = gModalSweep;
    if (m.phase == ModalSweep::Over || (m.Sweeping() && gMgr->ModalWindow())) return;
    if (m.phase == ModalSweep::Armed) return;   // the dialog opens with a later command
    if (m.pressed) {
        const std::string changed = SweepDiff(m.before, SweepStateOf(gMgr->GetMainWindow(), nullptr));
        std::printf("press %d %08x \"%s\": dialog ended%s\n", m.k, m.pressed, m.caption.c_str(), changed.c_str());
        m.pressed = 0;
        ModalSweepStop(m.k, " dialog ended");
    } else {
        ModalSweepStop(m.k, " dialog ended by a restore");
    }
}

// What the splash screen reaches outside itself (SPLASH-1): the game's script window builder, the message server, the driver
// clear, and the application window's screen swap.
// The edit boxes' system services: the clipboard and the key state from SDL. The control lowercases A-Z unless shift or caps
// lock reads as down (the original saw upper-case virtual-key characters), so a missing host typed every name in lower case.
struct TextEditHost final : gz::IWinTextEditHost {
    bool ClipboardGetText(cIGZString& out) override {
        if (!SDL_HasClipboardText()) return false;
        char* text = SDL_GetClipboardText();
        if (!text) return false;
        out.AssignFromCString(text);
        SDL_free(text);
        return true;
    }
    void ClipboardSetText(const cIGZString& text) override { SDL_SetClipboardText(text.ToChar()); }
    std::uint32_t ModifierState() override { return std::uint32_t(native::InputMods()); }   // SDL_KMOD_LCTRL | RCTRL = 0xc0
    bool CapsLockOn() override { return (native::InputMods() & SDL_KMOD_CAPS) != 0; }
    bool ShiftDown() override { return (native::InputMods() & SDL_KMOD_SHIFT) != 0; }
} gTextEditHost;

// The grid control's cell windows and scrollbar pictures (gz::IWinGridHost): a cell window's text through cIGZWinTextEdit
// (iid 0x231a1c57, vslots 0x170 / 0x180), a new cGZWinTextEdit for a cell that gets an edit, and the scrollbar image's picture.
class GridHost final : public gz::IWinGridHost {
public:
    bool GetCellWindowText(cIGZWin* window, cIGZString& out) override {
        gz::cIGZWinTextEdit* edit = nullptr;
        if (!window || !window->QueryInterface(gz::kGZIID_cIGZWinTextEdit, reinterpret_cast<void**>(&edit)) || !edit) return false;
        edit->GetText(out);
        edit->Release();
        return true;
    }
    bool SetCellWindowText(cIGZWin* window, const char* text, std::uint32_t length) override {
        gz::cIGZWinTextEdit* edit = nullptr;
        if (!window || !window->QueryInterface(gz::kGZIID_cIGZWinTextEdit, reinterpret_cast<void**>(&edit)) || !edit) return false;
        const bool ok = edit->SetText(text, length, false);
        edit->Release();
        return ok;
    }
    cIGZWin* CreateCellTextEdit(cIGZWinMgr* mgr) override {
        auto* edit = new gz::cGZWinTextEdit(mgr);
        cIGZWin* window = edit->AsIGZWin();
        window->AddRef();
        return window;
    }
    // the grid header forward-declares its own gz::cIGZBuffer: the same object as the window buffer's picture
    gz::cIGZBuffer* AsScrollBarImage(IWinBuffer* image) override { return image ? reinterpret_cast<gz::cIGZBuffer*>(image->AsGZBuffer()) : nullptr; }
} gGridHost;

void OpenRegionScreen() {
    if (!gAppWindow) return;
    platform::LogStep("screen: region view");
    native::LogActiveRegion();
    gAppWindow->CreateRegionScreen();
}

struct SplashHost final : sc4::ISplashScreenHost {
    struct Unknown final : cIGZUnknown {
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
    } graphics;
    cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) override {
        return native::CreateWindowFromScript(key, parent, id);
    }
    cIGZUnknown* GraphicSystemObject() override { return &graphics; }
    cIGZMessageServer2* MessageServer2() override { return SL::spMS2; }
    cIGZMessage2Standard* CreateStandardMessage() override { auto* m = new cRZMessage2Standard(); m->AddRef(); return m; }
    void ClearScreenToBlack() override {
        gDriver->ClearColor(0, 0, 0, 0);
        gDriver->Clear(gd::kClearColor);
    }
    void DestroyCurrentScreen() override {
        std::printf("splash: DestroyCurrentScreen\n");
        if (gAppWindow) gAppWindow->DestroyCurrentScreen();
        ClearScreenToBlack();   // the frame persists between paints; the next screen draws over a clean one
        gMgr->GetMainWindow()->InvalidateSelf();
    }
    void CreateRegionScreen() override { std::printf("splash: CreateRegionScreen\n"); OpenRegionScreen(); }
} gSplashHost;

// The game's sound runs in the interactive game, or with SC4_AUDIO=1 (shots and scenarios stay without it): the game's own
// audio director is installed before the boot (NativeAudioDirector.cpp).
bool gAudioWanted = false;
bool gInteractive = false;   // a player's run (no --script / --shot): the startup alerts show their message box
bool gQuit = false;   // ends the main loop (the window's close button on the region screen, the game's own quit)
void Quit() { gQuit = platform::ToolEventQueue().quit = true; }

// SC4_FRAMEPROF (stderr) / SC4_PERFLOG=<file>: milliseconds spent in each part of every frame, the time since the previous
// frame began (it includes presenting and the window events), the draw count and the city view's scroll state.
struct FrameLaps {
    bool toStderr = std::getenv("SC4_FRAMEPROF") != nullptr;
    bool on = toStderr || platform::PerfLogOn();
    double begin = 0, last = 0, previousBegin = 0;
    std::string line;
    native::PictureParts parts;
    void Part(const char* name) {   // in no frame line: only a long picture's own
        if (platform::PerfLogOn()) parts.Part(name);
    }
    void Start() {
        if (!on) return;
        if (platform::PerfLogOn()) {
            if (const std::string longOne = parts.Start(); !longOne.empty()) platform::PerfNote("%s", longOne.c_str());
        }
        platform::groundFrameStats = {};
        previousBegin = begin;
        begin = last = NowMs();
        line.clear();
    }
    void Lap(const char* name) {
        if (!on) return;
        const double now = NowMs();
        char part[64];
        std::snprintf(part, sizeof part, " %s %.1f", name, now - last);
        line += part;
        last = now;
        Part(name);
    }
    std::uint32_t draws = 0;
    std::string scene;   // PrepareScene's fields
    void End(std::uint32_t total, sc4::cSC4View3DWin* view, bool rightButton) {
        if (!on) return;
        const double interval = previousBegin > 0 ? begin - previousBegin : 0;
        char state[128] = "";
        if (view)
            std::snprintf(state, sizeof state, " scroll %d stop %d hidden %d", int(view->IsScrolling()), int(view->IsScrollStopping()),
                          int(view->IsSimHiddenPaused()));
        if (toStderr) std::fprintf(stderr, "frame:%s draws %u\n", line.c_str(), total - draws);
        char lock[160] = "";   // the simulation thread: the main thread's wait for the city lock, its last hold, the worker's ticks, all its
                               // holds since the last line and their number
        if (platform::CityWorkerExists()) {
            const platform::CityFrameStats city = platform::TakeCityFrameStats();
            std::snprintf(lock, sizeof lock, " lockwait=%.2f lockhold=%.1f ticks=%u lockheld=%.1f lockparts=%u", city.waitMs, city.holdMs, city.ticks, city.heldMs, city.heldParts);
        }
        if (const auto waits = platform::ToolEventQueue().TakeWaits(); waits.count) {   // the moves over the city: the longest wait, how many
            char text[64];
            std::snprintf(text, sizeof text, " evwait=%.2f events=%u", waits.longestMs, waits.count);
            scene += text;
        }
        if (const auto calls = std::exchange(platform::CityCallsWaited(), {}); calls.count) {   // the panels' calls that waited for the city: how many, the longest
            char text[64];
            std::snprintf(text, sizeof text, " citycall=%u/%.2f", calls.count, calls.longestMs);
            scene += text;
        }
        if (!native::g_moveHeld.empty()) scene += " moveheld=" + std::exchange(native::g_moveHeld, {});
        if (platform::CityWorkerExists() && platform::NoCity()) scene += " state=nocity";
        const auto& ground = platform::groundFrameStats;
        char groundText[160];
        std::snprintf(groundText, sizeof groundText, " ground=%.2f groundsearch=%.2f groundarrays=%.2f groundupload=%.2f groundslots=%zu/%zu",
                      ground.build, ground.search, ground.build - ground.search, ground.upload, ground.shadows, ground.decals);
        scene += groundText;
        const std::string waits = platform::CityWaitFields();   // last: the fields above take locks that are counted
        platform::PerfNote("frame %6.1f ms%s |%s draws %u%s rbutton %d%s%s%s", interval, interval > 25 ? " SLOW" : "", line.c_str(),
                           total - draws, state, int(rightButton), lock, waits.c_str(), scene.c_str());
        scene.clear();
        draws = total;
        Part("frameline");
    }
} gLaps;

double ScriptNowMs() { return platform::FixedStep() ? platform::ClockPeekMs() : NowMs(); }
void Frame(bool ordinary = false);
// A scenario's camera change (zoom, rotation, look): frames until the background model loader has the view's models in, so
// the scenario's next step sees the city the player would see a moment later (SC4_NOMODELWAIT: no wait, the load is watched).
void WaitForViewModels() {
    static const bool off = std::getenv("SC4_NOMODELWAIT") != nullptr;
    if (off) return;
    const int frames = native::WaitForModels([] { Frame(); Nap(); }, &native::NativeModelLoaderViewCovered, 2000);
    if (frames) std::printf("models: the view was covered after %d frames\n", frames);
}

double gRefreshMs = 1000.0 / 60.0;   // the display's period
void RunUploads() { if (gDriver) gDriver->RunUploads(); }   // the simulation thread's texture work; it needs no city

// After a load, until the first step's picture is taken: nothing is drawn, and only input takes the city.
bool AwaitsFirstPicture() {
    const sc4::cSC43DRender* render = native::CityRenderer();
    return render && render->AwaitsStep();
}

// The next picture's decals and shadows (built-in mod "simthread"; render/scene/, sc4/GroundScene.h), after the last thing that
// changes them and before the drawing. The city's part is copied out; the rest needs no city. What moves is copied out by the renderer itself,
// inside the draw (cSC43DRender::DrawMovingView).
void PrepareScene() {
    if (!platform::CityWorkerExists()) return;
    native::g_shownCity.Publish();   // what the main thread changed
    native::g_modelsIn = native::NativeModelLoaderViewCovered();
    native::PublishToolState();
    sc4::cSC43DRender* render = native::CityRenderer();
    sc4::cGroundScene* ground = render && render->Movers() ? native::g_groundScene : nullptr;
    native::LoadWantedTextures();   // what no tick has loaded since the last picture
    if (!ground) {
        native::g_sceneTextures.Acquire([](const scene::Handle&) {});
        RunUploads();
        return;
    }
    render->TakeCityView(platform::CityRunsAlone());   // whole: a dialog's, which may stay for minutes
    native::ExtractGroundScene(*render);
    native::CountSceneMemory();
    const std::size_t groundBytes = ground->drawing.link.WaitingBytes();   // what this picture sent
    const double extracted = platform::PerfNowMs(), firstHold = extracted - platform::CityLockData().mainHoldSince;
    double prepared = 0;
    {
        const platform::CityFreePart part;
        native::g_sceneTextures.Acquire([](const scene::Handle&) {});   // before the uploads; no kept picture asks yet
        RunUploads();
        ground->drawing.Prepare();
        native::PrepareTerrainView();
        render->SetSceneLight(&ground->drawing);   // for the models of this picture
        prepared = platform::PerfNowMs();
    }
    // whatever the simulation thread queued meanwhile is in GL now (CityLockReacquired), before anything is drawn
    if (gLaps.on) {   // how often each was drawn as prepared / live after all (of the picture before), and how often the arrays were built
        const auto cause = [](const char* text) { return *text ? text : "-"; };
        char text[384];
        std::snprintf(text, sizeof text, " hold1=%.2f free=%.2f back=%.2f shadows=%u/%u/%u decals=%u/%u/%u livecause=%s,%s picks=%u/%u groundbytes=%zu groundresets=%llu shadowbatches=%zu",
                      firstHold, prepared - extracted, platform::PerfNowMs() - prepared, ground->shadowCount.prepared, ground->shadowCount.live,
                      ground->drawing.shadowBuilds, ground->decalCount.prepared, ground->decalCount.live, ground->drawing.decalBuilds,
                      cause(ground->shadowCount.cause), cause(ground->decalCount.cause), ground->pickCount.prepared,
                      ground->pickCount.live, groundBytes,
                      static_cast<unsigned long long>(ground->drawing.link.Resets()), ground->drawing.shadows.batches.size());
        gLaps.scene = text;
        std::snprintf(text, sizeof text, " terrain=%u/%u terraincause=%s", ground->terrainCount.prepared, ground->terrainCount.live, cause(ground->terrainCount.cause));
        gLaps.scene += text;   // draws of the terrain from the copy as it was / after more came or live
    }
}

// The windows and the city view.
sc4::cSC43DRender* PlotWindows() {
    return native::PlotWindows(&native::CityRenderer, true, [](sc4::cSC43DRender& render) {
        bool newer = native::TakeEffectsRecord();
        if (native::g_groundScene && !platform::OwnsCityLock() && render.TakesStep()) {   // the simulation thread's picture, with its ground
            native::g_groundScene->drawing.Take();   // built for the view that is drawn (FollowDrawnView)
            native::PrepareTerrainView();
            native::g_sceneTextures.Acquire([](const scene::Handle&) {});
            newer = true;
        }
        if (newer) RunUploads();   // the textures it is the first to use, before it is drawn
    }, [] { gMgr->Plot(), ++platform::g_windowsDrawn; });
}
void PlotFrame() {
    sc4::cSC43DRender* const render = PlotWindows();
    native::NoteSceneMemory();   // without the mod: the allocator's numbers, if SC4_PERFMEM asks
    const sc4::cSC43DRender* const city = render || platform::CityWorkerExists() ? render : native::CityRenderer();   // without the thread: PlotWindows gives none
    if (city && platform::PerfLogOn()) {
        static float shownPitch = 0.0f;   // of the last picture that had another one
        static unsigned pitches = 0;      // how many had
        if (const float pitch = city->ShownPitch(); pitch != 0.0f && std::exchange(shownPitch, pitch) != pitch) platform::PerfNote("pitch shown: %.6f, %u so far", static_cast<double>(pitch), ++pitches);
    }
    if (!render || !gLaps.on) return;
    static unsigned locked = 0;   // pictures drawn with the city
    const sc4::cSC43DRender::MovingStats& stats = render->movingStats;
    if (!stats.open) ++locked;
    char text[256];
    std::snprintf(text, sizeof text, " movers=%zu prep=%u lit=%u kept=%u/%u live=%u extract=%.2f draw=%.2f tapebytes=%zu streambytes=%zu resets=%llu skipped=%llu locked=%u again=%llu scenediff=%u",
                  stats.count, stats.models, stats.lit, stats.kept, stats.written, stats.recorded, stats.extractMs, stats.drawMs, stats.tapeBytes, render->Movers()->drawing.link.WaitingBytes(),
                  static_cast<unsigned long long>(stats.resets), static_cast<unsigned long long>(stats.skipped), locked,
                  static_cast<unsigned long long>(stats.again), stats.differences);
    gLaps.scene += text;
    const cStaticScene& statics = *render->Statics();
    const scene::StaticPicture& picture = statics.drawing.link.Current().body;   // the counts of what it was sent: a step may count on
    std::snprintf(text, sizeof text, " statics=%zu sentbytes=%llu sentpages=%u sentlists=%u staticdiff=%u", stats.statics, static_cast<unsigned long long>(picture.sentBytes),
                  picture.sentPages, picture.sentLists, statics.differences);
    gLaps.scene += text;
    // Pictures with the city whose static view was drawn from copies, and those where it was not: for the terrain or the light; pictures without
    // it that drew what a step brought. deferred: steps that made no picture, as a part of it was not whole, and the longest time of that in ms.
    std::snprintf(text, sizeof text, " staticfree=%u staticheld=%u/%u staticmissing=%u staticunsent=%u staticstayed=%u commitbroken=%u deferred=%u/%u staticsteps=%u moved=%u beyond=%llu", statics.free,
                  statics.held[cStaticScene::kTerrain], statics.held[cStaticScene::kLight], statics.missing, statics.unsent, statics.stayed, statics.broken, statics.deferred.load(), statics.deferredMs.load(), statics.stepped, statics.moved,
                  static_cast<unsigned long long>(stats.beyond));
    gLaps.scene += text;
}

void ReleaseHeld();
void LeaveCity();

// The end of a load, at the first boundary of a frame after it: the callers up to there still have the city. The simulation thread
// gets it, and its first step makes the first picture. Where no step can (a debugging switch), LeaveCity draws it.
bool GiveLoadedCity() {
    return platform::CityHandOver([] {
        if (sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr; view) {
            view->UpdateModernCamera();
            native::AwaitStepPicture();
        }
        native::g_modelsIn = native::NativeModelLoaderViewCovered();
        const platform::CityExclusive load("load");
        LeaveCity();
    });
}

// The framework tick of the draw system (priority 1500000, ahead of the others): its clock ages the GL buffer caches. They are the windows'
// own textures, which it gives back without the city as a paint does.
void TickDrawSystem() {
    const platform::PaintScope windows(true);
    static const std::uint32_t kIds[] = {kGZSID_cGZDrawSystem};
    if (cGZFramework* framework = cGZFramework::FrameWork()) framework->TickServices(kIds, 1);
}

// GOG's framework loop (cGZFramework::Run 0x008795bd) calls the framework's OnIdle (0x0087a812) on every pass, and that runs the idle
// list every GetOnIdleInterval() passes: this is one.
bool IdlePass() {
    static std::uint32_t passes = 0;
    const cGZFramework* framework = cGZFramework::FrameWork();
    const std::uint32_t interval = framework ? static_cast<std::uint32_t>(framework->GetOnIdleInterval()) : 4u;
    return ++passes % (interval ? interval : 1u) == 0;
}

// The framework's tick of the glyph texture service. The texts are made where the city's messages are heard.
void TickGlyphs() { native::TickGlyphTextures(static_cast<std::uint32_t>(SDL_GetTicks())); }

void DrawWhole();
void TickAutoSave() {   // the player's save that is on its way, and Play Options' Auto Save (native)
    native::TickPlayersSave();
    native::TickAutoSave(ScriptNowMs(), (native::g_buttons & SDL_BUTTON_LMASK) != 0, &DrawWhole);
}

// A frame that has not the city: the services that need none. (In other frames FrameWithCity does them, in the original's order.) The timers of the
// windows post to them.
void FrameFree() {
    TickDrawSystem();
    if (gMessages2) gMessages2->SendFree();   // the figures that the windows show
    ReleaseHeld();
    gLaps.Part("input");
    gMgr->PumpBefore();
    const bool posted = gMgr->MessagesWait();
    PumpTimers(cRZCallbackTimer::kWindow);
    cSC4App* app = native::BootApplication();
    // The first message server is the main thread's, and only the tool-tip timer posts to it (tips and dialogs are sent, not posted): no city
    // for what it has queued.
    if (app) app->RunMessageServerPump(0, 64, 4);
    if (!posted) gMgr->Pump();
    if (app && IdlePass() && app->IdleWorkDue()) app->OnIdle(0);   // without the city: what it has for the city it calls there
    gLaps.Part("free");
}

// The work of a frame that has the city: on it and on everything that is not the picture alone. False: a city was loaded in it and is the
// simulation thread's now; nothing is left to do here.
bool FrameWithCity() {
    TickDrawSystem();
    native::PumpToolTicks(16);
    native::PumpStepTicks(16);
    native::TickLighting();
    native::TickAutomata();
    gLaps.Lap("tools+light+automata");
    {   // the framework tick of the simulator host's services (cSC4Simulator::OnTick: the date and every simulator agent)
        static std::uint32_t tickNumber = 0;
        switch (platform::CitySimThreadMode()) {
        case platform::SimThreadMode::Off: native::TickSimulatorServices(++tickNumber); break;
        case platform::SimThreadMode::Normal: break;   // the simulation thread ticks (platform/CityLock.h)
        case platform::SimThreadMode::Lockstep:        // tests: that thread runs exactly this tick while the frame waits
            if (!platform::CityLockstepTick(++tickNumber, native::SimulatorServicesRegistered())) platform::ThreadCheckFail("lockstep tick refused");
            break;
        }
    }
    gLaps.Lap("sim");
    if (gAppWindow && gAppWindow->View3D()) native::StartAnimationTicks();
    native::EndFrameJobs();
    native::TickAudio();   // the framework's tick of the radio and the soundscape and ambience managers
    // The framework's tick of the script server. Its scripts run here, with the simulation thread too: all they can do is to run commands,
    // and each hands its result back to the script. (A frame without the city: Frame().)
    native::TickScriptServer();
    PumpTimers(cRZCallbackTimer::kWindow | cRZCallbackTimer::kCity);
    gLaps.Lap("jobs+audio");
    cSC4App* app = native::BootApplication();
    if (app) {
        app->RunMessageServerPump(0, 64, 4);
        gLaps.Lap("ms");
        app->RunMessageServer2Pump(0, 64, 4);
        gLaps.Lap("ms2");
        if (gMessages2) gMessages2->OnTick(16);   // posted and general messages (the splash timer, screen swaps)
        gLaps.Lap("posted");
        app->OnTick(16);
        // The app's housekeeping (cSC4App::OnIdle 0x00449c70: the unload
        // announcement, the preferences save, the resource collection, the full-pause sleep) is on the list; the other idle
        // service, the radio, gets its idle with the audio services' tick.
        if (IdlePass()) app->OnIdle(0);
        native::ReleaseUnusedTextures();
        gLaps.Lap("app");
        TickAutoSave();
        gLaps.Part("autosave");
    }
    if (GiveLoadedCity()) return false;   // before this thread makes the first pass of the animation and the model loader
    TickGlyphs();
    gLaps.Lap("glyphs");
    const bool regionScreen = gAppWindow && gAppWindow->CurrentScreen() && gAppWindow->CurrentScreen()->GetID() == 0xea659793;
    // The region screen's backdrop draws its renderer (the map tiles) every frame and the clouds drift over it: the whole tree repaints.
    if (regionScreen) InvalidateTree(gMgr->GetMainWindow());
    // The city view redraws the 3D scene into the whole screen every frame, so the windows over it repaint every frame too.
    if (gAppWindow && gAppWindow->View3D() && !regionScreen) InvalidateTree(gMgr->GetMainWindow());
    // The start-up screens (intro movies, logo, splash) repaint only what changed, but the frame alternates between two GL buffers: the
    // whole tree repaints so neither buffer keeps a picture of the screen before (a movie frame around the splash, a faded logo).
    if (gAppWindow && gAppWindow->CurrentScreen() && !regionScreen && !gAppWindow->View3D()) {
        gDriver->SetViewport();   // the whole frame (no window clip), then black under the windows
        gDriver->ClearColor(0, 0, 0, 0);
        gDriver->Clear(gd::kClearColor);
        InvalidateTree(gMgr->GetMainWindow());
    }
    // The city view's GZPaint (Windows 0x007f6200) ticks the animations (0x007f6367) right before it draws (0x007f6388), so the messages
    // above come after a draw and before the next tick: each tick tracks a My Sim anew, and only a draw gives the new track the place
    // on screen that the Sim's balloon asks for. Here and not in GZPaint: the scene is prepared before the paint. Init is idempotent.
    if (gAppWindow && gAppWindow->View3D() && native::StartAnimationTicks()) native::TickAnimation();
    gLaps.Lap("anim");
    gMgr->Pump();
    gLaps.Lap("pump");
    if (GiveLoadedCity()) return false;
    PrepareScene();
    if (platform::CityWorkerExists()) gLaps.Lap("scene");
    return true;
}

// A script plays live input in the ordinary loop (PlayInput, the verb `stall`): the frames that its pumps run (SdlClick and its like) are
// that loop's too. Not a frame inside something else (a dialog's).
bool gLoopInput = false;
struct LoopInput {
    const bool was = std::exchange(gLoopInput, true);
    ~LoopInput() { gLoopInput = was; }
};

// With the city: a picture that can be drawn again, if there is none (app/PlotWindows.h).
void DrawWhole() {
    if (native::GraphicsDrawPaused()) return;
    native::PlotWhole(native::CityRenderer(), [] {
        InvalidateTree(gMgr->GetMainWindow());
        PrepareScene();
        PlotWindows();
    });
}

// What the main thread did with the city is over (app/ScriptTick.h): what the pictures and the free paths read is published and the view is the
// copies' again.
void LeaveCity() {
    native::g_shownCity.Publish();
    native::PublishToolState();
    DrawWhole();
    if (sc4::cSC43DRender* render = native::CityRenderer()) render->LeaveView();
}

// What a key left for this thread, with the whole city (cSC4View3DWin::TakesCityAs: save, leave, quit, the album, the cheat box).
void TakeKeysStep() {
    const platform::CityName city = platform::ToolEventQueue().AwaitsMain();
    if (city && !platform::OwnsCityLock()) native::TakeCityFor(city, &native::HandleToolEvents, gMessages2, [] {}, &LeaveCity);
}

// The anti-aliasing of the city's view, before the frame draws anything: by the choice in Graphic Options, and only while a city is on the screen. Both are this
// thread's, which has the graphics and shows the options, so no packet carries them. When it changes the driver's store is new and empty.
void FollowAntiAliasing() {
    const bool region = gAppWindow && gAppWindow->CurrentScreen() && gAppWindow->CurrentScreen()->GetID() == 0xea659793;
    gd::SetCityOnScreen(gAppWindow && gAppWindow->View3D() && !region);
    if (!gDriver->ApplyAntiAliasing()) return;
    std::printf("anti-aliasing: %d\n", gDriver->Samples());
    sc4::cSC43DRender* const render = native::CityRenderer();
    if (render) render->StoreIsNew();
    if (!render || platform::OwnsCityLock()) {   // else the frame keeps what it shows until the city's next picture
        gDriver->SetViewport();
        gDriver->ClearColor(0, 0, 0, 0);
        gDriver->Clear(gd::kClearColor);
    }
    InvalidateTree(gMgr->GetMainWindow());
}

void Frame(bool ordinary) {   // ordinary: one of the game's own loop, or of a script's that stands for it (platform::CityFrameCheck)
    ordinary = ordinary || (gLoopInput && platform::CityLockData().frames == 0 && platform::CityLockData().exclusive == 0);
    gLaps.Part("between");
    GiveLoadedCity();   // one that was loaded between two frames
    const platform::CityFrameCheck check(ordinary);
    if (!platform::OwnsCityLock()) native::NoteDialogsSafe(), FrameFree();
    native::ShowAskedDialogs(&native::HandleToolEvents, gMessages2, &LeaveCity);   // before what is held of the input
    TakeKeysStep();
    const bool has = platform::OwnsCityLock();   // the input may have left the city, or another came
    if (has) {
        native::HandleToolEvents();   // the mouse's events of before this frame
        if (gMessages2 && platform::CitySimThreadMode() == platform::SimThreadMode::Normal) gMessages2->SendFree(true);   // what the simulation thread's ticks sent to the windows
    } else {
        platform::ToolReplyQueue().Run();   // what the tools on the simulation thread show
    }
    LateReleases().Run();
    platform::FixedStepFrame();
    if (platform::DetTraceOn()) { static std::uint64_t frame = 0; platform::DetTrace("frame", ++frame); }
    gLaps.Part("tools");
    gLaps.Start();
    const bool given = has && !FrameWithCity();
    if (given) gLaps.Part("handover");
    if (!has) {   // the city view's picture and the windows over it, without the city (a running script takes it for its tick first)
        TickAutoSave();   // behind this frame's input
        gLaps.Part("autosave");
        if (!AwaitsFirstPicture()) native::TickScriptsWithCity(native::InputHeld(), &native::ScriptsRun, &native::HandleToolEvents, gMessages2, &native::TickScriptServer, &LeaveCity);
        gLaps.Part("scripts");
        native::PumpToolTicks(16);
        native::TickWindows();
        gLaps.Part("windows");
        InvalidateTree(gMgr->GetMainWindow());
    }
    if (platform::CityWorkerExists() && gAppWindow && gAppWindow->View3D()) native::PublishDispatchWindows();   // the arrows of the next step's picture avoid them
    FollowAntiAliasing();
    if (!given && !native::GraphicsDrawPaused()) {   // cGZGraphicSystem::Draw returns at once while the draw is paused
        if (!platform::OwnsCityLock() && native::WantsCity(native::CityRenderer())) native::TakeCityFor("picture", &native::HandleToolEvents, gMessages2, [] {}, &LeaveCity);
        else PlotFrame();
        if (!platform::OwnsCityLock()) native::ReleaseDrawnTextures();
    }
    gLaps.Lap("plot");
    // SC4_FLASHPROBE (kits): the top-left 120x80 of the drawn frame, its mean luminance, with the lit flash alpha of the frame
    // (a lightning flash lasts 0.5 s: a scheduled screenshot misses it when frames are slow, the probe sees every frame)
    static const bool flashProbe = std::getenv("SC4_FLASHPROBE") != nullptr;
    if (flashProbe && gAppWindow && gAppWindow->View3D()) {
        std::vector<std::uint8_t> bgra;
        std::uint32_t w = 0, h = 0;
        if (gDriver->ReadBack(bgra, w, h) && w >= 120 && h >= 80) {
            double sum = 0.0;
            for (std::uint32_t y = 0; y < 80; ++y)
                for (std::uint32_t x = 0; x < 120; ++x) {
                    const std::uint8_t* px = &bgra[(std::size_t(y) * w + x) * 4];
                    sum += 0.114 * px[0] + 0.587 * px[1] + 0.299 * px[2];
                }
            std::printf("flashprobe: brightness %.1f lit %.3f\n", sum / (120.0 * 80.0), static_cast<double>(sc4::gFlashLitAlphaThisFrame));
        }
        sc4::gFlashLitAlphaThisFrame = 0.0f;
    }
    gLaps.Lap("gfx");
    native::NoteTextureMemory();
    check.Ends();
    gLaps.End(gDriver ? gDriver->DrawCalls() : 0, gAppWindow ? gAppWindow->View3D() : nullptr, (native::g_buttons & SDL_BUTTON_RMASK) != 0);
}

// The city lock's reacquire (simulation thread, platform/CityLock.h): the main thread has the city back. A tick never runs now
// (rule H; thread-check builds stop otherwise), and the texture work the thread queued reaches GL before anything the main thread
// does, in the order the lock changed hands. Most of it was done while the city was free (RunUploads, just before the lock was
// taken); here it is what a tick queued since, and the deletes.
void CityLockReacquired() {
    if (sc4::cSC4Simulator* simulator = native::CitySimulatorObject(); simulator && simulator->InTick())
        platform::ThreadCheckFail("the main thread took the city lock inside a tick");
    RunUploads();
}

// The scenario verb uicheck: walks the window tree, counts the visible windows and reports each one whose area leaves the screen.
struct UiCheck {
    std::string label;
    cRZRect screen{};
    int checked = 0, outside = 0;
    static bool Visit(cIGZWin*, std::uint32_t, void* child, void* context) {
        auto* self = static_cast<UiCheck*>(context);
        auto* window = static_cast<cIGZWin*>(child);
        if (!window->IsVisible()) return true;   // nothing of a hidden window is on screen
        const cRZRect& area = window->GetAreaAbsolute();
        ++self->checked;
        const cRZRect& s = self->screen;
        if (area.right > area.left && area.bottom > area.top &&
            (area.left < s.left || area.top < s.top || area.right > s.right || area.bottom > s.bottom)) {
            ++self->outside;
            std::printf("uicheck %s: window %08x at %d,%d-%d,%d leaves the %dx%d screen\n", self->label.c_str(), window->GetID(), area.left,
                        area.top, area.right, area.bottom, s.right - s.left, s.bottom - s.top);
        }
        window->EnumChildren(nSC4UI::kChildEnumIID, &UiCheck::Visit, context);
        return true;
    }
};

// Where the frame lands in the window (window points): the frame keeps its aspect ratio, bars fill the rest.
struct Placement { float x = 0, y = 0, w = 1, h = 1; };
Placement FramePlacement() {
    int ww = gW, wh = gH;
    if (gWindow) SDL_GetWindowSize(gWindow, &ww, &wh);
    const float scale = std::min(float(ww) / float(gW), float(wh) / float(gH));
    Placement p;
    p.w = float(gW) * scale;
    p.h = float(gH) * scale;
    p.x = (float(ww) - p.w) / 2;
    p.y = (float(wh) - p.h) / 2;
    return p;
}
float GameToWindowX(float x) { const Placement p = FramePlacement(); return p.x + x * p.w / float(gW); }
float GameToWindowY(float y) { const Placement p = FramePlacement(); return p.y + y * p.h / float(gH); }

// Holds each frame to the display's refresh period. The swap normally waits for the display; when it does not (a compositor or
// driver that ignores the swap interval, a window that is not on screen) the loop would spin at thousands of frames a second,
// frames would come faster than the animation tick manager's 2 ms floor and every animation would run fast.
void PaceFrame() {
    static const bool off = std::getenv("SC4_NOPACE") != nullptr || platform::FixedStep();   // debug: the loop as the swap alone paces it
    if (off) return;
    static double asked = -1e9;
    static double last = 0;   // when the last frame was presented
    double& period = gRefreshMs;
    double now = NowMs();
    if (now - asked > 1000.0) {   // the window can move to a display with another refresh rate
        asked = now;
        float hz = 60.0f;
        if (gWindow)
            if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(gWindow)))
                if (mode->refresh_rate > 1.0f) hz = mode->refresh_rate;
        period = 1000.0 / double(hz);
    }
    const double due = last + period * 0.95;   // a swap that did wait lands on the period: nothing is added to it
    if (now < due) {
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(due - now));
        now = NowMs();
    }
    last = now;
    gLaps.Part("pace");
}

#ifdef __APPLE__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // Apple's replacements need macOS 14, and OpenGL has none
// The wait for the display's refresh, in place of SDL's swap interval: SDL's swap waits without a limit for a display link made once,
// with the GL context. macOS makes none while every screen is off, so a game started then hung in its first swap, for good.
// A frame that is already late does not wait. Without a link, or when it falls silent, PaceFrame alone holds the rate, and a new
// link is tried each second.
void WaitForRefresh() {
    static platform::RefreshWait& refresh = *new platform::RefreshWait;   // never destroyed: the link's thread may outlive main
    static CVDisplayLinkRef link = nullptr;
    static SDL_DisplayID linkDisplay = 0;
    static Uint64 tried = 0;
    const auto drop = [] {
        if (link) CVDisplayLinkStop(link);
        CVDisplayLinkRelease(link);
        link = nullptr;
    };
    const SDL_DisplayID display = SDL_GetDisplayForWindow(gWindow);
    const Uint64 now = SDL_GetTicks();
    if (display != linkDisplay || (!link && now - tried >= 1000)) {   // the window moved to another display, or there is no link
        drop();
        linkDisplay = display;
        tried = now;
        if (CVDisplayLinkCreateWithActiveCGDisplays(&link) != kCVReturnSuccess) link = nullptr;
        if (link) {
            CVDisplayLinkSetOutputCallback(link, [](CVDisplayLinkRef, const CVTimeStamp*, const CVTimeStamp*, CVOptionFlags, CVOptionFlags*, void*) -> CVReturn {
                refresh.Tick();
                return kCVReturnSuccess;
            }, nullptr);
            if (CGLContextObj gl = CGLGetCurrentContext()) CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext(link, gl, CGLGetPixelFormat(gl));
            CVDisplayLinkStart(link);
        }
    }
    if (link && !refresh.Next(std::chrono::milliseconds(100))) drop();   // longer than any display's refresh period
}
#pragma clang diagnostic pop
#endif

void Present() {
    if (!gWindow) return;
    gLaps.Part("between");
    gLaps.parts.Presented();
    int pw = gW, ph = gH, ww = gW, wh = gH;
    SDL_GetWindowSizeInPixels(gWindow, &pw, &ph);
    SDL_GetWindowSize(gWindow, &ww, &wh);
    const Placement p = FramePlacement();
    const float density = float(pw) / float(std::max(1, ww));   // window points -> pixels
    gDriver->PresentFrame(int(std::lround(p.x * density)), int(std::lround(p.y * density)), int(std::lround(p.w * density)),
                          int(std::lround(p.h * density)), pw, ph);
    gLaps.Part(gUsingGL ? "blit" : "present");   // Vulkan waits for the display in it
    if (!platform::OwnsCityLock()) RunUploads();   // the wait for the display is most of a frame: what the simulation thread queued is done ahead of it
    gLaps.Part("uploads");
    if (gUsingGL) {
#ifdef __APPLE__
        WaitForRefresh();
        gLaps.Part("refresh");
#endif
        SDL_GL_SwapWindow(gWindow);
        gLaps.Part("swap");
        gDriver->FrameSwapped();
    }
    native::NoteFramePresented();
    PaceFrame();
}

void DestroyCurrentScreen();   // below: the app's current screen goes (the city view stops being the city's)

// ---- Graphic Options > Display (phase 15): windowed, borderless fullscreen (the desktop's own mode) or fullscreen in one of the
// display's modes. The game's logical resolution stays as the session started: the frame is fitted into the new window size
// (FramePlacement), as when the window is resized. The next start opens in the mode display.conf keeps.
SDL_Rect gUsableBounds{0, 0, 1024, 768};   // the primary display's usable area at the start (pixels, as the start sizes it)
float gContentScale = 1.0f;
// The mode the game asked for (at the start and at each switch) and its fullscreen size. The window flags are not asked: on X11 they
// change only when a window manager confirms the request, so without one (or before it answers) they would show the old mode.
native::DisplayMode gDisplayMode = native::DisplayMode::Windowed;
native::FullscreenSize gFullscreenSize;
int gWindowedW = 0, gWindowedH = 0;   // the window's size (points) when it last left windowed mode; 0: it started fullscreen

SDL_DisplayID WindowDisplay() { return gWindow ? SDL_GetDisplayForWindow(gWindow) : SDL_GetPrimaryDisplay(); }

// The display's fullscreen modes, one per size (its highest refresh), largest first (SDL's order).
std::vector<native::FullscreenSize> FullscreenSizes() {
    std::vector<native::FullscreenSize> out;
    int count = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(WindowDisplay(), &count);
    for (int i = 0; modes && i < count; ++i) {
        const SDL_DisplayMode& mode = *modes[i];
        auto same = std::find_if(out.begin(), out.end(), [&](const native::FullscreenSize& s) { return s.width == mode.w && s.height == mode.h; });
        if (same == out.end()) out.push_back({mode.w, mode.h, mode.refresh_rate});
        else if (mode.refresh_rate > same->refresh) same->refresh = mode.refresh_rate;
    }
    SDL_free(modes);
    return out;
}

// The display mode of `size` (the closest refresh), false when the display has no mode of that size.
bool FindFullscreenMode(const native::FullscreenSize& size, SDL_DisplayMode& mode) {
    return size.width > 0 && SDL_GetClosestFullscreenDisplayMode(WindowDisplay(), size.width, size.height, size.refresh, false, &mode) &&
           mode.w == size.width && mode.h == size.height;
}

native::DisplayMode CurrentDisplayMode(native::FullscreenSize& size) {
    size = gDisplayMode == native::DisplayMode::Fullscreen ? gFullscreenSize : native::FullscreenSize{};
    return gDisplayMode;
}

// The window size the next start opens with in that mode (pixels); the Graphic Options' Resolution choices follow it.
void NextStartWindowSize(native::DisplayMode mode, const native::FullscreenSize& size, int& width, int& height) {
    width = gUsableBounds.w * 9 / 10;
    height = gUsableBounds.h * 9 / 10;
    if (mode == native::DisplayMode::Fullscreen && size.width > 0) { width = size.width; height = size.height; }
    else if (mode != native::DisplayMode::Windowed)
        if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(WindowDisplay())) { width = desktop->w; height = desktop->h; }
}

bool ApplyDisplayMode(native::DisplayMode mode, const native::FullscreenSize& size) {
    if (!gWindow) return false;
    const bool wasFullscreen = gDisplayMode != native::DisplayMode::Windowed;
    if (!wasFullscreen) SDL_GetWindowSize(gWindow, &gWindowedW, &gWindowedH);
    bool ok = true;
    if (mode == native::DisplayMode::Windowed) {
        ok = SDL_SetWindowFullscreen(gWindow, false);
        SDL_SyncWindow(gWindow);
        // back at the size it had before (a window manager may restore another one); a window that started fullscreen gets the
        // windowed start size, centered
        if (ok && wasFullscreen) {
            if (gWindowedW > 0 && gWindowedH > 0) SDL_SetWindowSize(gWindow, gWindowedW, gWindowedH);
            else {
                SDL_SetWindowSize(gWindow, int(gUsableBounds.w * 9 / 10 / gContentScale), int(gUsableBounds.h * 9 / 10 / gContentScale));
                SDL_SetWindowPosition(gWindow, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
            }
        }
    } else {
        SDL_DisplayMode chosen{};
        if (mode == native::DisplayMode::Fullscreen && !FindFullscreenMode(size, chosen)) {
            std::fprintf(stderr, "display: no %dx%d mode on this display\n", size.width, size.height);
            return false;
        }
        ok = SDL_SetWindowFullscreenMode(gWindow, mode == native::DisplayMode::Fullscreen ? &chosen : nullptr) &&
             SDL_SetWindowFullscreen(gWindow, true);
    }
    SDL_SyncWindow(gWindow);
    if (!ok) { std::fprintf(stderr, "display: switch failed: %s\n", SDL_GetError()); return false; }
    gDisplayMode = mode;
    gFullscreenSize = mode == native::DisplayMode::Fullscreen ? size : native::FullscreenSize{};
    native::SetFullScreenMode(mode != native::DisplayMode::Windowed);
    int nextW = 0, nextH = 0, pw = 0, ph = 0;
    NextStartWindowSize(mode, size, nextW, nextH);
    native::SetDisplayGeometry(nextW, nextH, gH);
    SDL_GetWindowSizeInPixels(gWindow, &pw, &ph);
    static constexpr const char* kNames[] = {"windowed", "borderless", "fullscreen"};
    // what decides where the frame lands: the window in points and pixels, the display's scale, the game's layout size
    int ww = 0, wh = 0, wx = 0, wy = 0;
    SDL_GetWindowSize(gWindow, &ww, &wh);
    SDL_GetWindowPosition(gWindow, &wx, &wy);
    SDL_Rect bounds{}, usable{};
    SDL_GetDisplayBounds(WindowDisplay(), &bounds);
    SDL_GetDisplayUsableBounds(WindowDisplay(), &usable);
    const Placement placed = FramePlacement();
    std::printf("display: %s, window %dx%d pixels (%dx%d points at %d,%d, display scale %.2f, content scale %.2f), display %dx%d usable %dx%d at "
                "%d,%d, game %dx%d drawn at %.0f,%.0f size %.0fx%.0f points\n",
                kNames[int(mode)], pw, ph, ww, wh, wx, wy, SDL_GetWindowDisplayScale(gWindow), SDL_GetDisplayContentScale(WindowDisplay()),
                bounds.w, bounds.h, usable.w, usable.h, usable.x, usable.y, gW, gH, placed.x, placed.y, placed.w, placed.h);
    std::fflush(stdout);
    return true;
}

bool Boot() {
    native::SetPngDecoder(&DecodePngBytes);
    SetSLBufferHost(&gBufferHost);
    nSC4UI::SetHost(&gUiHost);
    gGraphics.reset(new native::Graphics(gDriver.get(), gW, gH));
    gGraphics->SetDetailScale(gUiDetailX, gUiDetailY);
    gMgr.reset(new native::WinMgr());
    gMgr->AddRef();
    gMgr->Init();
    gMgr->GetMainWindow()->SetArea(0, 0, gW, gH);
    SetWinClock([]() -> std::uint32_t { return static_cast<std::uint32_t>(SDL_GetTicks()); });   // the windows' fade clock (ms)
    if (!InitFont()) std::printf("font: FAILED to initialise\n");
    gz::SetWinFontSource(&gFontSource);
    gz::SetWinFontMaker(&MakeWinFont);
    sc4::gCityNameFont = &native::CityFont;
    gz::SetCursorPlatform(&gCursorPlatform);
    gz::SetWinStyleManager(&gStyleManager);
    native::InstallButtonSounds();   // the window buttons' host: caption fonts (and sounds, once there is audio output)
    native::InstallOccupantFilterWorld();   // the occupant filters' world (view levels, network flags), before any city loads

    native::InstallExemplarPatches();   // exemplar patches: the scan after every plugin is registered, applied as exemplars load
    native::InstallBuiltinMods();   // the Mods window and the records of the mods that are on (before the resources are set up)
    const bool ok = native::RunBoot(true, true, gDriver.get(), [&](cGZFramework& framework, cSC4App& app) {
        SL::SetFramework(&framework);             // the locator's RZGetFramework(): without it every SL:: service stays null
        // cSC4App::Init's startup alerts (the software-driver fallbacks): Windows shows them in a message box; a scripted run
        // keeps printing them so nothing waits on a click.
        // cGZFramework::ReportException (GOG Windows 0x00879685): MessageBoxA(null, text, "Exception encountered", MB_ICONWARNING).
        if (gInteractive)
            cGZFramework::SetWarningBox([](const char* title, const char* text) {
                std::fprintf(stderr, "%s: %s\n", title, text);
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, title, text, nullptr);
            });
        if (gInteractive)
            app.StartupHooks().messageBox = [](const std::string& text, const std::string& title) {
                std::printf("  alert: %s\n", text.c_str());
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, title.c_str(), text.c_str(), nullptr);
            };
        if (gAudioWanted) native::InstallAudioDirector(app, platform::GameDataDir());   // cSC4App::AddCOMDirectors adds it
        framework.AddSystemService(gMgr.get());   // RZ::WM(): the application finds the main window through it
        // The font system and the window control manager, made by cSC4App::AddSystemServices as the original makes them;
        // the draw font renderer is the class the font system gets as its default renderer (SetupWinCtrlMgr).
        app.SetServiceFactory("cGZFontSys", []() -> cIGZUnknown* { return static_cast<cIGZFontSys*>(new cGZFontSys(&gFontSysHost)); });
        app.SetServiceFactory("cGZWinCtrlMgr", []() -> cIGZUnknown* { return static_cast<gz::cIGZWinCtrlMgr*>(new gz::cGZWinCtrlMgr(gMgr.get())); });
        gz::RegisterDirectorMaker("cGZDrawFontRenderer", []() -> cIGZUnknown* { return new cGZDrawFontRenderer(&gDrawFontHost); });
        app.StartupHooks().drawSystemAvailable = [] { return true; };   // the platform's surfaces draw the text
        app.StartupHooks().graphicSystemColor = [](std::uint8_t r, std::uint8_t g, std::uint8_t b) { return gFontHost->RGBToNativeColor(r, g, b); };
        // The second message server (service 0x04fa845b): the splash timer, the screen swaps and every posted command go through it.
        // The frame loop ticks it by hand (RunMessageServer2Pump), so the framework tick registration is a no-op.
        static struct : IMessageServerFramework {
            void AddTickClient(cIGZSystemService*) override {}
            void RemoveTickClient(cIGZSystemService*) override {}
        } messageFramework;
        SetMessageServerFramework(&messageFramework);
        // The first message server (service 0x64063387, cSC4App::AddSystemServices makes it before the second): the tool tips, the
        // quit request and the sound events go through it; the frame loop pumps it (RunMessageServerPump).
        auto* messages = new cGZMessageServer();
        framework.AddSystemService(messages);
        messages->Init();
        auto* messages2 = new cGZMessageServer2();
        // As cSC4App::AddSystemServices sets it: a tick delivers only what was queued when it began, so a message that posts
        // itself again (the advisor ticker) waits for the next tick instead of keeping one tick going for ever.
        messages2->SetAlwaysClearQueueOnTick(false);
        framework.AddSystemService(messages2);
        messages2->Init();
        gMessages2 = messages2;
        static native::HostWinSC4App host(&framework);
        gAppHost = &host;
        // The app window subscribes in its Init (the cheat code box command 0x2a9496c9, the focus change forward), so the
        // server is there before the window is made, as SL::spMS2 is in the original.
        host.SetMessageServer(messages2);
        if (!gIntroSwitch.empty()) host.SetIntroSwitch(gIntroSwitch);
        native::SetIntroServices({[] { gSplashHost.DestroyCurrentScreen(); }, [] { gSplashHost.CreateRegionScreen(); },
                                  [] { if (gAppWindow) gAppWindow->CreateSplashScreen(); }, [] { gSplashHost.ClearScreenToBlack(); }});
        // The window scripts need the UI script service, which needs the resources Init has just registered; the application window
        // (created a few steps later, inside Init) builds the splash from them.
        app.StartupHooks().configureResourceCache = [] {
            std::printf("ui scripts: %s\n", native::InitUiScripts(gMgr.get()) ? "service ready" : "NOT available");
        };
        // cSC4App::SetupWinCtrlMgr's stock images and captions; the generic dialogs (the cheat code box) need them.
        app.StartupHooks().setupWinCtrlResources = [](gz::cIGZWinCtrlMgr* controls) { native::InstallWindowControlManager(gMgr.get(), controls); };
        app.StartupHooks().createApplicationWindow = [&](cSC4App& a) -> sc4::AppStartupHooks::ApplicationWindow {
            sc4::SetSplashScreenHost(&gSplashHost);
            auto* window = new sc4::cWinSC4App(&a, gMgr.get(), &host);
            gAppWindow = window;
            static sc4::WinSC4AppApplication appView(window);
            return {static_cast<cIGZWin*>(window), &appView};
        };
    });
    if (!ok) std::printf("boot: FAILED\n");
    native::RegisterExemplarFactories();   // tuning exemplars are read on the region screen too (the audio options)
    native::InstallDllMods();   // SC4SIM.dll and the platform DLLs, found like NAM.dll (phase 11c)
    native::InstallLuaExtensions();   // _SC4LuaExtensions.dll's Lua functions, when the DLL is in a Plugins folder
    native::InstallCustomBudgetDepartments();   // CustomBudgetDepartments.dll's departments, when the DLL is in a Plugins folder
    native::InstallNam();   // NAM.dll's behaviors, when the player put the DLL in a Plugins folder (city-init message)
    native::InstallCheetahSpeed();   // the Faster Cheetah mod's speed selector: its keys, arrows and readout (city-init message)
    // The framework's HookPostAppInit: the audio director reads the sound configuration and starts the game's sound services.
    if (native::BootFramework()) native::AudioPostAppInit(*native::BootFramework());
    if (cSC4App* app = native::BootApplication()) {
        native::RegionCallbacks callbacks;
        callbacks.dataDirectory = platform::GameDataDir();
        callbacks.isRegionScreenCurrent = [] { return gAppWindow && gAppWindow->CurrentScreen() && gAppWindow->CurrentScreen()->GetID() == 0xea659793; };
        callbacks.destroyCurrentScreen = [] { DestroyCurrentScreen(); };
        callbacks.createRegionScreen = [] { OpenRegionScreen(); };
        native::InstallLanguageFormatter();
        native::InstallRegionServices(*app, callbacks);
        // The app's questions (quit, save, go to the region) are nSC4UI::DoScriptedModalDialog: answered by a button id,
        // placed centered at a third of the main window's height like the GOG build; the app's quit ends the main loop.
        // The city load installs the rest of these hooks; these two are needed from the region screen on.
        app->CityHooks().scriptedModal = [](std::uint32_t instance, std::uint32_t window) {
            if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "app: scripted dialog %08x window %08x\n", instance, window);
            const int answer = static_cast<int>(nSC4UI::DoScriptedModalDialog(instance, window));
            // asked whether to quit: also a close under the question is done with (the second question, for a city that is not saved, is also "to the region"'s)
            if (instance == 0x0a55161du || (gAsksToClose && instance == 0x4a89b3f2u)) gCloseRequested = false;
            return answer;
        };
        app->CityHooks().quitFramework = &Quit;
        native::RegionScreenServices screen;
        screen.app = app;
        screen.graphics = gGraphics.get();
        screen.driver = gDriver.get();
        screen.createWindowFromScript = &native::CreateWindowFromScript;
        screen.loadBitmap = [](std::uint32_t group, std::uint32_t instance) { return native::LoadBitmapResource(group, instance); };
        native::SetCityScreenCallbacks({[] { DestroyCurrentScreen(); }, [] {
            platform::LogStep("screen: city view");
            if (!gAppWindow || !gAppWindow->CreateCityScreen()) return;
            if (sc4::cSC4View3DWin* view = gAppWindow->View3D()) native::SetCityRenderTarget(*view, gDriver.get(), static_cast<gz::cIGZDrawContext*>(gGraphics->Primary()->GetDrawContext()), gW, gH);
        }, [] { OpenRegionScreen(); }});
        screen.loadCity = [app](const std::string& path, cRZAutoRefCount<cISC4RegionalCity>* holder) { return native::LoadCityFile(*app, path, holder); };
        screen.newCity = [app](cRZAutoRefCount<cISC4RegionalCity>* holder) { return native::NewRegionCity(*app, holder); };
        native::InstallRegionScreenHost(screen);
        native::InstallRegionExtras(gDriver.get(), []() -> std::uint8_t* { return native::BootApplication() ? native::BootApplication()->GetPreferences() : nullptr; });
        if (std::uint8_t* preferences = app->GetPreferences()) {   // the game's defaults: clouds over the region map, scrolling at the screen edges
            preferences[sc4::kPrefsCloudsVisible] = 1;
            preferences[sc4::kPrefsEdgeScrollEnabled] = 1;
        }
        cISC4Nation* nation = native::CreateNation(*app);
        if (const char* wanted = std::getenv("SC4_REGION")) {   // development: open this region's folder (the boot picks the first one listed)
            for (std::uint32_t i = 0; i < nation->GetRegionCount(); ++i) {
                cISC4Region* region = nation->GetRegion(i);
                cIGZString* folder = region ? region->GetDirectoryName() : nullptr;
                if (folder && !std::strcmp(folder->Data(), wanted)) nation->SetActiveRegion(i);
            }
        }
        std::printf("nation: regions dir \"%s\"\n", cSC4Nation::msRegionDirectory.ToChar());
        std::printf("nation: %u regions, active %d\n", nation->GetRegionCount(), nation->GetActiveRegionIndex());
    }
    gMgr->GetMainWindow()->SetBufferToDrawToRecursive();
    gMgr->GetMainWindow()->InvalidateSelf();
    return ok;
}

void WritePng(const std::string& path) {
    std::vector<std::uint8_t> bgra;
    std::uint32_t w = 0, h = 0;
    if (!gDriver->ReadBack(bgra, w, h)) { std::printf("read-back failed\n"); return; }
    for (std::size_t i = 3; i < bgra.size(); i += 4) bgra[i] = 0xff;   // the frame's alpha is not part of the picture
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = w;
    image.height = h;
    image.format = PNG_FORMAT_BGRA;
    if (png_image_write_to_file(&image, path.c_str(), 0, bgra.data(), png_int_32(w * 4), nullptr)) std::printf("wrote %s\n", path.c_str());
    else std::printf("cannot write %s\n", path.c_str());
}

// The progress screen's frames while a city loads (the frame loop is not running then): its buffer through the primary buffer's
// draw context onto the frame, the frame shown. SC4_LOADINGSHOT=PREFIX also writes each shown frame to PREFIX_N.png (the first
// 16): a scenario cannot take a shot in the middle of a load.
struct LoadingPresenter final : native::LoadingScreenPresenter {
    void Show(cIGZBuffer* buffer, const cRZRect& source, const cRZRect& target) override {
        auto* context = static_cast<gz::cIGZDrawContext*>(gGraphics->Primary()->GetDrawContext());
        if (context && buffer) context->Blt(buffer, source, target);
    }
    void Clear(float r, float g, float b, float a) override {
        gDriver->SetViewport();
        gDriver->ClearColor(r, g, b, a);
        gDriver->Clear(gd::kClearColor);
    }
    void Present() override {
        static const char* prefix = std::getenv("SC4_LOADINGSHOT");
        static int shots = 0;
        if (prefix && shots < 16) WritePng(std::string(prefix) + "_" + std::to_string(shots++) + ".png");
        ::Present();
    }
} gLoadingPresenter;

// cRZKeyboard's key state (the original asks the system by Windows virtual-key code: GetAsyncKeyState / GetKeyState): SDL's
// keyboard answers for the modifiers, letters, digits, function keys, arrows and editing keys, the window's button mask for
// the mouse buttons; the toggle state is the lock
// keys'. Bit 15 is "down now", bit 0 "toggled on", as the system calls answer.
std::int16_t AsyncKeyState(std::uint32_t vk) {
    const SDL_Keymod mod = native::InputMods();
    const std::uint32_t buttons = native::InputButtons(native::g_buttons);
    bool down = false;
    if (vk == 0x01) down = (buttons & SDL_BUTTON_LMASK) != 0;        // VK_LBUTTON / VK_RBUTTON / VK_MBUTTON: the mouse buttons
    else if (vk == 0x02) down = (buttons & SDL_BUTTON_RMASK) != 0;
    else if (vk == 0x04) down = (buttons & SDL_BUTTON_MMASK) != 0;
    else if (vk == 0x10) down = (mod & SDL_KMOD_SHIFT) != 0;
    else if (vk == 0x11) down = (mod & SDL_KMOD_CTRL) != 0;
    else if (vk == 0x12) down = (mod & SDL_KMOD_ALT) != 0;
    else {
        SDL_Scancode code = SDL_SCANCODE_UNKNOWN;
        if (vk >= 'A' && vk <= 'Z') code = SDL_Scancode(SDL_SCANCODE_A + (vk - 'A'));
        else if (vk >= '1' && vk <= '9') code = SDL_Scancode(SDL_SCANCODE_1 + (vk - '1'));
        else if (vk == '0') code = SDL_SCANCODE_0;
        else if (vk >= 0x70 && vk <= 0x7b) code = SDL_Scancode(SDL_SCANCODE_F1 + (vk - 0x70));
        else {
            static constexpr std::pair<std::uint32_t, SDL_Scancode> kKeys[] = {
                {0x08, SDL_SCANCODE_BACKSPACE}, {0x09, SDL_SCANCODE_TAB}, {0x0d, SDL_SCANCODE_RETURN}, {0x1b, SDL_SCANCODE_ESCAPE},
                {0x20, SDL_SCANCODE_SPACE}, {0x21, SDL_SCANCODE_PAGEUP}, {0x22, SDL_SCANCODE_PAGEDOWN}, {0x23, SDL_SCANCODE_END},
                {0x24, SDL_SCANCODE_HOME}, {0x25, SDL_SCANCODE_LEFT}, {0x26, SDL_SCANCODE_UP}, {0x27, SDL_SCANCODE_RIGHT},
                {0x28, SDL_SCANCODE_DOWN}, {0x2d, SDL_SCANCODE_INSERT}, {0x2e, SDL_SCANCODE_DELETE}};
            for (const auto& [key, scancode] : kKeys) if (key == vk) code = scancode;
        }
        int count = 0;
        const bool* keys = SDL_GetKeyboardState(&count);
        down = code != SDL_SCANCODE_UNKNOWN && keys && int(code) < count && keys[code];
    }
    return down ? std::int16_t(-0x8000) : std::int16_t(0);
}
std::int16_t ToggleKeyState(std::uint32_t vk) {
    const SDL_Keymod mod = native::InputMods();
    const bool on = (vk == 0x14 && (mod & SDL_KMOD_CAPS)) || (vk == 0x90 && (mod & SDL_KMOD_NUM)) || (vk == 0x91 && (mod & SDL_KMOD_SCROLL));
    return static_cast<std::int16_t>((on ? 1 : 0) | (AsyncKeyState(vk) & 0x8000));
}

// ---- input ------------------------------------------------------------------------------------------------------------------

std::uint32_t ButtonFlags(std::uint32_t buttons) {
    return ((buttons & SDL_BUTTON_LMASK) ? 0x10u : 0u) | ((buttons & SDL_BUTTON_RMASK) ? 0x20u : 0u) | ((buttons & SDL_BUTTON_MMASK) ? 0x40u : 0u);
}
std::uint32_t Flags(std::uint32_t buttons = native::g_buttons) {
    const SDL_Keymod mod = native::InputMods();
    // Windows 0x0098b750: Shift 1, Control 2, Alt 4, then the left / right / middle buttons 0x10 / 0x20 / 0x40 (the same
    // modifier bits as the keyboard's). The zone tool reads Shift as "no streets".
    return ((mod & SDL_KMOD_SHIFT) ? 1u : 0u) | ((mod & SDL_KMOD_CTRL) ? 2u : 0u) | ((mod & SDL_KMOD_ALT) ? 4u : 0u) |
           ButtonFlags(buttons);
}
// The app destroys its current screen (city -> region, a failed city load). The city view goes with the city screen: it stops being
// the city's view at once, as SL::spView3DWin does when the original's view is destroyed (a city's managers can still tick from the
// region screen's frame, and read the view through it).
void DestroyCurrentScreen() {
    const platform::CityExclusive whole("leave");   // the simulation thread does not tick until it ends
    if (!gAppWindow) return;
    if (sc4::cSC4View3DWin* view = gAppWindow->View3D(); view && view == native::CityView3DWin()) native::SetCityView3DWin(nullptr);
    gAppWindow->DestroyCurrentScreen();
}

// The rest of the original's mouse path: cGZCanvasW32's OnMouseMove / OnLButtonDown / ... (i386 PostMouse) send every pointer
// event as a cGZMouseMessage (type 0xfa0c6390) through message server 2. The window manager hears it there through
// cGZWinMgrW32::cMouseMessageTarget (DoMessage -> ProcessMouseMessage, subscribed first, at the manager's Init); natively the
// manager is called directly just before this, and the message reaches the other listeners in their order: the application
// (cSC4App::DoMessage restarts its idle timer) and, while a modal window is open, the audio event handler (the disabled click
// outside the dialog). The canvas clamps the point to the canvas; the wheel carries notches as a percentage (120 = 100).
void SendCanvasMouseMessage(std::uint32_t type, int x, int y, std::uint32_t extra) {
    if (!gMessages2) return;
    x = std::clamp(x, 0, std::max(0, gW - 1));
    y = std::clamp(y, 0, std::max(0, gH - 1));
    std::int32_t wheel = 0;
    if (type == kGZMsgMouseWheel) {
        const int delta = static_cast<std::int16_t>(extra >> 16);
        const int scaled = delta * 100;
        wheel = scaled < 120000 ? scaled / 0x78 : 100;
        // Windows 0x0098bf20 multiplies by the system's wheel scroll lines (SPI 0x68, at most 10); Linux has no such
        // setting, so the Windows default of 3 lines a notch applies
        constexpr int kWheelScrollLines = 3;
        wheel *= kWheelScrollLines;
    }
    cRZAutoRefCount<gz::cGZMouseMessage> message(new gz::cGZMouseMessage());
    message->Initialize(type, cRZPoint{x, y}, Flags(), wheel);
    gMessages2->MessageSend(message.get());
}

cRZPoint GamePoint(const Placement& p, float x, float y) {   // window points -> the game's logical screen
    return {int((x - p.x) * float(gW) / p.w), int((y - p.y) * float(gH) / p.h)};
}

void PostMouse(std::uint32_t type, float x, float y, std::uint32_t extra = 0) {
    const Placement p = FramePlacement();
    const auto [gx, gy] = GamePoint(p, x, y);
    static const bool trace = std::getenv("SC4_DEBUG") != nullptr;
    if (trace && type != kGZMsgMouseMove) {
        int ww = 0, wh = 0, pw = 0, ph = 0;
        SDL_GetWindowSize(gWindow, &ww, &wh);
        SDL_GetWindowSizeInPixels(gWindow, &pw, &ph);
        std::fprintf(stderr, "mouse %#x at window %.0f,%.0f -> game %d,%d (window %dx%d points, %dx%d pixels, frame %.0f,%.0f %.0fx%.0f, game %dx%d)\n",
                     type, x, y, gx, gy, ww, wh, pw, ph, p.x, p.y, p.w, p.h, gW, gH);
    }
    if (type != kGZMsgMouseMove) platform::Breadcrumb("mouse %#x at game %d,%d", type, gx, gy);
    gMgr->ProcessInputMouse(type, gx, gy, extra | Flags());   // the window system's input: the original's window procedure path
    if (platform::OwnsCityLock()) SendCanvasMouseMessage(type, gx, gy, extra);
    else if (cSC4App* app = native::BootApplication()) app->NoteInput();   // the rest with the tools' part (HandleToolEvents)
}

// The Windows virtual-key code the game's windows test (VK_ESCAPE 0x1b, VK_RETURN 0x0d, letters and digits as upper-case ASCII).
std::uint32_t VirtualKey(SDL_Keycode k) {
    if (k >= 'a' && k <= 'z') return std::uint32_t(k - 'a' + 'A');
    if (k >= '0' && k <= '9') return std::uint32_t(k);
    switch (k) {
    case SDLK_ESCAPE: return 0x1b; case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0d; case SDLK_BACKSPACE: return 0x08;
    case SDLK_TAB: return 0x09; case SDLK_SPACE: return 0x20; case SDLK_PAGEUP: return 0x21; case SDLK_PAGEDOWN: return 0x22;
    case SDLK_END: return 0x23; case SDLK_HOME: return 0x24; case SDLK_LEFT: return 0x25; case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27; case SDLK_DOWN: return 0x28; case SDLK_INSERT: return 0x2d; case SDLK_DELETE: return 0x2e;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10; case SDLK_LCTRL: case SDLK_RCTRL: return 0x11; case SDLK_LALT: case SDLK_RALT: return 0x12;
    case SDLK_KP_PLUS: return 0x6b; case SDLK_KP_MINUS: return 0x6d; case SDLK_EQUALS: return 0xbb; case SDLK_MINUS: return 0xbd;
    case SDLK_COMMA: return 0xbc; case SDLK_PERIOD: return 0xbe;
    case SDLK_SLASH: return 0xbf; case SDLK_GRAVE: return 0xc0; case SDLK_SEMICOLON: return 0xba; case SDLK_APOSTROPHE: return 0xde;
    case SDLK_LEFTBRACKET: return 0xdb; case SDLK_RIGHTBRACKET: return 0xdd; case SDLK_BACKSLASH: return 0xdc;
    case SDLK_KP_MULTIPLY: return 0x6a; case SDLK_KP_PERIOD: return 0x6e; case SDLK_KP_DIVIDE: return 0x6f;
    case SDLK_NUMLOCKCLEAR: return 0x90; case SDLK_CAPSLOCK: return 0x14; case SDLK_SCROLLLOCK: return 0x91;
    case SDLK_PAUSE: return 0x13; case SDLK_PRINTSCREEN: return 0x2c;
    default: break;
    }
    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return std::uint32_t(0x61 + (k - SDLK_KP_1));
    if (k == SDLK_KP_0) return 0x60;
    if (k >= SDLK_F1 && k <= SDLK_F12) return std::uint32_t(0x70 + (k - SDLK_F1));
    return 0;
}

// The GZ key modifier word of a key event: 1 shift, 2 control, 4 alt (what the game's key accelerators test).
// GOG Windows 0x0098b6e0: a key message's modifier word is Shift 1, Ctrl 2, Alt 4, the left, right and middle mouse buttons
// 0x10, 0x20, 0x40, and the message's previous-key-state bit (lParam 0x40000000), which Windows sets on an auto-repeated
// key-down and on every key-up. The player-drive tool drops a key-down that carries it (0x00566c60), so a held drive key is
// one press, not one per repeat. The buttons are those of the key's time, the input's own or else as of the last handled event:
// SDL's state is that after the whole pump, and knows nothing of a button that a test script pushed.
std::uint32_t KeyModifierWord(SDL_Keymod mod, bool keyWasDown) {
    std::uint32_t word = ((mod & SDL_KMOD_SHIFT) ? 1u : 0u) | ((mod & SDL_KMOD_CTRL) ? 2u : 0u) | ((mod & SDL_KMOD_ALT) ? 4u : 0u);
    const SDL_MouseButtonFlags buttons = platform::tInputKeys ? platform::tInputKeys->buttons : native::g_buttons;
    if (buttons & SDL_BUTTON_LMASK) word |= 0x10u;
    if (buttons & SDL_BUTTON_RMASK) word |= 0x20u;
    if (buttons & SDL_BUTTON_MMASK) word |= 0x40u;
    if (keyWasDown) word |= 0x40000000u;
    return word;
}

double gWheel = 0;

// A key event's virtual key.
std::uint32_t KeyOf(const SDL_KeyboardEvent& key) {
    const std::uint32_t vk = VirtualKey(key.key);
    return vk == 0x13 && (key.mod & SDL_KMOD_CTRL) ? 0x03 : vk;   // Windows sends Ctrl+Pause as VK_CANCEL ("Control Break" = Pause in the key table)
}
// Windows' TranslateMessage follows these keys' WM_KEYDOWN (and each repeat) with a WM_CHAR of their control
// character, which the game reads: Enter finishes a sign and the establish-city dialog, Tab moves between its fields,
// Backspace deletes in the sign tool. SDL sends no text event for them.
std::uint32_t ControlCharacter(const SDL_KeyboardEvent& key) {
    if (!key.down) return 0;
    switch (key.key) {
        case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0d;
        case SDLK_BACKSPACE: return 0x08;
        case SDLK_TAB: return 0x09;
        case SDLK_ESCAPE: return 0x1b;
        default: return 0;
    }
}

// Closing the window with a city open asks the game's own quit question, so the city can be saved or the close canceled: it presses the options
// bar's quit button, and waits until that can ask. Without a city, and in a scenario run, the game ends.
void HandleCloseRequest() {
    if (!gCloseRequested) return;
    if ((gScripted && !gScriptedCloseAsks) || !gAppWindow || !gAppWindow->View3D()) { Quit(); return; }
    if (gMgr->IsModal()) return;
    sc4::cSC4PanelUIWinProc options;
    cGZMessage press{kGZMsgCommand, 0x287259f6u, 0x26c10a3eu, 0};
    gAsksToClose = true;
    options.DoWinProcMessage(nullptr, press);
    gAsksToClose = false;
}

void HandleEvent(const SDL_Event& e) {
    native::AutoSaveSawInput(e);
    switch (e.type) {
    case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        gCloseRequested = true;
        if (gScripted || !gAppWindow || !gAppWindow->View3D()) break;
        if (SDL_GetWindowFlags(gWindow) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(gWindow);   // quit from the Dock, a log-off: the question is seen
        SDL_RaiseWindow(gWindow);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (gScripted && e.window.data1 != kScriptedFocus) {
            std::printf("focus: the window's real focus %s ignored (a scenario run: the focus verb sets it)\n", e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ? "gain" : "loss");
            break;
        }
        // The Windows canvas sends the main window 0x4348b111 (data1 = has focus) on activation; cWinSC4App passes it to
        // the app (pause on focus loss) and rebroadcasts it (the sound manager pauses its voices).
        if (gAppWindow) {
            cGZMessage focus;
            focus.type = 0x4348b111;
            focus.param1 = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ? 1 : 0;
            gAppWindow->DoMessage(focus);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION: native::NoteButtons(e); PostMouse(kGZMsgMouseMove, e.motion.x, e.motion.y); break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        native::NoteButtons(e);
        if (e.button.button == SDL_BUTTON_LEFT) PostMouse(down ? kGZMsgMouseDownL : kGZMsgMouseUpL, e.button.x, e.button.y);
        else if (e.button.button == SDL_BUTTON_RIGHT) PostMouse(down ? kGZMsgMouseDownR : kGZMsgMouseUpR, e.button.x, e.button.y);
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL: {   // one GZ notch (120) per line of scrolling, posted as a Windows wParam (delta high, keys low)
        gWheel += e.wheel.y;
        if (std::fabs(gWheel) < 1.0) break;
        const int delta = gWheel > 0 ? 120 : -120;
        gWheel = 0;
        PostMouse(kGZMsgMouseWheel, e.wheel.mouse_x, e.wheel.mouse_y, std::uint32_t(delta) << 16);
        break;
    }
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        const bool down = e.type == SDL_EVENT_KEY_DOWN;
        // Every key goes to the window manager as the game's key message; the windows' keyboard accelerators (the
        // game's own shortcut tables, NativeKeyboard.cpp) turn the keys nobody takes into commands.
        if (down && !e.key.repeat) platform::Breadcrumb("key down %s (vk %#x)", SDL_GetKeyName(e.key.key), VirtualKey(e.key.key));
        if (const std::uint32_t vk = KeyOf(e.key)) gMgr->ProcessInputKeyboard(down ? kGZMsgKeyDown : kGZMsgKeyUp, vk, KeyModifierWord(e.key.mod, !down || e.key.repeat));
        if (const std::uint32_t control = ControlCharacter(e.key)) gMgr->ProcessInputKeyboard(kGZMsgCharacter, control, 0);
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        gMgr->ProcessInputText(e.text.text);
        break;
    default: break;
    }
}

// The message of an input event, in ProcessMouseMessage's or ProcessKeyboardMessage's form; type 0: another event, or a key that the game does not
// know. A key's param3: the character that HandleEvent sends behind it.
cGZMessage InputMessage(const SDL_Event& e) {
    std::uint32_t type = 0, buttons = native::g_buttons;
    float x = 0, y = 0;
    switch (e.type) {
    case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (const cSC4App* app = native::BootApplication(); app && app->PausesOnFocus(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)) type = 0x4348b111;
        break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        const std::uint32_t vk = KeyOf(e.key);
        return {vk ? e.key.down ? kGZMsgKeyDown : kGZMsgKeyUp : 0u, vk, KeyModifierWord(e.key.mod, !e.key.down || e.key.repeat), ControlCharacter(e.key)};
    }
    case SDL_EVENT_TEXT_INPUT: return {kGZMsgCharacter, 0, 0, 0};   // of a held event: the window system may have freed its text (InputQueue::Held)
    case SDL_EVENT_MOUSE_MOTION: type = kGZMsgMouseMove; buttons = e.motion.state; x = e.motion.x; y = e.motion.y; break;
    case SDL_EVENT_MOUSE_WHEEL: type = kGZMsgMouseWheel; x = e.wheel.mouse_x; y = e.wheel.mouse_y; break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        if (e.button.button == SDL_BUTTON_LEFT) type = down ? kGZMsgMouseDownL : kGZMsgMouseUpL;
        else if (e.button.button == SDL_BUTTON_RIGHT) type = down ? kGZMsgMouseDownR : kGZMsgMouseUpR;
        x = e.button.x, y = e.button.y;
        break;
    }
    default: break;
    }
    const cRZPoint at = GamePoint(FramePlacement(), x, y);
    return native::WinMgr::InputMouse(type, at.x, at.y, Flags(buttons));
}

// SC4_PERFLOG: the times of input (app/InputTimes.h). With the log off nothing is timed or kept.
native::InputTimes gInputTimes;
// taken: the event that leaves the line now (a focus change and a mouse that only moves are not timed); null: the line's oldest, if any, stays.
void TimeInput(const SDL_Event* taken) {
    using Times = native::InputTimes;
    if (!platform::PerfLogOn()) return;
    const double now = platform::PerfNowMs();
    for (const std::string& line : gInputTimes.Look(platform::ToolEventQueue(), gMgr->ModalWindow() != nullptr, now, gRefreshMs)) platform::PerfNote("%s", line.c_str());
    if (!taken) {
        if (native::InputHeld()) gInputTimes.Kept(native::g_heldFor, now);
        return;
    }
    const SDL_Event& e = *taken;
    Times::Kind kind;
    std::string name;
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
        kind = Times::Key, name = std::string(SDL_GetKeyName(e.key.key)) + (e.type == SDL_EVENT_KEY_DOWN ? " down" : " up");
        break;
    case SDL_EVENT_TEXT_INPUT: kind = Times::Key, name = "text"; break;   // (what was typed is not logged)
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        kind = Times::Click, name = e.button.button == SDL_BUTTON_LEFT ? "left" : e.button.button == SDL_BUTTON_RIGHT ? "right" : "other";
        name += e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? " down" : " up";
        break;
    case SDL_EVENT_MOUSE_WHEEL: kind = Times::Wheel, name = e.wheel.y > 0 ? "up" : "down"; break;
    case SDL_EVENT_MOUSE_MOTION:
        if (!e.motion.state) return;
        kind = Times::Drag, name = "move";
        break;
    default: return;
    }
    gInputTimes.Taken(kind, std::move(name), now - double(SDL_GetTicksNS() - e.common.timestamp) / 1e6, now);
}
struct InputTimesAtEnd {
    ~InputTimesAtEnd() {
        for (const std::string& line : gInputTimes.Summary()) platform::PerfNote("%s", line.c_str());
    }
};

// (native::g_buttons and the wheel's sum follow the handled events, so a handler sees the buttons of its own event.)
constexpr native::InputPump kInput{[]() -> sc4::cSC4View3DWin* { return gAppWindow ? gAppWindow->View3D() : nullptr; }, &InputMessage, &HandleEvent, &TimeInput};
void ReleaseHeld() { kInput.Release(); }
void PumpEvents() {
    gLaps.Part("between");
    kInput.Pump();
    gLaps.Part("events");
    HandleCloseRequest();
}

// A script's input verbs with the simulation thread (app/ScriptView.h): what they push, pump or command arrives as a player's input does.
void PlayedFrame() { PumpEvents(); Frame(true); Nap(); }
void PlayedFrames(int frames) { for (int i = 0; i < frames; ++i) PlayedFrame(); }
bool PlayedWaits() {
    sc4::cSC43DRender* render = native::CityRenderer();
    // (keys, commands and catalog clicks reach the tools through their queue: the next verb comes after them)
    return native::InputPending() || (render && !native::GraphicsDrawPaused() && render->ViewWaits(false));
}
struct Played {   // for its scope a verb's frames are the ordinary loop's
    const LoopInput mark;
    const native::PlayedInput input{PlayedFrame, PlayedWaits};
};
void PlayInput(const std::function<void()>& input) {
    const LoopInput mark;
    native::PlayScriptInput(PlayedFrame, PlayedWaits, input);
}

// The verb inputburst's event (app/ScriptView.h) as the window system would send it. A wheel is at the middle of the screen.
SDL_Event BurstSdlEvent(const native::BurstEvent& step) {
    using B = native::BurstEvent;
    static constexpr SDL_Keycode kKeys[] = {SDLK_Q, SDLK_LEFT, SDLK_RIGHT, SDLK_EQUALS, SDLK_MINUS, SDLK_ESCAPE};
    SDL_Event e{};
    switch (step.type) {
    case B::KeyDown: case B::KeyRepeat: case B::KeyUp:
        e.type = step.type == B::KeyUp ? SDL_EVENT_KEY_UP : SDL_EVENT_KEY_DOWN;
        e.key.windowID = SDL_GetWindowID(gWindow);
        e.key.key = kKeys[static_cast<int>(step.key)];
        e.key.scancode = SDL_GetScancodeFromKey(e.key.key, nullptr);   // PumpEvents tells a held key's repeats by it
        e.key.down = step.type != B::KeyUp;
        e.key.repeat = step.type == B::KeyRepeat;
        break;
    case B::Move: case B::Drag:
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = GameToWindowX(step.x); e.motion.y = GameToWindowY(step.y);
        e.motion.state = step.type == B::Drag ? SDL_BUTTON_LMASK : 0;
        break;
    case B::Down: case B::Up:
        e.type = step.type == B::Down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = SDL_GetWindowID(gWindow); e.button.button = SDL_BUTTON_LEFT; e.button.down = step.type == B::Down;
        e.button.clicks = 1; e.button.x = GameToWindowX(step.x); e.button.y = GameToWindowY(step.y);
        break;
    case B::Wheel:
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.windowID = SDL_GetWindowID(gWindow); e.wheel.y = step.y;
        e.wheel.mouse_x = GameToWindowX(float(gW) / 2); e.wheel.mouse_y = GameToWindowY(float(gH) / 2);
        break;
    }
    return e;
}

// The verb indrag STEP ACTION: the next mdrag@ ends at its first picture from STEP on that shows a tilt ahead of the simulation thread's, and does this
// there, as every other verb waits until the view is the city's: shot FILE; click X Y; after X Y (the same, the drag let go before it); release X Y (after press@);
// zoom (a key's step in); save. The mouse goes the way of a player's, whose press waits for the city's view: what a verb posts comes behind that line, and a
// press that is posted while another view is shown is heard by no tool.
std::string gInDrag;
void EndDragWith(sc4::cSC4View3DWin* view, int step, int dragX, int dragY) {
    std::istringstream words(std::exchange(gInDrag, {}));
    std::string action, file;
    int x = 0, y = 0;
    words >> x >> action;
    std::printf("indrag: %s at step %d, pitch %.6f\n", action.c_str(), step, static_cast<double>(native::CityRenderer()->ShownPitch()));
    if (action == "shot") words >> file, WritePng(file);
    else if (action == "zoom") view->ProcessViewCommand(0x6a935cb7);
    else if (action == "save") {
        native::SavePlayersCity(false, false);
        for (const double end = ScriptNowMs() + 120000; native::PlayersSaveWaits() && ScriptNowMs() < end;) PlayedFrame();
        std::printf("indrag: %s\n", !native::PlayersSaveWaits() && native::PlayersSaveWorked() ? "saved" : "not saved");
    }
    using B = native::BurstEvent;
    const auto mouse = [](B::Type type, int atX, int atY) {
        SDL_Event e = BurstSdlEvent({type, native::BurstKey::Tool, static_cast<float>(atX), static_cast<float>(atY)});
        SDL_PushEvent(&e);
    };
    const bool acts = static_cast<bool>(words >> x >> y);
    if (action != "click" && action != "release") mouse(B::Move, dragX, dragY);   // the middle button is let go
    if (acts) {
        if (action != "click") mouse(action == "release" ? B::Drag : B::Move, x, y);
        if (action != "release") mouse(B::Down, x, y);
        mouse(B::Up, x, y);
    }
    if (action == "click") mouse(B::Move, dragX, dragY);
    // Only a pumped frame takes them from the window system (the verbs' own do not): the first at once, while the tilt is still ahead.
    const double end = ScriptNowMs() + 10000;
    do PlayedFrame(); while (PlayedWaits() && ScriptNowMs() < end);
    std::printf("indrag: the input %s\n", PlayedWaits() ? "still waits" : "is through");
}

// "token:frames,..." city view input (the SC4_INPUT variable and the scenario `input` command).
void RunInputScript(const std::string& all) {
    std::size_t at = 0;
    while (at < all.size()) {
        std::size_t end = all.find(',', at);
        if (end == std::string::npos) end = all.size();
        const std::string token = all.substr(at, end - at);
        at = end + 1;
        const std::size_t colon = token.find(':');
        const std::string name = token.substr(0, colon);
        const int hold = colon == std::string::npos ? 30 : std::atoi(token.c_str() + colon + 1);
        sc4::cSC4View3DWin* v = gAppWindow ? gAppWindow->View3D() : nullptr;
        static const std::map<std::string, std::pair<std::uint32_t, std::uint32_t>> kCommands = {
            {"left", {0x6a935cd8, 0x2a94826b}}, {"right", {0x6a935ce0, 0x2a94826e}}, {"up", {0x6a935cdd, 0x2a948272}},
            {"down", {0x6a935ce2, 0x2a948275}}, {"zin", {0x6a935cb7, 0}}, {"zout", {0x6a935cba, 0}},
            {"rl", {0x6a935cc9, 0}}, {"rr", {0x6a935ccc, 0}}, {"bulldoze", {0x6a935d36, 0}},
            {"firetool", {0x6a935d39, 0}}, {"policetool", {0xca935dbd, 0}}, {"query", {0x6a935cf3, 0}},
            {"pipetool", {0x6a935dee, 0}}, {"escape", {0x6a935cf1, 0}}};
        // zin, zout, rl, rr with the simulation thread: as their keys (ZoomNow), at once while the city is free, else with it
        if (const auto it = kCommands.find(name); v && it != kCommands.end() && (name == "zin" || name == "zout" || name == "rl" || name == "rr")) {
            PlayInput([v, command = it->second.first, hold] {
                const auto run = [v, command] { v->ProcessViewCommand(command); };
                const sc4::cSC43DRender* render = native::CityRenderer();
                if (platform::OwnsCityLock() || (render && render->AsksFreely() && native::HeldInput().Empty() && platform::ToolEventQueue().State().depth == 0))
                    run();
                else {
                    const platform::CityExclusive city("script");
                    native::HandleToolEvents();   // the city's camera follows the drawing's first
                    run();
                }
                for (int i = 0; i < hold; ++i) { Frame(); Nap(); }
            });
            std::printf("input: %s for %d frames\n", name.c_str(), hold);
            continue;
        }
        const Played played;
        const auto command = [v](std::uint32_t id) {
            const platform::CityExclusive onCity("script");
            v->ProcessViewCommand(id);
        };
        if (name.rfind("panel@", 0) == 0 && v) {   // panel@HEX: ShowPanel(index)
            const platform::CityExclusive onCity("script");
            v->ShowMayorSubPanel(static_cast<std::uint32_t>(std::strtoul(name.c_str() + 6, nullptr, 16)));
        } else if (name.rfind("zone", 0) == 0 && name.size() > 4 && v) {   // zoneN: the zoning tool for zone type N
            const platform::CityExclusive onCity("script");
            v->InvokeZoningTool(static_cast<std::uint32_t>(std::atoi(name.c_str() + 4)));
        } else if (name.rfind("drag@", 0) == 0) {   // drag@X1xY1xX2xY2: a left drag
            int a = 0, b = 0, c = 0, d = 0;
            std::sscanf(name.c_str() + 5, "%dx%dx%dx%d", &a, &b, &c, &d);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, a, b, 0);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, a, b, 0);
            for (int step = 1; step <= 8; ++step) {
                gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, a + (c - a) * step / 8, b + (d - b) * step / 8, 0x10);
                Frame();
            }
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, c, d, 0);
        } else if (name.rfind("mdrag@", 0) == 0) {   // mdrag@X1xY1xX2xY2[xSTEPS]: a middle drag (the built-in mod "moderncamera" tilts)
            // The middle button has no down / up message: its state is 0x40 of each move's flags (Flags), so the first move
            // presses and the last one, without it, releases.
            // STEPS: an even drag of so many pictures, each presented and paced as the loop's.
            int a = 0, b = 0, c = 0, d = 0, asked = 0;
            std::sscanf(name.c_str() + 6, "%dx%dx%dx%dx%d", &a, &b, &c, &d, &asked);
            const int steps = asked > 0 ? asked : 8;
            bool ended = false;
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, a, b, 0x40);
            for (int step = 1; step <= steps; ++step) {
                gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, a + (c - a) * step / steps, b + (d - b) * step / steps, 0x40);
                Frame();
                if (asked > 0) Nap();
                if (const sc4::cSC43DRender* render = native::CityRenderer(); v && render && !gInDrag.empty() && step >= std::atoi(gInDrag.c_str()) && render->ShowsTiltAhead()) {
                    EndDragWith(v, step, a + (c - a) * step / steps, b + (d - b) * step / steps);
                    ended = true;
                    break;
                }
            }
            if (!std::exchange(gInDrag, {}).empty()) std::printf("indrag: no tilt was shown ahead\n");
            if (!ended) gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, c, d, 0);
        } else if (name.rfind("press@", 0) == 0 || name.rfind("hold@", 0) == 0 || name.rfind("release@", 0) == 0) {
            // press@XxY (move there, left button down), hold@XxY (move with the button held), release@XxY (button up):
            // a drag that can be photographed half way.
            int px = 0, py = 0;
            std::sscanf(name.c_str() + name.find('@') + 1, "%dx%d", &px, &py);
            if (name[0] == 'p') {
                gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, px, py, 0);
                gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, px, py, 0);
            } else if (name[0] == 'h') {
                gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, px, py, 0x10);
            } else {
                gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, px, py, 0);
            }
        } else if (name.rfind("click@", 0) == 0) {   // click@XxY: one left click at a window point
            int cx = 0, cy = 0;
            std::sscanf(name.c_str() + 6, "%dx%d", &cx, &cy);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, cx, cy, 0);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, cx, cy, 0);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, cx, cy, 0);
        } else if (name == "wheel+" || name == "wheel-")
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseWheel, gW / 2, gH / 2, std::uint32_t(name == "wheel+" ? 120 : -120) << 16);
        else if (auto it = kCommands.find(name); it != kCommands.end() && v)
            command(it->second.first);
        for (int i = 0; i < hold; ++i) { Frame(); Nap(); }
        if (auto it = kCommands.find(name); it != kCommands.end() && v && it->second.second) command(it->second.second);
        std::printf("input: %s for %d frames\n", name.c_str(), hold);
    }
}

// A real SDL left click in window points through the live event path: the pointer moved there, pressed, released.
// pumpFrame: how each of its frames is run (the verb `stall` times them).
void SdlClick(float x, float y, const std::function<void()>& pumpFrame = PlayedFrame) {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = x; e.motion.y = y;
    SDL_PushEvent(&e); pumpFrame();
    for (const SDL_EventType type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
        SDL_Event b{};
        b.type = type; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
        b.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.clicks = 1; b.button.x = x; b.button.y = y;
        SDL_PushEvent(&b); pumpFrame();
    }
    for (int i = 0; i < 5; ++i) pumpFrame();
}

// A synthetic double click (the SC4_CLICK variable and the scenario `click` command).
void DoubleClick(int cx, int cy) {
    gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, cx, cy, 0);
    // One frame between the two clicks (the first one selects, the second opens): the second must land inside the double-click time.
    for (int k = 0; k < 2; ++k) {
        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, cx, cy, 0);
        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, cx, cy, 0);
        const int frames = k == 0 ? 1 : 10;
        for (int i = 0; i < frames; ++i) { Frame(); Nap(); }
    }
}

}  // namespace
namespace native {
std::uint32_t NativeSimDayNumber();   // app/NativeCityPanel.cpp
int NativeZoneTypeAt(int x, int z);   // app/NativeDisasters.cpp
void NativeCityDetailCommand(int preference);   // app/NativeCityDetail.cpp (kit verb `citydetail [N]`)

// The HTML windows' fonts (app/NativeWinHtml.cpp, cIGZFontSys::CreateFont): the game font file of the first listed face
// that exists, bold / italic preferred, one shared cGZFont per (file, pixel size, decoration bits 4 / 8: the glyph cache holds the
// underline or strike-through). Null when no listed face exists.
cGZFont* HtmlFont(const std::string& faces, std::uint32_t size, bool bold, bool italic, std::uint32_t decoration) {
    if (!gFontHost || size == 0) return nullptr;
    const std::string path = FindFontFile(faces, bold, italic);
    if (path.empty()) return nullptr;
    // never destroyed: documents still hold their fonts while the process exits
    static auto& cache = *new std::map<std::tuple<std::string, std::uint32_t, std::uint32_t>, cGZFont*>();
    cGZFont*& font = cache[{path, size, decoration & 0xc}];
    if (!font) {
        font = MakeFont(path, size);
        if (!font->Init()) std::printf("font: html face %s size %u did not load\n", path.c_str(), size);
    }
    return font;
}

// A new font of another's file, scaling, advance scaling, spacing and antialiasing, before its Init.
cGZFont* MakeFontLike(cIGZFont* source, std::uint32_t size) {
    cRZString path;
    source->GetFilePath(path);
    cGZFont* font = MakeFont(std::string(path.ToChar(), path.Strlen()), size);
    float x = 1, y = 1;
    source->GetScaling(x, y);
    font->SetScaling(x, y);
    source->GetAdvanceScaling(x, y);
    font->SetAdvanceScaling(x, y);
    int dx = 0, dy = 0;
    source->GetSpacingAdjustment(dx, dy);
    font->SetSpacingAdjustment(dx, dy);
    font->SetAntialiasing(source->GetAntialiasing());
    return font;
}

// A [Font Styles] entry named as an HTML face (the advisor popups name their system fonts, MessageHeader / MessageBody):
// the style's own font file, scaling, advance scaling and line spacing at the page's pixel size, one cGZFont per
// (style, size, decoration bits). Null when no style has that name.
cGZFont* HtmlStyleFont(const std::string& styleName, std::uint32_t size, std::uint32_t decoration) {
    if (size == 0) return nullptr;
    const std::uint32_t id = gFontSource.StyleId(styleName.c_str());
    gz::IWinFont* style = id && RZ::WCM() ? RZ::WCM()->SystemFont(static_cast<int>(id)) : nullptr;
    cIGZFont* source = style ? style->AsFont() : nullptr;
    if (!source) return nullptr;
    std::string key = styleName;
    for (char& c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
    static auto& cache = *new std::map<std::tuple<std::string, std::uint32_t, std::uint32_t>, cGZFont*>();
    cGZFont*& font = cache[{key, size, decoration & 0xc}];
    if (font) return font;
    font = MakeFontLike(source, size);
    if (!font->Init()) std::printf("font: html style %s size %u did not load\n", styleName.c_str(), size);
    return font;
}

gz::IWinFont* CityFont(std::uint32_t styleId) {
    gz::IWinFontSource* fonts = gz::WinFontSource();
    gz::IWinFont* style = fonts && fonts->Available() ? fonts->Font(styleId) : nullptr;
    cIGZFont* source = style ? style->AsFont() : nullptr;
    if (!source || !platform::OnSimThread()) return style;
    static auto& own = *new std::map<std::uint32_t, gz::IWinFont*>();   // the simulation thread's alone
    gz::IWinFont*& font = own[styleId];
    if (font) return font;
    cGZFont* made = MakeFontLike(source, source->GetSize());
    made->SetStyle(static_cast<int>(source->GetStyle()), true);
    made->SetAntialiasingGammaCorrection(source->GetAntialiasingGammaCorrection());
    made->SetAntialiasingSharpness(source->GetAntialiasingSharpness());
    if (!made->Init()) std::printf("font: the city's copy of style %08x did not load\n", styleId);
    made->GetStringWidth("0", 1);   // a font that has drawn keeps its size (the call boxes ask for another), as the windows' has
    font = MakeWinFont(made);
    made->Release();
    return font;
}

// The [Font Styles] name of a style id: the control manager's font mapping ("" when unknown).
std::string FontStyleName(std::uint32_t guid) {
    gz::cIGZWinCtrlMgr* controls = RZ::WCM();
    cIGZString* name = controls ? controls->GetFontMapping(static_cast<int>(guid)) : nullptr;
    return name ? std::string(name->ToChar(), name->Strlen()) : std::string();
}
}  // namespace native
namespace {
bool OnRegionScreen() { return gAppWindow && gAppWindow->CurrentScreen() && gAppWindow->CurrentScreen()->GetID() == 0xea659793; }

// A scenario (scenarios/*.txt): one command per line, `#` starts a comment. The run is repeatable and needs no visible window.
//   frames N              run N frames           wait MS  run frames for MS ms of real time      move X Y  the cursor
//                                                wait-region [N]   run until the region screen shows (at most N frames, default 3000)
//   wait-city [N]         run until a city view exists                  click X Y        a synthetic double click   tap X Y  a single click
//   input TOKENS          the SC4_INPUT tokens (left:20,zin:30,zone1,...)  shot PATH      write the frame as a PNG
//   expect-region / expect-city   fail the run (exit 5) unless that screen is up       quit    stop here
// Returns 0 when every command ran and every expectation held.
// The cIGZGDriver calls the port's GL driver leaves unimplemented (GDriverBase's Unsupported), for the coverage comparison
// with the original's GL driver (phase 6l); scenario and normal runs report them at their end with SC4_DEBUG.
void ReportUnsupportedDriverCalls() {
    if (!std::getenv("SC4_DEBUG") || !gDriver) return;
    std::printf("driver: %zu unsupported call kinds\n", gDriver->UnsupportedCalls().size());
    for (auto& kv : gDriver->UnsupportedCalls()) std::printf("driver: unsupported %s x%d\n", kv.first.c_str(), kv.second);
}

// The script's camera verbs with the simulation thread (app/ScriptView.h): `move` on the drawing's camera, `held` on the city's where the
// view cannot. False: no simulation thread.
bool MoveViewAsAPlayer(std::function<void()> move, std::function<void()> held, int times = 1) {
    const auto free = [] {
        const sc4::cSC43DRender* render = native::CityRenderer();
        return gAppWindow && gAppWindow->View3D() && !native::GraphicsDrawPaused() && render && render->ScrollsFreely();
    };
    const auto waits = [] {
        sc4::cSC43DRender* render = native::CityRenderer();
        return render && !native::GraphicsDrawPaused() && render->ViewWaits();
    };
    const auto fetched = [held = std::move(held)] {   // the city is taken: its camera follows the drawing's first
        native::HandleToolEvents();
        held();
    };
    return native::MoveScriptView({[] { Frame(true); Nap(); }, free, std::move(move), fetched, waits}, times);
}

// ---- the lab's words for the built-in mod "modernbase" (OCB-G2 slice A2), behind SC4_G2PROOF ----
// One picture with all of the static view drawn anew, by the base or as ever.
double G2Draw(sc4::cSC43DRender& render, bool rests) {
    sc4::cSC43DRender::baseRests = rests;
    render.baseWork = {};
    render.ForceFullRedraw();
    InvalidateTree(gMgr->GetMainWindow());
    const double begin = platform::PerfNowMs();
    gMgr->Plot();
    const double took = platform::PerfNowMs() - begin;
    sc4::cSC43DRender::baseRests = false;
    return took;
}
// The backing store after such a picture. It is filled with one colour first, so that a picture that never got there is seen: no fault may be left.
std::vector<std::uint8_t> G2Picture(sc4::cSC43DRender& render, const char* name, bool rests, bool writes) {
    const std::uint32_t w = gDriver->PixelWidth(), h = gDriver->PixelHeight();
    const auto read = [&](std::vector<std::uint8_t>& picture) {
        std::uint32_t wide = 0, high = 0;
        gDriver->BackingStore()->RestoreMovedByFramePixels(0, 0);
        return gDriver->ReadBack(picture, wide, high) && wide == w && high == h && picture.size() == std::size_t(w) * h * 4;
    };
    const auto poisoned = [](const std::vector<std::uint8_t>& picture) {
        std::size_t points = 0;
        for (std::size_t i = 0; i < picture.size(); i += 4) points += picture[i] == 255 && picture[i + 1] == 0 && picture[i + 2] == 255;
        return points;
    };
    float clear[4];
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    gDriver->BackingStore()->SaveFromFrame(0, 0, int(w), int(h), 0, 0);
    std::vector<std::uint8_t> picture;
    const bool filled = read(picture) && poisoned(picture) == std::size_t(w) * h;
    G2Draw(render, rests);
    const auto work = render.baseWork;
    const bool got = read(picture);
    const std::size_t left = poisoned(picture);
    const char* const fault = !filled ? "the store was not filled" : !got ? "not read" : left != 0 ? "not all of it was drawn" : (work.draws != 0) == rests ? "by the other way" : writes && work.written == 0 ? "nothing was written down" : nullptr;
    std::printf("g2base: proof %s draws %u written %zu left %zu %s%s\n", name, work.draws, work.written, left, fault ? "FAILED: " : "ok", fault ? fault : "");
    if (fault) picture.clear();
    return picture;
}
// What a picture is made of: the processor's and the card's time of each part, which ends at its mark. The card is through with one before the next begins.
struct G2Parts {
    GLuint query = 0;
    double begun = 0.0;
    std::vector<std::pair<std::string, std::array<std::vector<double>, 2>>> of;
    void Begin() { glBeginQuery(GL_TIME_ELAPSED, query), begun = platform::PerfNowMs(); }
    void End(const char* part) {
        const double took = platform::PerfNowMs() - begun;
        glEndQuery(GL_TIME_ELAPSED);
        glFinish();
        GLuint64 card = 0;
        glGetQueryObjectui64v(query, GL_QUERY_RESULT, &card);
        auto at = std::ranges::find(of, part, [](const auto& one) { return one.first; });
        if (at == of.end()) at = of.insert(at, {part, {}});
        at->second[0].push_back(took), at->second[1].push_back(double(card) / 1e6);
    }
} g2Parts;
double G2Median(std::vector<double>& of) { return std::ranges::sort(of), (of[(of.size() - 1) / 2] + of[of.size() / 2]) / 2; }

// With the city. same NAME: the settled view as the base has it, as ever twice, and by a base written down anew; point by point. time N: N pictures of
// each kind, by turns. uses yes|no: who draws the static view now. mem: what the base holds.
void G2Base(std::istream& words) {
    std::string what, name;
    words >> what >> name;
    sc4::cSC43DRender* const render = native::CityRenderer();
    if (!std::getenv("SC4_G2PROOF") || !render || !gDriver) return void(std::printf("g2base: FAILED: no city, or SC4_G2PROOF is not set\n"));
    if (render->DrawsInParts() || (render->Movers() && render->ViewWaits())) return void(std::printf("g2base: FAILED: the view is still being drawn in parts or waits for its picture\n"));
    const std::uint32_t w = gDriver->PixelWidth(), h = gDriver->PixelHeight();
    const cS3DVector3 light = render->GetDrawContext()->Daylight();
    std::printf("g2base: view %s %s zoom %d turn %d thread %s base %s light %.3f green %.3f blue %.3f day %u frame %ux%u\n", what.c_str(), name.empty() ? "-" : name.c_str(), render->GetCameraControl()->Zoom(), render->GetCameraControl()->Rotation(),
                render->Movers() ? "on" : "off", render->Base() ? "on" : "off", light.x, light.y, light.z, native::NativeSimDayNumber(), w, h);
    if (what == "uses") {
        G2Draw(*render, false);
        const bool uses = render->baseWork.draws != 0;
        return void(std::printf("g2base: uses %s wanted %s %s\n", uses ? "yes" : "no", name.c_str(), uses == (name == "yes") ? "ok" : "FAILED"));
    }
    scene::CityBase* const base = render->Base();
    if (!base) return void(std::printf("g2base: FAILED: the base is off\n"));
    const auto held = [&] {
        const scene::CityBase::Counts c = base->Count();
        std::printf("g2base: held blocks %zu things %zu olds %zu corners %zu indices %zu runs %zu cardcorners %zu cardindices %zu cardpictures %zu process %zu\n", c.blocks, c.things, c.olds, c.corners, c.indices, c.runs,
                    c.card.corners, c.card.indices, c.card.pictures, c.processBytes);
    };
    if (what == "same") {
        const std::vector<std::uint8_t> kept = G2Picture(*render, "kept", false, false), first = G2Picture(*render, "first", true, false), today = G2Picture(*render, "today", true, false);
        base->AllStale();
        const std::vector<std::uint8_t> anew = G2Picture(*render, "anew", false, true);
        struct Way { const char* name; const std::vector<std::uint8_t>&from, &now; };
        for (const auto& [way, from, now] : {Way{"today", first, today}, {"kept", first, kept}, {"anew", first, anew}, {"renewed", kept, anew}}) {   // renewed: the base against itself, nothing may be out of date
            if (from.empty() || now.empty()) continue;
            const gd::CardDifference d = gd::CompareCards(from, now, int(w), int(h));
            std::printf("g2base: compared %s points %u any %zu more %zu largest %d at %d,%d patches %zu rule %s\n", way, w * h, d.any, d.more, d.largest, d.x, d.y, d.patches.size(), d.Holds(std::size_t(w) * h) ? "holds" : "missed");
            for (std::size_t i = 0; i < std::min<std::size_t>(d.patches.size(), 5); ++i) std::printf("g2base: patch %d,%d-%d,%d points %zu\n", d.patches[i].x0, d.patches[i].y0, d.patches[i].x1, d.patches[i].y1, d.patches[i].points);
            if (const char* folder = std::getenv("SC4_G2PICTURES"); folder && d.more != 0) {   // where they differ, to look at
                const std::string path = std::string(folder) + "/" + name + "_" + way + ".ppm";
                if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
                    std::fprintf(file, "P6 %u %u 255\n", w * 2, h);
                    for (std::uint32_t y = 0; y < h; ++y)
                        for (const std::vector<std::uint8_t>* picture : {&from, &now})
                            for (std::uint32_t x = 0; x < w; ++x)
                                for (const int c : {2, 1, 0}) std::fputc((*picture)[(std::size_t(y) * w + x) * 4 + std::size_t(c)], file);
                    std::fclose(file);
                }
            }
        }
    } else if (what == "time") {
        const int times = std::max(30, std::atoi(name.c_str()));
        // update, draw: the base's own part; plot: the whole picture, processor; card: the same by the card's clock; whole: until the card is through.
        static const char* const kNames[] = {"update", "draw", "plot", "card", "whole"};
        struct Way { const char* name; bool rests; int stale; int pictures; std::vector<double> of[std::size(kNames)]; int faults = 0; };   // stale: 0 nothing, 1 one block, 2 one with a new list, 3 all
        Way ways[] = {{"today", true, 0, times, {}}, {"base", false, 0, times, {}}, {"one", false, 1, times, {}}, {"edit", false, 2, times, {}}, {"all", false, 3, 10, {}}};
        const scene::StaticPicture& sent = render->Statics()->drawing.link.Current().body;
        GLuint query = 0;
        glGenQueries(1, &query);
        std::uint32_t seed = 1;
        base->AllStale();   // what is written after the next picture is what it shows
        G2Draw(*render, false);
        for (Way& way : ways)
            for (int turn = -3; turn < way.pictures; ++turn) {
                if (way.stale == 3) base->AllStale();
                if (way.stale == 1 || way.stale == 2) {   // one that the view shows, with things
                    const std::uint32_t quadrants = std::uint32_t(sent.dimension) * std::uint32_t(sent.dimension);
                    std::uint32_t at = 0;
                    for (int tries = 0; tries < 100000 && (tries == 0 || !base->Holds(at)); ++tries) seed = seed * 1664525u + 1013904223u, at = (seed >> 8) % quadrants;
                    base->ListChanged(at);
                    if (way.stale == 2) base->ListAnew();
                }
                glFinish();   // the card's work is done first: a changed list is timed on the way where the fence has passed (the GL driver's List)
                glBeginQuery(GL_TIME_ELAPSED, query);
                const double begin = platform::PerfNowMs(), plot = G2Draw(*render, way.rests);
                glEndQuery(GL_TIME_ELAPSED);
                glFinish();
                const double whole = platform::PerfNowMs() - begin;
                GLuint64 card = 0;
                glGetQueryObjectui64v(query, GL_QUERY_RESULT, &card);
                const auto& work = render->baseWork;
                if (turn < 0) continue;
                way.faults += (work.draws == 0) != way.rests || (way.stale != 0 && work.written == 0) || (way.stale == 0 && work.written != 0) || ((way.stale == 1 || way.stale == 2) && work.written != 1) || glGetError() != GL_NO_ERROR;
                const double values[] = {work.updateMs, work.drawMs, plot, double(card) / 1e6, whole};
                for (std::size_t v = 0; v < std::size(kNames); ++v) way.of[v].push_back(values[v]);
            }
        g2Parts.query = query;
        for (const bool rests : {true, false}) {
            for (int turn = -3; turn < times; ++turn) {
                if (turn == 0) g2Parts.of.clear();
                glFinish();
                sc4::cSC43DRender::pictureMark = [](const char* part) { g2Parts.End(part), g2Parts.Begin(); };
                g2Parts.Begin();
                G2Draw(*render, rests);
                g2Parts.End("windows");
                sc4::cSC43DRender::pictureMark = nullptr;
            }
            std::printf("g2base: parts %s pictures %d", rests ? "today" : "base", times);
            for (auto& [part, of] : g2Parts.of) std::printf(" %s %zu %.2f %.2f", part.c_str(), of[0].size(), G2Median(of[0]), G2Median(of[1]));   // how often, the processor, the card
            std::printf("\n");
        }
        g2Parts.of.clear();
        glDeleteQueries(1, &query);
        for (Way& way : ways) {
            std::printf("g2base: timed %s pictures %d faults %d", way.name, way.pictures, way.faults);
            for (std::size_t v = 0; v < std::size(kNames); ++v) {
                std::vector<double>& of = way.of[v];
                const double median = G2Median(of);
                std::printf(" %s %.2f %.2f %.2f", kNames[v], median, of[(of.size() * 95 + 99) / 100 - 1], of.back());   // the median, the 95th percentile, the longest
            }
            std::printf("\n");
        }
    } else if (what != "mem") return void(std::printf("g2base: FAILED: no word %s\n", what.c_str()));
    held();
    render->ForceFullRedraw();
}
// Of the picture under way, for `g2wait days`: the processor's time up to each mark of the renderer.
struct G2Marks {
    double at = 0.0;
    std::vector<std::pair<const char*, double>> parts;
    void Begin() { parts.clear(), at = platform::PerfNowMs(); }
    void End(const char* part) { const double now = platform::PerfNowMs(); parts.emplace_back(part, now - std::exchange(at, now)); }
} g2Marks;
// Frames of the game, by itself. mark: an edit begins now. until MS: that many, and when the base wrote down something of the edit first and last. days N
// [rest]: until N days are over, and how long the pictures took; rest: the static view drawn as ever meanwhile. light MS [rest]: the same while the
// daylight changes, for that long. False: the days did not pass.
bool G2Wait(std::istream& words) {
    if (!std::getenv("SC4_G2PROOF")) return std::printf("g2base: FAILED: SC4_G2PROOF is not set\n"), false;
    static double marked = 0.0;
    std::string what, how;
    int amount = 0;
    words >> what;
    sc4::cSC43DRender* const render = native::CityRenderer();
    const auto clearWork = [render] {
        render->baseWork = {};
        if (auto* base = render->Base()) base->TakeLongestUpdate();
    };
    if (what == "mark" || !render) {
        marked = platform::PerfNowMs();
        if (render) clearWork();
        return render != nullptr;
    }
    words >> amount >> how;
    const native::ScriptFrames free;
    const auto day = [] { return !platform::OwnsCityLock() ? native::g_shownCity.Now().dateNumber : native::NativeSimDayNumber(); };
    const std::uint32_t start = day();
    const double begin = platform::PerfNowMs(), end = begin + (what == "days" ? 240000 : amount);
    double first = -1.0, last = -1.0, came = -1.0, firstTook = 0.0;   // came: the first packet of the static view
    std::size_t written = 0, updates = 0;
    std::vector<double> pictures, blockMs, drawMs, redrawn, lit;   // lit: another light than the picture before, and nothing written down
    std::set<std::array<float, 3>> lights;
    const auto daylight = [render] { const cS3DVector3 light = render->GetDrawContext()->Daylight(); return std::array{light.x, light.y, light.z}; };
    std::array<float, 3> shown = daylight();
    const float litFrom = shown[0];
    const auto sent = [render] { return render->Statics() ? render->Statics()->drawing.link.Current().body.sentBytes : 0; };
    const std::uint64_t had = sent();
    sc4::cSC43DRender::baseRests = how == "rest";
    if (what != "until") clearWork();
    double longest = 0.0;   // picture, and its parts
    std::vector<std::pair<const char*, double>> longestParts;
    if (what == "days") sc4::cSC43DRender::pictureMark = [](const char* part) { g2Marks.End(part); };
    while (platform::PerfNowMs() < end && (what != "days" || day() - start < std::uint32_t(amount))) {
        g2Marks.Begin();
        const double before = g2Marks.at;
        Frame(true);
        g2Marks.End("windows");   // and what of the frame follows the renderer's last mark
        const double now = g2Marks.at;
        pictures.push_back(now - before);
        if (now - before > longest) longest = now - before, longestParts = g2Marks.parts;
        const auto work = std::exchange(render->baseWork, {});
        if (came < 0.0 && sent() != had) came = now - marked;
        if (const std::array<float, 3> light = daylight(); lights.insert(light), std::exchange(shown, light) != light && work.draws != 0 && work.written == 0) lit.push_back(now - before);
        if (work.written != 0 && first < 0.0) first = now - marked, firstTook = now - before;
        if (work.written != 0) written += work.written, ++updates, last = now - marked, blockMs.push_back(work.updateMs), drawMs.push_back(work.drawMs), redrawn.push_back(now - before);
        Nap();
    }
    sc4::cSC43DRender::baseRests = false;
    sc4::cSC43DRender::pictureMark = nullptr;
    const std::uint32_t passed = day() - start;
    for (auto* of : {&pictures, &blockMs, &drawMs, &redrawn, &lit}) std::ranges::sort(*of);
    const auto at = [](const std::vector<double>& of, int percent) { return of.empty() ? 0.0 : of[(of.size() * std::size_t(percent) + 99) / 100 - 1]; };
    if (what == "light")
        std::printf("g2base: light %d %s pictures %zu median %.2f p95 %.2f p99 %.2f longest %.2f late %td seconds %.1f lights %zu from %.3f to %.3f still %zu stillmedian %.2f stilllongest %.2f blocks %zu updates %zu updatemedian %.2f updatelongest %.2f withmedian %.2f\n", amount,
                    how == "rest" ? "today" : "base", pictures.size(), at(pictures, 50), at(pictures, 95), at(pictures, 99), at(pictures, 100), std::ranges::count_if(pictures, [](double ms) { return ms > 1000.0 / 60.0; }),
                    (platform::PerfNowMs() - begin) / 1000.0, lights.size(), litFrom, shown[0], lit.size(), at(lit, 50), at(lit, 100), written, updates, at(blockMs, 50), at(blockMs, 100), at(redrawn, 50));
    else if (what == "days") {
        std::printf("g2base: days %u of %d %s pictures %zu median %.2f p95 %.2f p99 %.2f longest %.2f seconds %.1f blocks %zu updates %zu updatemedian %.2f updatelongest %.2f drawmedian %.2f withmedian %.2f\n", passed, amount, how == "rest" ? "today" : "base", pictures.size(),
                    at(pictures, 50), at(pictures, 95), at(pictures, 99), at(pictures, 100), (platform::PerfNowMs() - begin) / 1000.0, written, updates, at(blockMs, 50), at(blockMs, 100), at(drawMs, 50), at(redrawn, 50));
        std::printf("g2base: longest picture %.2f ms:", at(pictures, 100));
        for (const auto& [part, took] : longestParts) std::printf(" %s %.2f", part, took);
        std::printf("\n");
    }
    else std::printf("g2base: edit blocks %zu updates %zu first %.1f last %.1f ms came %.1f picture %.1f\n", written, updates, first, last, came, firstTook);
    if (auto* base = render->Base(); base && platform::PerfLogOn()) {
        const auto work = base->TakeLongestUpdate();
        if (work.totalMs > 0.0)
            platform::PerfNote("modernbase longest update: %.2f ms blocks=%zu things=%zu bytes=%zu walk=%.2f sort_merge=%.2f take=%.2f upload=%.2f (walk, take: one draw in %u timed) "
                               "stale: box=%u record=%u cell=%u list=%u ground=%u reach=%u late=%u all=%u new=%u reordered_lists=%u list=%.2f puts=%zu grown=%zu reread=%zu vertex=%.2f",
                               work.totalMs, work.blocks, work.things, work.bytes, work.walkMs, work.sortMs, work.takeMs, work.uploadMs, gd::kCardTimedDraw, work.stale[0], work.stale[1], work.stale[2],
                               work.stale[3], work.stale[4], work.stale[5], work.stale[6], work.stale[7], work.fresh, work.reordered,
                               work.listMs, work.puts, work.growths, work.reread, work.uploadMs - work.listMs);
    }
    return what != "days" || passed >= std::uint32_t(amount);
}

// The script's verbs that change the city and run no frame of their own: each is one exclusive use of it (excl=script). A verb that
// runs frames takes no such use: the simulation would stand still under it.
bool ScriptCityVerb(const std::string& command) {
    static const std::set<std::string> kVerbs = {
        "accidentcheck", "adlink", "advisorpopups", "alua", "bridgechoose", "brushtool", "cheat", "citydetail", "cmdtext", "command",
        "daynight", "defaultbrush", "demolish", "disaster", "disasterat", "dispatch", "dispatchat", "dispatchfigure", "establish", "floratool", "follow",
        "funding", "g2base", "globaleffect", "growtract", "hour", "hover", "hovered", "ignite", "levelcells", "lotdev", "lotfill", "lua", "mysimchangehouse", "mysimmovein", "mysimpanel",
        "mysimtool", "netline", "netlotpothole", "netlotsverify", "netpreview", "open-city", "open-region", "outofwork", "pipeburst", "placelot",
        "plantwear", "polestyle", "powerfunding", "powerline", "puzzle", "querydump", "querymysim", "queryui", "redraw", "redrawcheck",
        "region-click", "regionview", "renderprop", "riot", "shopprobe", "simpause", "simresume", "simspeed", "situations", "slowcars", "slua", "snow",
        "taxes", "terrainedit", "terraingrid", "terraintool", "toxic", "truckload", "tutorialcheat", "tutorialend", "udi", "viewcmd", "zonealpha",
        "zonerect"};
    return kVerbs.count(command) != 0;
}

// The verbs that push input or press windows: each is played (app/ScriptView.h PlayedInput) from its start to its end. (The
// `input` verb's words and the older SDL verbs do it themselves.)
bool ScriptInputVerb(const std::string& command) {
    static const std::set<std::string> kVerbs = {"basecheck", "click", "dataview", "focus", "holdpause", "modalsweep", "move", "presssweep", "rdrag",
                                                 "tap", "tapat", "tapid", "tapin", "tapvia", "type", "unwind"};
    return kVerbs.count(command) != 0;
}

int RunScenario(const std::string& path) {
    std::ifstream in(path);
    if (!in) { std::printf("scenario: cannot open %s\n", path.c_str()); return 4; }
    std::string line;
    int number = 0;
    std::deque<std::string> injected;   // lines a verb (tutorialdo / tutorialplay) adds in front of the rest of the script
    while (!injected.empty() || std::getline(in, line)) {
        if (!injected.empty()) { line = injected.front(); injected.pop_front(); }
        ++number;
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        std::istringstream words(line);
        std::string command;
        if (!(words >> command)) continue;
        ModalSweepAfterCommand();   // a dialog sweep the last command's dialog ended
        if (gQuit) { std::printf("scenario %d: the game quit\n", number); return 0; }
        std::printf("scenario %d: %s\n", number, line.c_str());
        platform::PerfNote("scenario %d: %s", number, line.c_str());
        std::optional<platform::CityExclusive> whole;
        if (ScriptCityVerb(command)) whole.emplace(platform::CityName("script"));
        std::optional<Played> played;
        if (ScriptInputVerb(command)) played.emplace();
        if (command == "frames") {
            int n = 0; words >> n;
            const native::ScriptFrames free;
            for (int i = 0; i < n; ++i) { Frame(true); Nap(); }
#if defined(OCB_THREADCHECK)
        } else if (command == "stall") {   // stall sim|draw MS [X Y PANEL]: the game's own loop for MS ms as it is; then the next step (with the city) or the
            // next draw of a step's picture stands for MS ms (platform/WaitProbe.h). Printed for both, under the same frame cap: the frames and
            // the longest one. X Y PANEL (sim only): a real left click there (window points) once a step stands; it is answered when the window PANEL
            // (hex id), not shown before, is shown. The log's frame lines from "stall sim begins" to "ends" have the waits.
            std::string where, panelHex; int ms = 0; words >> where >> ms;
            float x = 0, y = 0;
            const bool click = bool(words >> x >> y >> panelHex);
            const auto shown = [panel = std::uint32_t(std::strtoul(panelHex.c_str(), nullptr, 16))] { return FindShownWindow(gMgr->GetMainWindow(), panel) != nullptr; };
            if (const char* why = platform::StallRefusal(where, ms, click, click && shown())) { std::printf("scenario %d: %s\n", number, why); return 4; }
            static std::atomic<int> state;   // 1: it stands, 2: it is over
            state = 0;
            const LoopInput mark;
            const native::ScriptFrames free;
            platform::StallFrames seen;
            double clicked = 0, answered = 0;
            const std::function<void()> frame = [&] {
                const int before = state;
                const double began = NowMs();
                PumpEvents(); Frame(true);
                if (clicked > 0 && answered == 0 && shown()) {   // before the nap, in which the stall may end
                    const bool during = state == 1;
                    answered = NowMs();
                    std::printf("stall %s: the click's panel is shown after %.0f ms, %s\n", where.c_str(), answered - clicked, during ? "during it" : "when it is over");
                }
                Nap();
                seen.Add(before != 2 && state != 0, clicked > 0, NowMs() - began);
            };
            for (const double end = NowMs() + ms; NowMs() < end;) frame();
            seen.armed = true;
            platform::StallArm(where == "sim" ? platform::StallAt::Sim : platform::StallAt::Draw, [ms] {
                state = 1;
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                state = 2;
            });
            for (const double end = NowMs() + ms + 20000; NowMs() < end && (state != 2 || (clicked > 0 && answered == 0));) {
                if (click && clicked == 0 && state == 1) clicked = NowMs(), SdlClick(x, y, frame);
                frame();
            }
            std::printf("stall %s: %d frames, the longest %.1f ms, as it is; %d frames, the longest %.1f ms, while it stood%s\n", where.c_str(), seen.frames[0], seen.longest[0],
                        seen.frames[1], seen.longest[1], click ? " or from the click on" : "");
            if (state != 2 || (click && answered == 0)) { std::printf("scenario %d: no stall, or the panel is not shown\n", number); return 4; }
#endif
        } else if (command == "tapat") {   // tapat X Y: a real SDL left click at a game point (in window points, where the frame shows it)
            int gx = 0, gy = 0; words >> gx >> gy;
            PlayInput([x = GameToWindowX(float(gx)), y = GameToWindowY(float(gy))] { SdlClick(x, y); });
            std::printf("tapat %d,%d\n", gx, gy);
        } else if (command == "wheelat") {   // wheelat X Y N: N real SDL wheel steps at a game point, one a frame; N < 0: towards the player
            int gx = 0, gy = 0, steps = 0; words >> gx >> gy >> steps;
            PlayInput([x = GameToWindowX(float(gx)), y = GameToWindowY(float(gy)), steps] {
                for (int i = 0; i < std::abs(steps); ++i) {
                    SDL_Event e{};
                    e.type = SDL_EVENT_MOUSE_WHEEL; e.wheel.windowID = SDL_GetWindowID(gWindow); e.wheel.y = steps < 0 ? -1.0f : 1.0f; e.wheel.mouse_x = x; e.wheel.mouse_y = y;
                    SDL_PushEvent(&e); PlayedFrame();
                }
            });
        } else if (command == "sdlmotion") {   // sdlmotion X Y: a real SDL pointer motion with no button held (window points), then a frame
            float x = 0, y = 0; words >> x >> y;
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = x; e.motion.y = y;
            PlayInput([&e] { SDL_PushEvent(&e); PlayedFrame(); });
        } else if (command == "sdlsweep") {   // sdlsweep X0 Y0 X1 Y1 MS [1 [KEY]]: real SDL pointer motions to and fro between two game points, one a frame
            // and a second each way, for MS ms, in the game's own loop; 1: with the left button held;
            // KEY (SDL's name) is pressed half way and released 100 ms later: the lot tool's move drops a press and release that both still wait
            // (saves and timings of a script with a key do not compare with builds before that)
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            int ms = 0, drag = 0;
            std::string half;
            words >> x0 >> y0 >> x1 >> y1 >> ms >> drag >> half;
            x0 = GameToWindowX(x0), y0 = GameToWindowY(y0), x1 = GameToWindowX(x1), y1 = GameToWindowY(y1);   // the window may have fewer points
            const auto button = [&](SDL_EventType type, float x, float y) {
                SDL_Event b{};
                b.type = type; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
                b.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.clicks = 1; b.button.x = x; b.button.y = y;
                SDL_PushEvent(&b);
            };
            bool held = false;
            const auto key = [&](bool down) {
                SDL_Event k{};
                k.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                k.key.windowID = SDL_GetWindowID(gWindow); k.key.key = SDL_GetKeyFromName(half.c_str()); k.key.down = down;
                SDL_PushEvent(&k);
            };
            const native::ScriptFrames free;
            const double start = ScriptNowMs();
            float x = x0, y = y0;
            for (int n = 0; ScriptNowMs() < start + ms; ++n) {
                const float at = float(std::abs(std::fmod((ScriptNowMs() - start) / 1000.0 + 1.0, 2.0) - 1.0));
                x = x0 + (x1 - x0) * at; y = y0 + (y1 - y0) * at;
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = x; e.motion.y = y;
                e.motion.state = drag && n > 0 ? SDL_BUTTON_LMASK : 0;
                SDL_PushEvent(&e);
                if (drag && n == 0) button(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y);
                if (!half.empty() && !held && ScriptNowMs() >= start + ms / 2) key(held = true);
                if (held && ScriptNowMs() >= start + ms / 2 + 100) { key(held = false); half.clear(); }
                PlayedFrame();
            }
            if (held) key(false);
            if (drag) button(SDL_EVENT_MOUSE_BUTTON_UP, x, y);
            PlayedFrames(5);
        } else if (command == "sdlclick") {   // sdlclick X Y: a real SDL left click in window points, through the live event path
            float x = 0, y = 0; words >> x >> y;
            PlayInput([x, y] { SdlClick(x, y); });
        } else if (command == "sdlregion") {   // sdlregion @X,Z: a real SDL left click on that region tile (the centroid of the window
            // points the region view's hit test answers with it, every 4th point), through the live event path
            std::string at; words >> at;
            int tileX = -1, tileZ = -1;
            std::sscanf(at.c_str(), "@%d,%d", &tileX, &tileZ);
            auto* screen = gAppWindow ? dynamic_cast<sc4::cSC4WinRegionScreen*>(gAppWindow->CurrentScreen()) : nullptr;
            long sumX = 0, sumY = 0, hits = 0;
            if (screen && screen->View())
                for (int y = 0; y < int(screen->GetH()); y += 4)
                    for (int x = 0; x < int(screen->GetW()); x += 4)
                        if (sc4::RegionViewCity* city = screen->View()->GetCityAtPoint(x, y); city && city->x == tileX && city->z == tileZ)
                            sumX += x, sumY += y, ++hits;
            if (!hits) { std::printf("sdlregion %d,%d: %s\n", tileX, tileZ, screen ? "tile not on screen" : "no region screen"); continue; }
            std::printf("sdlregion %d,%d: click at %ld,%ld\n", tileX, tileZ, sumX / hits, sumY / hits);
            PlayInput([x = float(sumX / hits), y = float(sumY / hits)] { SdlClick(x, y); });
        } else if (command == "sdlhold") {   // sdlhold X Y MS: the left button pressed at a window point, held for MS ms of frames, released
            float x = 0, y = 0;
            int ms = 0;
            words >> x >> y >> ms;
            PlayInput([&] {
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = x; e.motion.y = y;
                SDL_PushEvent(&e); PlayedFrame();
                for (const SDL_EventType type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
                    SDL_Event b{};
                    b.type = type; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
                    b.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.clicks = 1; b.button.x = x; b.button.y = y;
                    SDL_PushEvent(&b); PlayedFrame();
                    if (type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                        const double end = ScriptNowMs() + ms;
                        while (ScriptNowMs() < end) PlayedFrame();
                    }
                }
            });
        } else if (command == "sdldrag") {   // sdldrag X0 Y0 X1 Y1 [held | HOLDMS]: a real SDL left-button drag (window points) as tools/obinput.c's
            // `drag` gives the original: pressed at the start, 30 moves 30 ms apart to the end, released 100 ms later (held: by sdlrelease)
            // (HOLDMS: the button stays down that long at the end with small moves, so a drag to the edge scrolls the view)
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            std::string held;
            words >> x0 >> y0 >> x1 >> y1 >> held;
            bool pressed = false;   // not native::g_buttons: with the simulation thread a press may wait in the line of input
            const auto push = [&](SDL_EventType type, float px, float py) {
                SDL_Event e{};
                e.type = type;
                if (type == SDL_EVENT_MOUSE_MOTION) {
                    e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = px; e.motion.y = py;
                    e.motion.state = pressed ? SDL_BUTTON_LMASK : 0;
                } else {
                    e.button.windowID = SDL_GetWindowID(gWindow); e.button.button = SDL_BUTTON_LEFT;
                    e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; e.button.clicks = 1; e.button.x = px; e.button.y = py;
                }
                if (type != SDL_EVENT_MOUSE_MOTION) pressed = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                SDL_PushEvent(&e);
            };
            const auto hold = [&](double ms) { const double end = ScriptNowMs() + ms; do PlayedFrame(); while (ScriptNowMs() < end); };
            PlayInput([&] {
                push(SDL_EVENT_MOUSE_MOTION, x0, y0); hold(80);
                push(SDL_EVENT_MOUSE_BUTTON_DOWN, x0, y0);
                for (int step = 1; step <= 30; ++step) { hold(30); push(SDL_EVENT_MOUSE_MOTION, x0 + (x1 - x0) * step / 30, y0 + (y1 - y0) * step / 30); }
                const double holdEnd = ScriptNowMs() + std::atoi(held.c_str());   // "held": 0
                for (int step = 0; ScriptNowMs() < holdEnd; ++step) { hold(60); push(SDL_EVENT_MOUSE_MOTION, x1, y1 + float(step % 2 ? 0 : 2)); }
                hold(100);
                if (held != "held") push(SDL_EVENT_MOUSE_BUTTON_UP, x1, y1);
                PlayedFrames(5);
            });
        } else if (command == "sdlrelease") {   // sdlrelease X Y: the left button that `sdldrag ... held` left down moves there and goes up
            float x = 0, y = 0;
            words >> x >> y;
            PlayInput([&] {
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION;
                e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = x; e.motion.y = y; e.motion.state = SDL_BUTTON_LMASK;
                SDL_PushEvent(&e); PlayedFrame();
                e = {};
                e.type = SDL_EVENT_MOUSE_BUTTON_UP;
                e.button.windowID = SDL_GetWindowID(gWindow); e.button.button = SDL_BUTTON_LEFT; e.button.clicks = 1; e.button.x = x; e.button.y = y;
                SDL_PushEvent(&e);
                PlayedFrames(5);
            });
        } else if (command == "inputburst") {   // inputburst N MSGAP [PANELX PANELY [ZONEX ZONEY]]: N rounds of ordinary input (app/ScriptView.h's
            // BurstRound: tool key, panel click, held arrow, zoom keys, wheel, a zoning drag undone), an event each MSGAP ms while the game's loop
            // goes on; ends when the line of input is empty. Game points; the panel's default is the top speed's button, which a city
            // that runs at another speed or is paused takes.
            int rounds = 0, gap = 0;
            words >> rounds >> gap;
            float at[4] = {174.0f, float(gH - 43), float(gW) / 2, float(gH) * 0.4f};
            for (float& value : at)
                if (float given = 0; words >> given) value = given;
            PlayInput([&] {
                for (int round = 0; round < rounds; ++round)
                    for (const native::BurstEvent& step : native::BurstRound(round, at[0], at[1], at[2], at[3])) {
                        SDL_Event e = BurstSdlEvent(step);
                        SDL_PushEvent(&e);
                        const double end = ScriptNowMs() + gap;
                        do PlayedFrame(); while (ScriptNowMs() < end);
                    }
                PlayedFrames(5);
            });
            std::printf("inputburst: %d rounds, %d ms apart\n", rounds, gap);
        } else if (command == "focuswin") {   // focuswin: the window with the keyboard focus (id, class) and its parents
            cIGZWin* w = gMgr ? gMgr->GZGetFocus() : nullptr;
            std::printf("focuswin:");
            for (int depth = 0; w && depth < 8; ++depth, w = w->GetParentWin())
                std::printf(" %08x(%s)", w->GetID(), typeid(*w).name());
            std::printf("\n");
        } else if (command == "focus") {   // focus 0|1: the window loses / gains the keyboard focus, as an SDL window event through HandleEvent
            int gained = 1; words >> gained;
            SDL_Event e{};
            e.type = gained ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST;
            e.window.windowID = SDL_GetWindowID(gWindow);
            e.window.data1 = kScriptedFocus;
            SDL_PushEvent(&e); PlayedFrame();
            std::printf("focus %d\n", gained ? 1 : 0);
        } else if (command == "drawsystem") {   // drawsystem: the framework's draw system service, its cache clock, its GL buffer caches (resident ones hold textures)
            void* raw = nullptr;
            cGZFramework* framework = cGZFramework::FrameWork();
            if (framework && framework->GetSystemService(kGZSID_cGZDrawSystem, kGZIID_cIGZDrawSystem, &raw) && raw) {
                auto* system = static_cast<cGZDrawSystem*>(static_cast<cIGZDrawSystem*>(raw));
                std::printf("drawsystem: clock %u caches %zu resident %zu\n", system->GetBufferCacheClock(), system->CacheCount(), system->ResidentCacheCount());
                system->Release();
            } else {
                std::printf("drawsystem: no service\n");
            }
        } else if (command == "disasters") {   // disasters: the disaster menu's items (exemplar ids with their effect and manager)
            native::NativeDisasterMenuReport();
        } else if (command == "disaster") {   // disaster HEXID [HEXTYPE]: what picking that item of the disaster menu does (the tool becomes current), or of another catalog type (4a2b2467: puzzle pieces, 6a47<rule>)
            std::string hex, type = "4a2b2464";
            words >> hex >> type;
            const std::uint32_t id = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view) view->InvokeCatalogItemCommand(std::uint32_t(std::strtoul(type.c_str(), nullptr, 16)), id, false);
            std::printf("disaster %08x: %s\n", id, view ? (view->GetCurrentViewInputControl() ? "a tool is current" : "no tool") : "no view");
        } else if (command == "rdrag") {   // rdrag X Y DX DY MS [held]: a real SDL right-button drag (window points), held for MS ms
            // of frames; held: while the left button stays down too, after `sdldrag ... held` and until `sdlrelease X Y`
            float x = 0, y = 0, dx = 0, dy = 0;
            int ms = 0;
            std::string held;
            words >> x >> y >> dx >> dy >> ms >> held;
            const SDL_MouseButtonFlags left = held == "held" ? SDL_BUTTON_LMASK : 0;
            bool pressed = false;   // not native::g_buttons: with the simulation thread a press may wait in the line
            const auto push = [&](SDL_EventType type, float px, float py) {
                SDL_Event e{};
                e.type = type;
                if (type == SDL_EVENT_MOUSE_MOTION) {
                    e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = px; e.motion.y = py;
                    e.motion.state = left | (pressed ? SDL_BUTTON_RMASK : 0);
                } else {
                    pressed = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                    e.button.windowID = SDL_GetWindowID(gWindow); e.button.button = SDL_BUTTON_RIGHT;
                    e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; e.button.clicks = 1; e.button.x = px; e.button.y = py;
                }
                SDL_PushEvent(&e);
            };
            PlayInput([&] {
                push(SDL_EVENT_MOUSE_MOTION, x, y); PlayedFrame();
                push(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y); PlayedFrame();
                for (int step = 1; step <= 10; ++step) { push(SDL_EVENT_MOUSE_MOTION, x + dx * step / 10, y + dy * step / 10); PlayedFrame(); }
                const double end = ScriptNowMs() + ms;
                for (int n = 0; ScriptNowMs() < end; ++n) {   // the hand is never quite still: a pixel either way
                    push(SDL_EVENT_MOUSE_MOTION, x + dx + float(n % 3 - 1), y + dy);
                    PlayedFrame();
                }
                if (const char* shot = std::getenv("SC4_VIEWDRAG_SHOT")) WritePng(shot);   // the drag's picture while still held
                push(SDL_EVENT_MOUSE_BUTTON_UP, x + dx, y + dy); PlayedFrame();
                PlayedFrames(5);
            });
        } else if (command == "audit") {   // audit: renderer models made for another zoom (stale models drawing over new ones)
            native::AuditRendererModels();
        } else if (command == "probe") {   // probe X Y: the buildings around the ground under a logical view point
            int px = 0, py = 0;
            words >> px >> py;
            float hit[3] = {};
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view && view->PickTerrain(px, py, hit, true)) {
                std::printf("probe %d,%d: ground %.0f,%.0f\n", px, py, hit[0], hit[2]);
                native::ProbeBuildingsAt(hit[0], hit[2], 24.0f);
            } else {
                std::printf("probe %d,%d: no ground\n", px, py);
            }
        } else if (command == "protection") {   // protection: the fire and police simulators' station and jail lists, and the month's crimes
            native::NativeProtectionReport();
        } else if (command == "dispatches") {   // dispatches: the records, their vehicles and states
            native::NativeDispatchReport();
        } else if (command == "generators") {   // generators: the automata the generators made, where they are on screen
            native::NativeGeneratorReport();
        } else if (command == "udi") {   // udi [start GROUP X Z [R] | take X Z [GROUP] | steer ACCEL TURN | cmd N 1|0 | mouse X Y | stop | groups]: U-Drive-It through the tool's own entry points; bare: status
            std::string rest; std::getline(words >> std::ws, rest);
            native::NativePlayerDriveCommand(rest);
        } else if (command == "trailers") {   // trailers [N]: the trailer vehicles (first N on screen) and their cars
            int limit = 8;
            words >> limit;
            native::NativeTrailerReport(limit);
        } else if (command == "cars") {   // cars [N]: the traffic automata (how many follow a path, states, layers) and N followed samples
            int samples = 6;
            words >> samples;
            native::NativeCarReport(samples);
        } else if (command == "follow") {   // follow [stop]: the view follows the driving car that is nearest to where it looks, as after a shift-click with the query tool
            std::string what; words >> what;
            if (sc4::cSC43DRender* render = native::CityRenderer()) native::NativeFollowCar(what == "stop" ? nullptr : &render->GetCameraControl()->ViewTarget().x);
        } else if (command == "mysims") {   // mysims: every MySim of the city, its state, residence, job and dispatch
            native::NativeMySimReport();
        } else if (command == "mysimtool") {   // mysimtool NAME: a MySim moves in as the pick-sim window does it (MoveIn): the move-in tool waits on the view
            std::string name;
            words >> name;
            native::NativeMySimStartMoveIn(name.empty() ? "Mayor" : name.c_str());
        } else if (command == "mysimchangehouse") {   // mysimchangehouse: the My Sim panel's move button: the change-house tool on the view
            native::NativeMySimChangeHouse();
        } else if (command == "mysimmovein") {   // mysimmovein NAME [female]: a MySim moves in (the agent simulator's MoveIn + the move-in tool's SetResidence)
            std::string name, sex;
            words >> name >> sex;
            native::NativeMySimMoveIn(name.empty() ? "Mayor" : name.c_str(), sex != "female", 1);
        } else if (command == "demandtotals") {   // demandtotals: every demand's totals beside what the buildings account for (read-only)
            native::NativeDemandTotalsReport();
        } else if (command == "lotsrect") {   // lotsrect X0 Z0 X1 Z1: the zoned lots overlapping a cell rectangle (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeLotsRectReport(x0, z0, x1, z1);
        } else if (command == "constructions") {   // constructions: the construction occupants, their crews and the crew members a save would write as null (read-only)
            native::NativeConstructionReport();
        } else if (command == "decline") {   // decline: the lots by state and what the tract developer abandoned / reoccupied
            native::NativeDeclineReport();
        } else if (command == "demandcaps") {   // demandcaps: every demand's supply, demand, active demand and cap ratio (read only; bench)
            // The cap ratio (cSC4Demand::GetDemandCap, 0..1) is set on a demand from its cap demand: that one's demand over its
            // supply (DemandSimulator.cpp, link type 0x47bb3f41); cap relief buildings add to the cap demand's supply.
            sc4::cSC4City* city = native::HostCity();
            cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::DemandSimulator) : nullptr;
            void* raw = nullptr;
            sc4::cSC4DemandSimulator* simulator = nullptr;
            if (object && object->QueryInterface(sc4::kGZIID_cISC4DemandSimulator, &raw) && raw) {
                auto* demandSim = static_cast<sc4::cISC4DemandSimulator*>(raw);
                simulator = dynamic_cast<sc4::cSC4DemandSimulator*>(demandSim);
                demandSim->Release();   // the city holds it
            }
            int count = 0;
            if (simulator)
                for (const auto& [key, demand] : simulator->DemandsForTest()) {
                    if (!demand) continue;
                    ++count;
                    std::printf("demandcaps: demand %x id %x supply %.1f demand %.1f active %.1f cap %.4f\n", key, demand->GetId(),
                                static_cast<double>(demand->QuerySupplyValue()), static_cast<double>(demand->QueryDemandValue()),
                                static_cast<double>(demand->QueryActiveDemandValue()), static_cast<double>(demand->GetDemandCap()));
                }
            std::printf("demandcaps: %d demands%s\n", count, simulator ? "" : " (no demand simulator)");
        } else if (command == "growtract") {   // growtract TYPE X Z: the tract developer's Grow on the tract of a city cell for one developer type (hex)
            std::string type;
            int x = 0, z = 0;
            words >> type >> x >> z;
            native::NativeGrowTractReport(static_cast<std::uint32_t>(std::strtoul(type.c_str(), nullptr, 16)), x, z);
        } else if (command == "buildingcosts") {   // buildingcosts TEXT: the catalogue's construction and monthly cost of the buildings named with TEXT
            std::string rest; std::getline(words >> std::ws, rest);
            native::NativeBuildingCostReport(rest.c_str());
        } else if (command == "zonecapacity") {   // zonecapacity: the building development simulator's zone capacity map (read only)
            native::NativeZoneCapacityReport();
        } else if (command == "lotdev") {   // lotdev: the lot developer's life cycle (initialized, messages by type, night-light deque)
            native::NativeLotDeveloperReport();
        } else if (command == "aircraft") {   // aircraft: the aircraft manager's airports, runway markers and every aircraft
            native::NativeAircraftReport();
        } else if (command == "trains") {   // trains [N]: the city's track cells, the trains and buses, and the first N engines with their cars
            int limit = 8;
            words >> limit;
            native::NativeTrainReport(limit);
        } else if (command == "lua") {   // lua CODE: run CODE in the city's automata script VM and print what it returns
            std::string code;
            std::getline(words, code);
            native::NativeRunCityLua(code.c_str());
        } else if (command == "slua") {   // slua CODE: run CODE in the script server's Lua (the sc4app command table); it runs on the next ticks
            std::string code;
            std::getline(words, code);
            native::NativeRunScriptServerLua(code.c_str());
        } else if (command == "alua") {   // alua CODE: run CODE in the app's Lua (the advisors' VM) and print what it returns
            std::string code;
            std::getline(words, code);
            native::NativeRunAppLua(code.c_str());
        } else if (command == "advisors") {   // advisors: every advisor and its active advices
            native::NativePrintAdvisors();
        } else if (command == "drivemode") {   // drivemode: the vehicle manager's driving mode as the simulator and the ambience read it
            native::NativeDriveModeReport();
        } else if (command == "situations") {   // situations [initiate GUID | accept [PNG]]: the city situation manager (tracks, active mission, status, timers); initiate posts the situation message the mission cheat posts; accept arms the next dialog's accept through its window procedure
            std::string rest;
            std::getline(words, rest);
            native::NativeSituationsCommand(rest);
        } else if (command == "ticker") {   // ticker: the news ticker's queue, flipper ring and scroll
            native::NativeTickerReport();
        } else if (command == "advisorpopups") {   // advisorpopups 0|1: the Game Preferences' advisor popups checkbox (0x4a7f19f5, preference byte 0xf0b)
            int on = 1; words >> on;
            std::uint8_t* preferences = native::BootApplication() ? native::BootApplication()->GetPreferences() : nullptr;
            if (preferences) preferences[0xf0b] = on ? 1 : 0;
            std::printf("advisorpopups: %s\n", !preferences ? "no preferences" : on ? "on" : "off");
        } else if (command == "terrainflags") {   // terrainflags: hidden-terrain cell flags against the city file's (SC4_TERRAINHIDEDEBUG=1)
            native::NativeTerrainHidingReport();
        } else if (command == "redraw") {   // redraw: the renderer redraws the whole view (static view and backing store included)
            if (sc4::cSC43DRender* render = native::CityRenderer()) render->ForceFullRedraw();
        } else if (command == "redrawcheck") {
            // redrawcheck PATH: the frame as drawn (PATH_a.png), then the whole view drawn again from scratch with nothing
            // ticked in between (PATH_b.png): the same camera and the same automata, so the city must match pixel for pixel
            // when the backing store kept up with the camera. The word has the city, so that is drawn at once, never in parts (cSC43DRender::Draw).
            std::string target; words >> target;
            sc4::cSC43DRender* const render = native::CityRenderer();
            if (render && (render->DrawsInParts() || (render->Movers() && render->ViewWaits()))) {
                std::printf("redrawcheck %s: not compared, the view is still being drawn in parts or waits for its picture\n", target.c_str());
                continue;
            }
            WritePng(target + "_a.png");
            if (render) render->ForceFullRedraw();
            InvalidateTree(gMgr->GetMainWindow());
            gMgr->Plot();
            WritePng(target + "_b.png");
            std::printf("redrawcheck %s\n", target.c_str());
        } else if (command == "renderprop") {   // renderprop NAME VALUE: sets a bool or int render property and sends the render-properties-changed message
            std::string name; int value = 0;
            words >> name >> value;
            auto* properties = dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties);
            if (!properties) { std::printf("renderprop: no render properties\n"); continue; }
            const std::string key = name.size() > 1 && name[0] == 'k' && std::isupper(static_cast<unsigned char>(name[1])) ? name.substr(1) : name;   // kName or name
            const std::uint32_t asBool = properties->BoolPropertyIDFromName(key.c_str()), asInt = properties->IntPropertyIDFromName(key.c_str());
            if (asBool != 0xffffffffu) properties->SetBoolValue(asBool, value != 0);
            else if (asInt != 0xffffffffu) properties->SetIntValue(asInt, value);
            else { std::printf("renderprop: no property %s\n", name.c_str()); continue; }
            std::printf("renderprop %s = %d (%s %u)\n", name.c_str(), value, asBool != 0xffffffffu ? "bool" : "int", asBool != 0xffffffffu ? asBool : asInt);
            if (SL::spMS2) {
                auto* message = new cRZMessage2Standard();
                message->AddRef();
                message->SetType(0xc9f775bb);
                SL::spMS2->MessageSend(message);
                message->Release();
            }
        } else if (command == "wintree") {   // wintree [DEPTH]: the window tree under the main window (id, visible, area, kids)
            int depth = 4; words >> depth;
            DumpTree(gMgr->GetMainWindow(), 0, depth);
        } else if (command == "winhide") {   // winhide ID: hides the first window with id ID (hex) under the main window
            std::string text; words >> text;
            const std::uint32_t id = static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 16));
            cIGZWin* window = id ? gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(id) : nullptr;
            if (window) window->HideWindow();
            std::printf("winhide %08x: %s\n", id, window ? "hidden" : "not found");
        } else if (command == "dataview") {   // dataview HEX: every map view window's SetDataView (0xf3 = the transportation map), by the way a button's
            // goes (sc4/WinMapView.cpp, WithCity); played until the whole city has the view's filter
            std::string text; words >> text;
            const std::uint32_t view = static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 16));
            struct Ctx { std::uint32_t view; int found; static void Walk(cIGZWin* w, Ctx* c) {
                if (auto* map = dynamic_cast<sc4::cSC4WinMapView*>(w)) {
                    ++c->found;
                    platform::CityCall([map, view = c->view, id = w->GetID(), visible = w->IsVisible()] {
                        std::printf("dataview %x: map view %08x visible %d -> %s\n", view, id, visible, map->SetDataView(view) ? "set" : "refused");
                    });
                }
                w->EnumChildren(0x22ba0121, [](cIGZWin*, std::uint32_t, void* child, void* x) { Walk(static_cast<cIGZWin*>(child), static_cast<Ctx*>(x)); return true; }, c);
            } };
            Ctx ctx{view, 0};
            Ctx::Walk(gMgr->GetMainWindow(), &ctx);
            if (ctx.found == 0) std::printf("dataview %x: no map view\n", view);
            const auto walks = [] { const sc4::cSC4ModelMaker* maker = native::CityModelMaker(); return maker && maker->FilterWalkWaiting(); };
            for (int i = 0; platform::CityStepsNow() && i < 2000 && (PlayedWaits() || walks()); ++i) PlayedFrame();
            if (walks()) std::printf("dataview %x: not over after 2000 pictures\n", view);
        } else if (command == "cityview") {   // cityview: the city view's compass, alert border and other parts as they stand
            native::NativeCityViewReport();
        } else if (command == "registry") {   // registry: the game-data registry's entry tree
            native::NativeRegistryReport();
        } else if (command == "menubutton" || command == "menuitem" || command == "menureport" || command == "tapentry") {
            // menubutton HEXID: the toolbar button's click as its window sends it (cSC4View3DWin::HandleButtonActivated);
            // menuitem HEXID: the open palette's item with that id clicked (the catalog's own mouse up, so its message is posted);
            // menureport: the open palette's menu id and items (type, id, name); of a shelf also where the shown ones lie;
            // tapentry N|grey: a real SDL click on the shelf's shown entry N (from the end if negative), or on the first grey one
            std::string text;
            words >> text;
            const std::uint32_t id = static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 16));
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (!view) { std::printf("%s: no city view\n", command.c_str()); continue; }
            auto catalogOf = [&]() -> sc4::cSC4WinCatalogView* {
                cIGZWin* frame = view->TertiaryMenu();
                cIGZWin* window = frame ? frame->GetChildWindowFromID(0x8a2cad8bu) : nullptr;
                return window ? dynamic_cast<sc4::cSC4WinCatalogView*>(window) : nullptr;
            };
            if (command == "menubutton") {
                cIGZWin* button = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(id);
                cIGZWin* sender = button ? button->GetParentWin() : nullptr;
                if (!sender) { std::printf("menubutton %08x: not found\n", id); continue; }
                cGZMessage message{3, 0x287259f6u, id, 0};
                view->HandleButtonActivated(sender, message);
                std::printf("menubutton %08x: open menu %08x\n", id, view->TertiaryMenuState());
            } else if (command == "menuitem") {
                sc4::cSC4WinCatalogView* catalog = catalogOf();
                int index = -1;
                for (int i = 0; catalog && i < catalog->GetItemCount(); ++i)
                    if (catalog->ItemAt(i)->GetItemID() == id) index = i;
                if (index < 0) { std::printf("menuitem %08x: not in the open palette\n", id); continue; }
                catalog->SetHighlightedItem(index);
                catalog->GZOnMouseUpL(0, 0, 0);
                std::printf("menuitem %08x: clicked\n", id);
            } else if (command == "tapentry") {
                sc4::cSC4WinCatalogView* catalog = catalogOf();
                std::vector<int> shown;
                for (int i = 0; catalog && catalog->IsShelf() && i < catalog->GetItemCount(); ++i)
                    if (catalog->EntryRect(i).right && (text != "grey" || !catalog->ItemAt(i)->GetEnabled())) shown.push_back(i);
                int at = text == "grey" ? 0 : std::atoi(text.c_str());
                if (at < 0) at += static_cast<int>(shown.size());
                if (at < 0 || at >= static_cast<int>(shown.size())) { std::printf("tapentry %s: not found\n", text.c_str()); continue; }
                sc4::cISC4CatalogItem* item = catalog->ItemAt(shown[at]);
                const cRZRect rect = catalog->EntryRect(shown[at]);
                int x = (rect.left + rect.right) / 2, y = (rect.top + rect.bottom) / 2;
                catalog->WindowToScreenCoordinates(x, y);
                std::printf("tapentry %s: %d id %08x at %d,%d enabled %d name %s\n", text.c_str(), shown[at], item->GetItemID(), x, y, item->GetEnabled(), item->GetName().ToChar());
                PlayInput([wx = GameToWindowX(float(x)), wy = GameToWindowY(float(y))] { SdlClick(wx, wy); });
            } else {
                sc4::cSC4WinCatalogView* catalog = catalogOf();
                std::printf("menureport: open menu %08x, %d items\n", view->TertiaryMenuState(), catalog ? catalog->GetItemCount() : -1);
                for (int i = 0; catalog && i < catalog->GetItemCount(); ++i) {
                    sc4::cISC4CatalogItem* item = catalog->ItemAt(i);
                    std::printf("menuitem type %08x id %08x %s\n", item->GetItemType(), item->GetItemID(), item->GetName().ToChar());
                    if (!catalog->IsShelf()) continue;
                    cRZRect at = catalog->EntryRect(i);   // on the screen; the others are scrolled out
                    if (at.right == at.left) continue;
                    catalog->WindowToScreenCoordinates(at.left, at.top);
                    catalog->WindowToScreenCoordinates(at.right, at.bottom);
                    std::printf("menuentry %d id %08x at %d,%d,%d,%d enabled %d selected %d\n", i, item->GetItemID(), at.left, at.top, at.right, at.bottom,
                                item->GetEnabled(), i == catalog->SelectedIndex());
                }
            }
        } else if (command == "daynight") {   // daynight HEXID: the city view's day / night menu button (ca35cb74 cycle, ca35cb76 day, ca35cb78 night), in process
            std::string id;
            words >> id;
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (!view) { std::printf("daynight: no city view\n"); continue; }
            if (id.empty()) { std::printf("daynight: visual time mode %d\n", native::NativeVisualTimeMode()); continue; }   // no id: only the report
            view->DoDayNightMenu(static_cast<std::uint32_t>(std::strtoul(id.c_str(), nullptr, 16)));
            std::printf("daynight %s -> visual time mode %d\n", id.c_str(), native::NativeVisualTimeMode());
        } else if (command == "clock") {   // clock: the city clock's game time and whether it is paused or hidden-paused
            native::NativeClockReport();
        } else if (command == "hour") {   // hour N: the city clock jumps to hour N (its hour, minute and day/night messages)
            int hour = 12; words >> hour;
            native::NativeSetClockHour(hour);
        } else if (command == "citydetail") {   // citydetail [N]: the city detail preference (N 1..3: set, as the Graphics options do; read at the next city load) and the lot props and flora standing
            int preference = -1; if (!(words >> preference)) preference = -1;
            native::NativeCityDetailCommand(preference);
        } else if (command == "exemplarprop") {   // exemplarprop GROUP INSTANCE PROPERTY (hex): an exemplar property as the game reads it
            std::uint32_t group = 0, instance = 0, property = 0;
            words >> std::hex >> group >> instance >> property >> std::dec;
            native::NativeExemplarPropertyReport(group, instance, property);
        } else if (command == "propdev") {   // propdev: the prop developer's lists (night lights, timed, seasonal, power, signs)
            native::NativePropDeveloperReport();
        } else if (command == "animated") {   // animated [N]: the animation coordinator and the first N ticking props' frames
            int limit = 8;
            words >> limit;
            native::NativeAnimationReport(limit);
        } else if (command == "lotfill") {   // lotfill [on|off|dump FILE]: the built-in mod's pieces shown, taken away or written down, and their number
            std::string word, file;
            words >> word >> file;
            native::LotFillCommand(word, file);
        } else if (command == "simspeed") {   // simspeed N: the simulator's speed (0 turtle, 1 llama, 2 cheetah)
            int speed = 2;
            words >> speed;
            // the simulator ignores anything but 0-2, as the original does (3 is its "not set yet" value)
            if (speed < 0 || speed > 2) std::printf("simspeed: %d is not a speed (0 turtle, 1 llama, 2 cheetah), ignored\n", speed);
            if (sc4::cSC4Simulator* simulator = native::CitySimulatorObject()) {
                simulator->SetSimSpeed(speed);
                std::printf("simspeed %d\n", simulator->GetSimSpeed());
            }
        } else if (command == "simpause" || command == "simresume") {   // the simulator's pause count (a check that compares with the save)
            if (sc4::cSC4Simulator* simulator = native::CitySimulatorObject()) {
                if (command == "simpause") simulator->Pause();
                else simulator->Resume();
                std::printf("%s: paused %d\n", command.c_str(), simulator->IsPaused() ? 1 : 0);
            }
        } else if (command == "ignite") {   // ignite X Z [force]: sets the occupants of a city cell alight (the torch's call)
            int x = 0, z = 0;
            std::string force;
            words >> x >> z >> force;
            native::NativeIgniteCell(x, z, force == "force");
        } else if (command == "pipeburst") {   // pipeburst X Z: the pipe-burst manager starts at a cell (-1 -1: its own search)
            int x = -1, z = -1;
            words >> x >> z;
            native::NativePipeBurstStart(x, z);
        } else if (command == "toxic") {   // toxic X Z: a toxic spill starts at a city cell
            int x = 0, z = 0;
            words >> x >> z;
            native::NativeToxicStart(x, z);
        } else if (command == "toxics") {   // toxics: the toxic waste occupants
            native::NativeToxicReport();
        } else if (command == "netmanager") {   // netmanager: what the network manager's host answers, its remaps, tools and filters
            native::PrintNetworkManagerHost();
        } else if (command == "powerline") {   // powerline X1 Z1 X2 Z2: the power line tool lays a line between two cells (its placement API)
            int x1 = 0, z1 = 0, x2 = 0, z2 = 0;
            words >> x1 >> z1 >> x2 >> z2;
            native::NativeLayPowerLine(x1, z1, x2, z2);
        } else if (command == "powertotals") {   // powertotals: the saved power needs beside what the buildings account for (read-only)
            native::NativePowerTotalsReport();
        } else if (command == "powerplants") {   // powerplants: each plant's rated output, wear, condition, efficiency and output now
            native::NativePowerPlantReport();
        } else if (command == "poles") {   // poles X0 Z0 X1 Z1: the poles and wires of a cell rectangle and the power grid there
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativePowerPoleReport(x0, z0, x1, z1);
        } else if (command == "bridges") {   // bridges [X0 Z0 X1 Z1]: a water map of the city (or the rectangle) and every bridge piece
            int x0 = -1, z0 = -1, x1 = -1, z1 = -1;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeBridgeReport(x0, z0, x1, z1);
        } else if (command == "oneway") {   // oneway X0 Z0 X1 Z1: the network pieces of a cell rectangle with their one-way directions (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeOneWayReport(x0, z0, x1, z1);
        } else if (command == "bridgechoose") {   // bridgechoose TYPE X1 Z1 X2 Z2 [ROW]: the network tool UI's drag and bridge chooser (rows, then ROW and Place)
            std::uint32_t type = 0;
            int x1 = 0, z1 = 0, x2 = 0, z2 = 0, row = -1;
            words >> type >> x1 >> z1 >> x2 >> z2 >> row;
            native::NativeBridgeChooser(type, x1, z1, x2, z2, row);
        } else if (command == "pick") {   // pick X Y: the occupant whose model the renderer picks at a logical view point (read only)
            int px = 0, py = 0, kind = -1;
            words >> px >> py;
            if (!(words >> kind)) kind = -1;
            native::PickOccupantAt(px, py, kind);
        } else if (command == "zonerect") {   // zonerect TYPE X0 Z0 X1 Z1: the zoning tool places a cell rectangle as its mouse-up does
            int type = 0, x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> type >> x0 >> z0 >> x1 >> z1;
            native::NativeZoneRect(type, x0, z0, x1, z1);
        } else if (command == "terraingrid") {   // terraingrid [toggle]: the terrain view's grid switch (toggle: as the grid key's message)
            std::string what; words >> what;
            native::NativeTerrainGridCommand(what == "toggle");
        } else if (command == "levelcells") {   // levelcells [X Z]: the cells the terrain view draws level under lots
            int x = -1, z = -1;
            const bool one = static_cast<bool>(words >> x >> z);
            native::NativeLevelCellsCommand(one, x, z);
        } else if (command == "zonealpha") {   // zonealpha N: the zone overlay's alpha as a data view sets it (-1: back to the default)
            int alpha = -1; words >> alpha;
            native::NativeZoneAlpha(alpha);
        } else if (command == "polestyle") {   // polestyle [back]: SC4SIM.dll's pole style switch, as Tab (Shift+Tab) with the power line tool
            std::string back;
            words >> back;
            const bool taken = sc4::cSC4PowerLineTool::CyclePoleStyle(back == "back");
            const native::PowerPoleStyle* style = sc4::cSC4PowerLineTool::ActivePoleStyle();
            std::printf("polestyle: %s, active %s\n", taken ? "switched" : "no SC4SIM.dll power poles", style ? style->name.c_str() : "vanilla");
        } else if (command == "netline") {   // netline TYPE X1 Z1 X2 Z2 [lane|tunnel]: a network tool lays a line as the drag's release does (neighbor connections too)
            std::uint32_t type = 0;
            int x1 = 0, z1 = 0, x2 = 0, z2 = 0;
            std::string word;
            words >> type >> x1 >> z1 >> x2 >> z2 >> word;
            native::NativeLayNetworkLine(type, x1, z1, x2, z2, word);
        } else if (command == "dynparticles") {   // dynparticles: the dynamic particle system's bodies (count, kinematic, active cells), read-only
            sc4::cSC4DynamicParticleSystem* system = sc4::cSC4DynamicParticleEffect::DynamicSystem();
            if (!system) {
                std::printf("dynparticles: no system\n");
            } else {
                int bodies = 0, kinematic = 0;
                for (sc4::cSC4DynamicParticle& particle : system->Particles()) {
                    if (!particle.object) continue;
                    ++bodies;
                    if (particle.object->kinematic) ++kinematic;
                }
                std::printf("dynparticles: particles %zu bodies %d kinematic %d active cells %zu\n", system->Particles().size(), bodies, kinematic,
                            system->ActiveCellCount());
            }
        } else if (command == "netpreview") {   // netpreview TYPE X1 Z1 X2 Z2 [tunnel] | clear: the drag's preview and demolition highlight, held
            std::string rest; std::getline(words >> std::ws, rest);
            native::NativeNetworkPreview(rest);
        } else if (command == "puzzles") {   // puzzles [ID]: the intersection rules (puzzle pieces), their rings and cells (read-only)
            std::string id;
            words >> id;
            native::NativePuzzleReport(id.empty() ? 0u : static_cast<std::uint32_t>(std::strtoul(id.c_str(), nullptr, 16)));
        } else if (command == "placelot") {   // placelot ID|b:BUILDING X Z FACING [X1 Z1]: the place-lot tool's own check and placement (hex ids)
            std::string id;
            int x = 0, z = 0, facing = 0, x1 = -1, z1 = -1;
            words >> id >> x >> z >> facing;
            if (!(words >> x1 >> z1)) x1 = z1 = -1;   // optional: search the rectangle up to (x1, z1); facing -1 = any
            native::NativePlaceLotAt(id, x, z, facing, x1, z1);
        } else if (command == "puzzle") {   // puzzle ID X Z ROT: the intersection tool's own search, dry run and placement at a cell (hex ID)
            std::string id;
            int x = 0, z = 0, rotation = 0;
            words >> id >> x >> z >> rotation;
            native::NativePlacePuzzle(static_cast<std::uint32_t>(std::strtoul(id.c_str(), nullptr, 16)), x, z, rotation);
        } else if (command == "netcells") {   // netcells X0 Z0 X1 Z1: every network piece on the cells, flags, piece, edges (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeNetworkCellReport(x0, z0, x1, z1);
        } else if (command == "netconn") {   // netconn X0 Z0 X1 Z1: netcells, then the traffic simulator's networks, connections and transit switches per cell (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeNetworkCellReport(x0, z0, x1, z1);
            native::NativeNetworkConnectionReport(x0, z0, x1, z1);
        } else if (command == "roadcells") {   // roadcells X0 Z0 X1 Z1: every road junction: capacity, traffic, pothole, cars on it, plants (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeRoadCellReport(x0, z0, x1, z1);
        } else if (command == "netends") {   // netends [N]: up to N line ends (a piece with one neighbor of its type) and their edges (read-only)
            int limit = 40;
            words >> limit;
            native::NativeNetworkEndReport(limit);
        } else if (command == "intxpieces") {   // intxpieces: every pre-built intersection piece of the city (read-only)
            native::NativeIntersectionPieceReport();
        } else if (command == "prebuiltpieces") {   // prebuiltpieces X0 Z0 X1 Z1: the pre-built model pieces, support models, shadow textures (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativePreBuiltPieceReport(x0, z0, x1, z1);
        } else if (command == "supports") {   // supports X0 Z0 X1 Z1: the network pieces with support structures (lips, walls, pylons) (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeSupportStructureReport(x0, z0, x1, z1);
        } else if (command == "terrainheights") {   // terrainheights X0 Z0 X1 Z1: the terrain altitude at every vertex of a rectangle (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeTerrainHeightsReport(x0, z0, x1, z1);
        } else if (command == "uiscript") {   // uiscript INSTANCE (hex): the UI script {0, 0x96a006b0, INSTANCE} built under the main window, then removed
            std::string hex; words >> hex;
            const std::uint32_t instance = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            cIGZWin* main = gMgr ? gMgr->GetMainWindow() : nullptr;
            cIGZWin* made = main ? native::CreateWindowFromScript(cGZPersistResourceKey{0, 0x96a006b0, instance}, main, 0) : nullptr;
            std::printf("uiscript %08x: %s\n", instance, made ? "built" : "not built");
            if (made) {
                main->ChildDelete(made);
                made->Release();
            }
        } else if (command == "globaleffect") {   // globaleffect HEXID: the city view's global effect trigger asserted (as an advisor script's GlobalEffectOn)
            std::string hex; words >> hex;
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            const std::uint32_t id = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            if (view) view->AssertGlobalEffectTrigger(id);
            std::printf("globaleffect %08x: %s\n", id, view ? (view->GetGlobalEffectTriggerState(id) ? "on" : "off") : "no city view");
        } else if (command == "terraintool") {   // terraintool N: the city view's global terrain tool N (7 = the level terrain tool)
            int tool = 0; words >> tool;
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view) view->RunGlobalTerrainTool(tool);
            sc4::cSC4ViewInputControl* current = view ? view->GetCurrentViewInputControl() : nullptr;
            std::printf("terraintool %d: %s, current tool %#x\n", tool, view ? "run" : "no city view", current ? current->GetID() : 0u);
        } else if (command == "toolinhand") {   // toolinhand [TAG]: the tool on top, and what it places (a lot and its facing, a zone, a network)
            std::string tag; words >> tag;
            const platform::CityExclusive onCity("script");
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            sc4::cSC4ViewInputControl* tool = view ? view->GetCurrentViewInputControl() : nullptr;
            if (auto* lot = dynamic_cast<sc4::cSC4ViewInputControlPlaceLot*>(tool)) std::printf("toolinhand %s: lot %08x facing %d\n", tag.c_str(), lot->LotConfigurationId(), lot->Facing());
            else if (auto* zone = dynamic_cast<sc4::cSC4ViewInputControlZone*>(tool)) std::printf("toolinhand %s: zone %d\n", tag.c_str(), zone->ZoneType());
            else if (auto* net = dynamic_cast<sc4::cSC4ViewInputControlNetworkTool*>(tool)) std::printf("toolinhand %s: network %u\n", tag.c_str(), net->NetworkType());
            else std::printf("toolinhand %s: %s\n", tag.c_str(), tool ? typeid(*tool).name() : "none");
        } else if (command == "figures") {   // figures [TAG]: the Figures panel's lines, and the city's own figures beside them (read-only)
            std::string tag; words >> tag;
            const platform::CityExclusive onCity("script");
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            cIGZWin* panel = view ? view->AsIGZWin()->GetChildWindowFromID(native::kFiguresWindow) : nullptr;
            if (!panel) std::printf("figures %s: closed\n", tag.c_str());
            else std::printf("figures %s: panel %d %d %d %d\n", tag.c_str(), panel->GetL(), panel->GetT(), panel->GetW(), panel->GetH());
            for (int i = 0; panel && i < native::kFigureCount; ++i) {
                cIGZWin* name = panel->GetChildWindowFromID(native::kFigureName + i);
                cIGZWin* value = panel->GetChildWindowFromID(native::kFigureValue + i);
                if (name && value && value->IsVisible()) std::printf("figures %s: line %d %s = %s\n", tag.c_str(), i, name->GetCaption().ToChar(), value->GetCaption().ToChar());
            }
            const native::CityFigures own = native::g_shownCity.Take();
            std::printf("figures %s: own date %d %d %d population %d funds %lld rating %d demands", tag.c_str(), sc4::cSC4View3DWin::ClockYear(own.year, own.startYear), own.month, own.day, own.population,
                        static_cast<long long>(own.funds), own.mayorRating);
            for (std::size_t i = 0; i < std::size(native::kShownDemands); ++i) std::printf(" %04x:%lld", native::kShownDemands[i], std::llround(own.demands[i].value));
            std::printf("\n");
        } else if (command == "brushtool") {   // brushtool HEXTYPE: a terrain brush as the landscape menu opens it (InvokeLandscapeTool(type, false))
            std::string hex; words >> hex;
            const std::uint32_t type = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view) view->InvokeLandscapeTool(type, false);
            sc4::cSC4ViewInputControl* current = view ? view->GetCurrentViewInputControl() : nullptr;
            std::printf("brushtool %08x: %s, current tool %#x\n", type, view ? "invoked" : "no city view", current ? current->GetID() : 0u);
        } else if (command == "defaultbrush") {   // defaultbrush N FLAG: the landscape menu's default brush buttons (ApplyDefaultTerrainBrush; the tree button = 6 1)
            int brush = 0, flag = 0; words >> brush >> flag;
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view) view->ApplyDefaultTerrainBrush(brush, flag != 0);
            sc4::cSC4ViewInputControl* current = view ? view->GetCurrentViewInputControl() : nullptr;
            std::printf("defaultbrush %d %d: %s, current tool %#x\n", brush, flag, view ? "applied" : "no city view", current ? current->GetID() : 0u);
        } else if (command == "floratool") {   // floratool [HEXTYPE]: the tree tool as the flora menu opens it (InvokeCatalogItemCommand(0xea5ad08d, type)); no type: the first species loaded
            std::string hex; words >> hex;
            std::uint32_t type = hex.empty() ? 0 : std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            if (type == 0)
                if (sc4::cSC4FloraSimulator* flora = native::CityFloraSimulator()) {
                    std::vector<std::uint32_t> types;
                    flora->GetAllFloraTypes(types);
                    if (!types.empty()) type = types.front();
                }
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view && type) view->InvokeCatalogItemCommand(0xea5ad08d, type, false);
            sc4::cSC4ViewInputControl* current = view ? view->GetCurrentViewInputControl() : nullptr;
            std::printf("floratool %08x: %s, current tool %#x\n", type, view && type ? "invoked" : "no city view or species", current ? current->GetID() : 0u);
        } else if (command == "terrainedit") {   // terrainedit X0 Z0 X1 Z1 RISE REASON: raise a vertex rectangle, redisplay with a reason
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            float rise = 0.0f;
            std::uint32_t reason = 0;
            words >> x0 >> z0 >> x1 >> z1 >> rise >> reason;
            native::NativeTerrainEdit(x0, z0, x1, z1, rise, reason);
        } else if (command == "tunnelparams") {   // tunnelparams TYPE: a network type's tunnel rules (slopes, portal exemplars, clearances)
            std::uint32_t type = 0;
            words >> type;
            native::NativeTunnelParams(type);
        } else if (command == "heights") {   // heights X1 Z1 X2 Z2: the mean terrain height of each cell along a row or column
            int x1 = 0, z1 = 0, x2 = 0, z2 = 0;
            words >> x1 >> z1 >> x2 >> z2;
            native::NativeTerrainLine(x1, z1, x2, z2);
        } else if (command == "cellscreen") {   // cellscreen X Z: a cell center's viewport point under the current camera
            int x = 0, z = 0;
            words >> x >> z;
            native::NativeCellScreen(x, z);
        } else if (command == "crews") {   // crews [X0 Z0 X1 Z1]: the running network construction crews, their vehicles, the pieces in a rectangle
            int x0 = -1, z0 = -1, x1 = -1, z1 = -1;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeConstructionCrewReport(x0, z0, x1, z1);
        } else if (command == "tunnels") {   // tunnels: every tunnel portal, its model, its other end and its paths
            native::NativeTunnelReport();
            native::NativeTrafficTunnelReport();
        } else if (command == "ferries") {   // ferries: the ferry terminals, their links, riders and counters (read-only)
            native::NativeFerryReport();
        } else if (command == "watercraft") {   // watercraft: the watercraft manager's terminals, routes, marina buildings and boats
            native::NativeWatercraftReport();
        } else if (command == "accidentcheck") {   // accidentcheck N: up to N traffic accident checks, until one makes an accident
            int tries = 1;
            words >> tries;
            native::NativeAccidentCheck(tries);
        } else if (command == "plantwear") {   // plantwear: every power plant's wear just past its failure limit (the next month fails it)
            native::NativeWearOutPowerPlants();
        } else if (command == "powerfunding") {   // powerfunding PERCENT: the power department's funding (as the budget window sets it)
            int percent = 100;
            words >> percent;
            native::NativeSetPowerFunding(percent);
        } else if (command == "roadfunding") {   // roadfunding [PERCENT]: the road and mass transit departments' funding, then the damaged cells and the cell counts
            int percent = -1;
            if (!(words >> percent)) percent = -1;
            native::NativeRoadFunding(percent);
        } else if (command == "demolish") {   // demolish X0 Z0 X1 Z1 [PRIVILEGE]: the bulldozer's commit on a cell rectangle (default the player's privilege 1; 0 = as the tutorial asks), effects on
            sc4::DemolitionRegion region;
            words >> region.bounds.x0 >> region.bounds.z0 >> region.bounds.x1 >> region.bounds.z1;
            int privilege = 1;
            if (!(words >> privilege)) privilege = 1;
            std::int64_t cost = 0;
            const bool ok = native::DemolishRegion(true, region, privilege, 1, false, &cost);
            std::printf("demolish %d,%d..%d,%d -> %s, cost %lld\n", region.bounds.x0, region.bounds.z0, region.bounds.x1, region.bounds.z1,
                        ok ? "ok" : "refused", static_cast<long long>(cost));
        } else if (command == "zones") {   // zones X0 Z0 X1 Z1: the zone type of every cell of a rectangle (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            std::printf("zones %d,%d..%d,%d\n", x0, z0, x1, z1);
            for (int zz = z0; zz <= z1; ++zz) {
                std::printf("  z=%3d:", zz);
                for (int xx = x0; xx <= x1; ++xx) std::printf(" %2d", native::NativeZoneTypeAt(xx, zz));
                std::printf("\n");
            }
        } else if (command == "walls") {   // walls: the lot retaining walls and their models
            native::NativeWallReport();
        } else if (command == "ports") {   // ports: the airport and seaport developers' ports
            native::NativePortReport();
        } else if (command == "funding") {   // funding max|report: every budget department's funding (max: each at its maximum allowed, its buildings too; bench)
            std::string option;
            words >> option;
            native::FundingReport(option == "max");
        } else if (command == "taxes") {   // taxes report | R|C|I|all RATE: the tax types' rates in percent (RATE sets every wealth level of the family; bench)
            std::string family;
            float rate = 0.0f;
            words >> family;
            if (family != "report" && !(words >> rate)) family = "usage";
            native::TaxesCommand(family, rate);
        } else if (command == "landfill") {   // landfill: the landfill zones, their garbage and tiles, and the city's garbage figures
            native::NativeLandfillReport();
        } else if (command == "pipebursts") {   // pipebursts: every burst's leaking and waiting pipes
            native::NativePipeBurstReport();
        } else if (command == "netlotpothole") {   // netlotpothole X Z [0|1]: the pothole message's handler on a cell
            int x = 0, z = 0, damaged = 1;
            words >> x >> z >> damaged;
            native::NativeNetworkLotPothole(x, z, damaged != 0);
        } else if (command == "netlotsverify") {   // netlotsverify: restyle every piece and compare with the saved style
            native::NativeNetworkLotVerify();
        } else if (command == "streetstale") {   // streetstale: how many street and avenue cells have an out-of-date style (changes nothing)
            native::NativeStreetStaleReport();
        } else if (command == "netlots") {   // netlots X Z [R]: the network lot manager and the pieces around a cell
            int x = 0, z = 0, r = 1;
            words >> x >> z >> r;
            native::NativeNetworkLotReport(x, z, r);
        } else if (command == "pipecells") {   // pipecells X Z: the pipes and network pieces on the 3x3 cells around a cell
            int x = 0, z = 0;
            words >> x >> z;
            native::NativeUndergroundCellsReport(x, z);
        } else if (command == "subways") {   // subways [N] [paths]: the subway pieces and connections (the first N of each), with "paths" their train paths
            int limit = 12;
            std::string option;
            words >> limit >> option;
            native::NativeSubwayReport(limit, option == "paths");
        } else if (command == "subwayroute") {   // subwayroute X0 Z0 X1 Z1 ALLOWED START: a traffic path search between two cells (hex type masks)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            std::string allowed = "41", start = "1";
            words >> x0 >> z0 >> x1 >> z1 >> allowed >> start;
            native::NativeSubwayRouteReport(x0, z0, x1, z1, static_cast<std::uint32_t>(std::strtoul(allowed.c_str(), nullptr, 16)),
                                            static_cast<std::uint32_t>(std::strtoul(start.c_str(), nullptr, 16)));
        } else if (command == "triprect") {   // triprect X0 Z0 X1 Z1: the trips of the lots touching a cell rectangle (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeTripRectReport(x0, z0, x1, z1);
        } else if (command == "tripprobe") {   // tripprobe X0 Z0 X1 Z1 [DESTFLAG]: commuter searches from a lot rect (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0, flag = 7;
            words >> x0 >> z0 >> x1 >> z1 >> flag;
            native::NativeTripProbeReport(x0, z0, x1, z1, flag);
        } else if (command == "cellconn") {   // cellconn X0 Z0 X1 Z1: the traffic connection words of a cell rectangle (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeCellConnectionReport(x0, z0, x1, z1);
        } else if (command == "modesplit") {   // modesplit [LABEL]: the commute mode split of the traffic simulator's trips (read-only)
            std::string label;
            words >> label;
            native::NativeModeSplitReport(label.c_str());
        } else if (command == "slowcars") {   // slowcars [LABEL]: passing cars, their steps in jams, new / removed / refused
            std::string label = "-";
            words >> label;
            native::NativeSlowCarsReport(label.c_str());
        } else if (command == "parkcount") {   // parkcount [LABEL]: routed commuters by job density and arrival mode (read-only)
            std::string label = "-";
            words >> label;
            native::NativeParkCountReport(label.c_str());
        } else if (command == "truckload") {
            std::string label = "-";
            words >> label;
            native::NativeTruckLoadReport(label.c_str());
        } else if (command == "parkprobe") {   // parkprobe [LABEL] [walkcar] [exact]: parking's effect on the commuters' ways (read-only)
            std::string label = "-", option;
            words >> label;
            bool walkCar = false, exact = false;
            while (words >> option) {
                walkCar = walkCar || option == "walkcar";
                exact = exact || option == "exact";
            }
            native::NativeParkProbeReport(label.c_str(), walkCar, exact);
        } else if (command == "shopprobe") {   // shopprobe [LABEL] [check|kept] [PERCENT]: shopping trips measured only (read-only)
            std::string label = "-", option;
            words >> label;
            bool check = false, kept = false;
            int centrePercent = 10;
            while (words >> option) {
                if (option == "check") check = true;
                else if (option == "kept") kept = true;
                else if (const int n = std::atoi(option.c_str()); n > 0) centrePercent = n;
            }
            native::NativeShopProbeReport(label.c_str(), check, centrePercent, kept);
        } else if (command == "outofwork") {   // outofwork [X0 Z0 X1 Z1]: Realistic City's workers without a job (read-only)
            int homes[4] = {};
            const bool rect = static_cast<bool>(words >> homes[0] >> homes[1] >> homes[2] >> homes[3]);
            const native::CityFigures own = native::g_shownCity.Take();
            native::NativeOutOfWorkReport(sc4::cSC4View3DWin::ClockYear(own.year, own.startYear), rect ? homes : nullptr);
        } else if (command == "routeparity") {   // routeparity [N]: stored commuter routes searched again toward their destinations (read-only)
            int limit = 0;
            words >> limit;
            native::NativeRouteParityReport(limit);
        } else if (command == "freightprobe") {   // freightprobe X0 Z0 X1 Z1: freight destinations and one freight search from a lot (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            words >> x0 >> z0 >> x1 >> z1;
            native::NativeFreightReport(x0, z0, x1, z1);
        } else if (command == "fires") {   // fires: the fire disaster's state, one line per fire
            native::NativeFireReport();
        } else if (command == "policepower") {   // policepower X0 Z0 X1 Z1 STEP: the police power map the riots read (read-only)
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0, step = 8;
            words >> x0 >> z0 >> x1 >> z1 >> step;
            native::NativePolicePowerReport(x0, z0, x1, z1, step);
        } else if (command == "riot") {   // riot X Z: a riot starts on the road nearest to a city cell (what a mayor rating hotspot does)
            int x = 0, z = 0;
            words >> x >> z;
            native::NativeStartRiot(x, z);
        } else if (command == "riots") {   // riots: every riot's phase and leaders
            native::NativeRiotReport();
        } else if (command == "querylist") {   // querylist [SKIPUI] [N]: buildings with a query window other than SKIPUI (hex)
            std::string skip;
            int limit = 40;
            words >> skip >> limit;
            native::NativeQueryReport(skip.empty() ? 0u : static_cast<std::uint32_t>(std::strtoul(skip.c_str(), nullptr, 16)), limit);
        } else if (command == "queryui") {   // queryui UI: the query dialog of the first building whose query window is UI (hex)
            std::string ui;
            words >> ui;
            native::NativeQueryOpenUi(static_cast<std::uint32_t>(std::strtoul(ui.c_str(), nullptr, 16)));
        } else if (command == "querymysim") {   // querymysim [SLOT]: the query dialog of a MySim's residence
            int slot = 0;
            words >> slot;
            native::NativeMySimQueryHome(slot);
        } else if (command == "querydump") {   // querydump X Z: the debug query's Query.txt dump of a city cell (what its click writes)
            int x = 0, z = 0;
            words >> x >> z;
            sc4::cSC4ViewInputControlQuery::WriteDetailedDebugInfo(x, z);
            std::printf("querydump %d,%d\n", x, z);
        } else if (command == "pedestrians") {   // pedestrians [N]: the pedestrian manager's count and the first N on screen
            int limit = 8;
            words >> limit;
            native::NativePedestrianReport(limit);
        } else if (command == "dispatchat") {   // dispatchat TYPE PX PY: the same, to the ground under a screen point
            std::uint32_t type = 0;
            int px = 0, py = 0;
            words >> type >> px >> py;
            float hit[3] = {};
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (view && view->PickTerrain(px, py, hit, true))
                std::printf("dispatchat %u %d,%d = %.0f,%.0f: id %u\n", type, px, py, hit[0], hit[2], native::NativeDispatchAt(type, hit[0], hit[2]));
            else
                std::printf("dispatchat %u %d,%d: no ground\n", type, px, py);
        } else if (command == "occupantcount") {   // occupantcount TYPEHEX: the occupant manager's count beside the automata managers'
            std::string hex;
            words >> hex;
            const auto type = static_cast<std::uint32_t>(std::strtoul(hex.c_str(), nullptr, 16));
            int inManager = 0, inAutomata = 0;
            native::NativeOccupantCensus(type, inManager, inAutomata);
            std::printf("occupantcount %08x: occupant manager %d, automata managers %d\n", type, inManager, inAutomata);
        } else if (command == "dispatchfigure") {   // dispatchfigure N [DX DZ]: police to the Nth crime figure (group 0x4102), offset by DX,DZ
            int n = 0;
            float dx = 0.0f, dz = 0.0f;
            words >> n >> dx >> dz;
            const float lo[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, hi[3] = {3.4e38f, 3.4e38f, 3.4e38f};
            std::vector<sc4::cISC4Occupant*> all;
            native::NativeOccupantsInBox(lo, hi, 0x496e5783u, -1, all);   // the pedestrians, from the occupant manager
            int seen = 0;
            bool sent = false;
            for (sc4::cISC4Occupant* o : all) {
                if (!sent && o->IsOccupantGroup(0x4102) && seen++ == n) {
                    float p[3] = {};
                    o->GetPosition(p);
                    std::printf("dispatchfigure %d at %.0f,%.0f: id %u\n", n, p[0], p[2], native::NativeDispatchAt(0, p[0] + dx, p[2] + dz));
                    sent = true;
                }
                o->Release();
            }
            if (!sent) std::printf("dispatchfigure %d: no such figure (%d)\n", n, seen);
        } else if (command == "dispatch") {   // dispatch TYPE X Z: send a unit (0 police car, 1 fire engine, 5 fire plane, 6 police helicopter) to a world position
            std::uint32_t type = 0;
            float x = 0.0f, z = 0.0f;
            words >> type >> x >> z;
            std::printf("dispatch %u %.0f,%.0f: id %u\n", type, x, z, native::NativeDispatchAt(type, x, z));
        } else if (command == "look") {   // look X Z: the camera's target to a world position (on the ground)
            float x = 0.0f, z = 0.0f;
            words >> x >> z;
            sc4::cSC43DRender* render = native::CityRenderer();
            if (sc4::cSC4CameraControl* camera = render ? render->GetCameraControl() : nullptr) {
                cS3DVector3 target;
                target.x = x;
                target.y = 270.0f;
                target.z = z;
                const auto held = [camera, target] { camera->SetViewTargetPosition(target); };
                native::AnnounceCameraScroll(true);
                if (!MoveViewAsAPlayer([target] { native::CityRenderer()->LookFreely(target); }, held)) held();
                native::AnnounceCameraScroll(false);
                std::printf("look %.0f,%.0f\n", x, z);
                WaitForViewModels();
            }
        } else if (command == "rotate") {   // rotate N: the camera to rotation N (0..3), zoom kept, as the rotate buttons do
            int rotation = 0;
            words >> rotation;
            sc4::cSC43DRender* render = native::CityRenderer();
            if (sc4::cSC4CameraControl* camera = render ? render->GetCameraControl() : nullptr) {
                const int wanted = rotation & 3, before = camera->Rotation();
                const auto held = [camera, wanted] { camera->SetZoomAndRotation(camera->Zoom(), wanted); };
                const auto asked = [wanted] { gAppWindow->View3D()->AskView({}, 0, (wanted - native::CityRenderer()->AskedView().rotation) & 3); };
                const bool ok = MoveViewAsAPlayer(asked, held) ? before != wanted && camera->Rotation() == wanted
                                                               : camera->SetZoomAndRotation(camera->Zoom(), wanted);
                std::printf("rotate %d: %s\n", wanted, ok ? "set" : "refused");
                WaitForViewModels();
            }
        } else if (command == "zoom") {   // zoom N: the camera to zoom level N (0..4), rotation kept, as the zoom buttons do
            int zoom = 0;
            words >> zoom;
            sc4::cSC43DRender* render = native::CityRenderer();
            if (sc4::cSC4CameraControl* camera = render ? render->GetCameraControl() : nullptr) {
                const int before = camera->Zoom();
                const auto held = [camera, zoom] { camera->SetZoomAndRotation(zoom, camera->Rotation()); };
                const auto asked = [zoom] { gAppWindow->View3D()->AskView(zoom, 0, 0); };
                // (the view clamps a level that it does not have; the camera refuses it)
                const bool ok = zoom >= 0 && zoom <= 4 && MoveViewAsAPlayer(asked, held) ? before != zoom && camera->Zoom() == zoom
                                                                                       : camera->SetZoomAndRotation(zoom, camera->Rotation());
                std::printf("zoom %d: %s (now %d)\n", zoom, ok ? "ok" : "refused", camera->Zoom());
                WaitForViewModels();
            }
        } else if (command == "tap") {   // a single click (toolbar buttons toggle: a double click turns them on and off again)
            int x = 0, y = 0; words >> x >> y;
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, x, y, 0);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, x, y, 0);
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, x, y, 0);
            for (int i = 0; i < 5; ++i) { Frame(); Nap(); }
        } else if (command == "move") {   // the cursor: a scenario starts with it at (0, 0), where the region screen edge-scrolls
            int x = 0, y = 0; words >> x >> y;
            gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, x, y, 0);
            Frame();
        } else if (command == "camscroll") {   // camscroll DEGREES DISTANCE COUNT: the city camera scrolled COUNT times as the keys and edges scroll it (ScrollByViewportAngle, clamped to the scroll bounds), then its target
            float degrees = 0, distance = 0; int count = 1; words >> degrees >> distance >> count;
            sc4::cSC4CameraControl* camera = gAppWindow && gAppWindow->View3D() ? gAppWindow->View3D()->CameraControl() : nullptr;
            const float angle = degrees * 3.14159265f / 180.0f;
            const auto held = [camera, angle, distance] { camera->ScrollByViewportAngle(angle, distance); };
            if (camera && !MoveViewAsAPlayer([angle, distance] { native::CityRenderer()->ScrollView(angle, distance); }, held, count))
                for (int i = 0; i < count; ++i) { held(); Frame(); }
            if (camera) std::printf("camscroll: target %.0f,%.0f\n", camera->ViewTarget().x, camera->ViewTarget().z);
            if (camera && sc4::CameraControlHost()) {   // the city corners its scroll bounds are made from
                cS3DVector3 corner;
                std::printf("camscroll: corners");
                for (int i = 0; i < 4; ++i) { sc4::CameraControlHost()->GetCityCornerPosition(i, corner); std::printf(" %.0f,%.0f", corner.x, corner.z); }
                std::printf("\n");
            }
            else std::printf("camscroll: no city camera\n");
        } else if (command == "gamedelay") {   // gamedelay MS [paints]: SC4GameDelay (the modal delay window) for MS milliseconds or MS paints, then the time it took on the game's clock (the ticks the delay's timer reads) and on the wall clock
            int amount = 0;
            std::string kind;
            words >> amount >> kind;
            const auto start = std::chrono::steady_clock::now();
            const std::uint32_t startTicks = linuxapp::GameTicks();
            sc4::SC4GameDelay(amount, kind != "paints");
            const std::uint32_t gameTook = linuxapp::GameTicks() - startTicks;
            const long long took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            std::printf("gamedelay: %d %s took %u game ms, %lld ms\n", amount, kind == "paints" ? "paints" : "ms", gameTook, took);
        } else if (command == "logservice") {   // logservice [GROUP TEXT]: the log service's back ends, each with its level for GROUP (or "none"), then TEXT sent to GROUP at level 1
            std::string group, text;
            words >> group;
            std::getline(words, text);
            if (!text.empty() && text[0] == ' ') text.erase(0, 1);
            void* found = nullptr;
            cIGZFrameWork* framework = RZGetFramework();
            if (!framework || !framework->GetSystemService(nGZLog::kServiceID_cService, nGZLog::kGZIID_cIService, &found) || !found) {
                std::printf("logservice: none\n");
            } else {
                auto* log = static_cast<nGZLog::cIService*>(found);
                const std::map<std::string, int>* names = log->OutputBackEndList();
                std::printf("logservice: %zu back ends\n", names ? names->size() : std::size_t(0));
                if (names)
                    for (const auto& entry : *names) {
                        nGZLog::ILogOutputBackEndHost* backend = nullptr;
                        if (!log->GetOutputBackEnd(entry.first.c_str(), &backend) || !backend) continue;
                        std::printf("logservice: back end [%s] level %s %d, others %d\n", backend->Name(), group.empty() ? "none" : group.c_str(),
                                    backend->GetOutputLevel(group.empty() ? nullptr : group.c_str()), backend->GetOutputLevel("NoSuchGroup"));
                        backend->Release();
                    }
                if (!group.empty() && !text.empty()) log->OutputLevel(group.c_str(), 1, "%s\n", text.c_str());
                log->Release();
            }
        } else if (command == "prefsfile") {   // prefsfile: the application's preferences file and its modification time (seconds.nanoseconds), or "missing"
            cSC4App* app = native::BootApplication();
            cRZString path;
            if (app) app->GetAppPreferencesFilePath(path);
            struct stat info {};
            if (app && stat(path.ToChar(), &info) == 0)
                std::printf("prefsfile: %s mtime %lld.%09ld\n", path.ToChar(), static_cast<long long>(info.st_mtime),
#if defined(_WIN32)
                            0L);   // whole seconds on Windows
#elif defined(__APPLE__)
                            static_cast<long>(info.st_mtimespec.tv_nsec));
#else
                            static_cast<long>(info.st_mtim.tv_nsec));
#endif
            else
                std::printf("prefsfile: %s missing\n", path.ToChar());
        } else if (command == "plugincopy") {   // plugincopy FILE|- CLSID [MS]: whether class CLSID is known, then FILE copied into the user plugin folder (written, then closed; "-" copies nothing) and frames run until the class is known (MS, default 8000)
            std::string file, classText;
            int ms = 8000;
            words >> file >> classText >> ms;
            const std::uint32_t clsid = static_cast<std::uint32_t>(std::strtoul(classText.c_str(), nullptr, 16));
            auto known = [clsid] {
                void* object = nullptr;
                cIGZCOM* com = GZCOM();
                if (!com || !com->CreateInstance(clsid, 1, &object) || !object) return false;
                static_cast<cIGZUnknown*>(object)->Release();
                return true;
            };
            cSC4App* app = native::BootApplication();
            cRZString folder;
            if (app) app->GetUserPluginDirectory(folder);
            const bool before = known();
            std::string target = file == "-" ? std::string("-") : std::string(folder.ToChar()) + std::filesystem::path(file).filename().string();
            bool copied = false;
            if (file != "-") {
                std::ifstream in(file, std::ios::binary);
                std::ofstream out(target, std::ios::binary);
                copied = in && out && (out << in.rdbuf());
            }
            const double end = ScriptNowMs() + ms;
            int frames = 0;
            while (!known() && ScriptNowMs() < end) { const native::ScriptFrames free; Frame(); Nap(); ++frames; }
            std::printf("plugincopy: %s -> %s copied %d class %08x before %d after %d frames %d\n", file.c_str(), target.c_str(), int(copied), clsid,
                        int(before), int(known()), frames);
        } else if (command == "g2base") {   // g2base same NAME | time N | uses yes|no | mem (for the lab): G2Base
            G2Base(words);
        } else if (command == "g2wait") {   // g2wait mark | until MS | days N [rest] | light MS [rest]: G2Wait
            if (!G2Wait(words)) { std::printf("scenario %d: g2wait gave up\n", number); return 5; }
        } else if (command == "wait") {   // run frames until MS milliseconds of real time passed (the game's eases and timers run on time)
            int ms = 0; words >> ms;
            const double end = ScriptNowMs() + ms;
            const native::ScriptFrames free;
            while (ScriptNowMs() < end) { Frame(true); Nap(); }
        } else if (command == "simdays") {   // simdays N [FRAMES]: frames without naps until the simulator is N days further (at most FRAMES frames); the frame count and the machine's time say how the run went
            int days = 0, limit = 0; words >> days >> limit;
            if (limit <= 0) limit = days * 600 + 2000;
            const std::uint32_t start = native::NativeSimDayNumber();
            const double began = NowMs();
            int frames = 0;
            native::NativeSimCounters(nullptr);
            // A cheetah tick can pass two days (OnTick simulates until its frame budget is spent), so with 3 or fewer days
            // left the run goes on at turtle (5 s a day: one day a tick at most) and stops on the exact day; the speed and
            // cheetah factor it had are put back afterwards. Only the speed setting changes, never which days pass.
            sc4::cSC4Simulator* simulator = native::CitySimulatorObject();
            const int speed0 = simulator ? simulator->GetSimSpeed() : 0, factor0 = simulator ? simulator->GetCheetahFactor() : 1;
            bool slowed = false;
            while (native::NativeSimDayNumber() - start < static_cast<std::uint32_t>(days) && frames < limit) {
                if (!slowed && simulator && speed0 != 0 && static_cast<std::uint32_t>(days) - (native::NativeSimDayNumber() - start) <= 3) {
                    slowed = simulator->SetSimSpeed(0);   // false while an emergency blocks the change: try again next frame
                }
                const double period = simulator ? simulator->TickPeriodMs() : 0;
                const native::ScriptFrames free;
                const std::uint64_t seen = platform::CityDays();
                Frame(); ++frames;
                if (free.Open() && simulator) platform::CityWaitForDay(seen, period);   // the simulation thread runs until it passes a day, or one tick period
            }
            if (slowed) {
                simulator->SetSimSpeed(speed0);
                if (speed0 == 2) simulator->SetCheetahFactor(factor0);
            }
            const std::uint32_t passed = native::NativeSimDayNumber() - start;
            const double ms = NowMs() - began;
            std::printf("simdays: %u days in %d frames, %.0f ms (%.2f days per second)%s\n", passed, frames, ms, ms > 0 ? 1000.0 * passed / ms : 0.0,
                        slowed ? ", the last days at turtle" : "");
            native::NativeSimCounters("simdays");
            if (passed < static_cast<std::uint32_t>(days)) { std::printf("scenario %d: simdays gave up after %d frames\n", number, frames); return 5; }
            if (passed > static_cast<std::uint32_t>(days)) { std::printf("scenario %d: simdays passed %u days, %d asked\n", number, passed, days); return 6; }
        } else if (command == "modelloader") {   // modelloader [wait [FRAMES]]: the background model loader's state; wait: frames until nothing is left to load
            std::string what; int limit = 6000; words >> what >> limit;
            native::NativeModelLoaderResume();   // a control's held loader (SC4_SAVECOVER=off) goes on
            if (what == "wait") {
                int frames = 0;
                const double began = NowMs();
                const auto idle = [] {   // the loader's lists are the city's
                    const platform::CityExclusive city("script");
                    return native::NativeModelLoaderIdle();
                };
                {
                    const native::ScriptFrames free;   // without the city it asks every 16th frame only
                    for (; frames < limit && ((!platform::OwnsCityLock() && frames % 16 != 0) || !idle()); ++frames) { Frame(true); Nap(); }
                }
                std::printf("modelloader: idle after %d frames, %.0f ms\n", frames, NowMs() - began);
            }
            native::NativeModelLoaderReport();
        } else if (command == "motionlog") {   // motionlog N [THINGS]: from now on, the packets the drawing takes and N pictures with their automata;
            // motionlog write FILE: all of it, for motioncheck.py and render_movingplaces_test.cpp, and the end
            std::string what, file; words >> what >> file;
            if (what == "write") {
                const bool good = sc4::motionLog.Write(file);
                std::printf("motionlog: %s %s, %zu packets, %zu pictures, %zu things%s\n", good ? "wrote" : "CANNOT WRITE", file.c_str(), sc4::motionLog.Packets(),
                            sc4::motionLog.Pictures(), sc4::motionLog.Things(), sc4::motionLog.Full() ? ", it ran full" : "");
                sc4::motionLog.Stop();
                if (!good) return 4;
            } else {
                const long pictures = std::clamp(std::strtol(what.c_str(), nullptr, 10), 1l, 20000l), things = std::strtol(file.c_str(), nullptr, 10);
                sc4::motionLog.Start(static_cast<std::size_t>(pictures), static_cast<std::size_t>(things > 0 ? things : pictures * 2000));
            }
        } else if (command == "clickcars") {   // clickcars N: N times, some pictures apart, one of the automata on their way in the middle of the view, where
            // it is drawn: does the city find it there as for a shift-click (the press goes the same way), and would it by its newest place alone?
            int n = 0, clicked = 0; words >> n;
            struct Found { std::atomic<int> asked = 0, hit = 0, newest = 0; };
            const auto found = std::make_shared<Found>();
            sc4::cSC43DRender* render = native::CityRenderer();
            const native::ScriptFrames free;
            for (int i = 0; i < 100 * n && render && render->Movers() && (clicked < n || found->asked < 2 * clicked); ++i) {
                Frame(true); Nap();
                if (i % 7 != 0 || clicked == n || platform::OwnsCityLock()) continue;
                const scene::MoverDrawing& drawing = render->Movers()->drawing;
                const scene::MoverPicture& in = drawing.link.Current().body;
                for (std::size_t k = 0; k < in.moving.size(); ++k) {
                    const scene::Moving& m = in.moving[(k + static_cast<std::size_t>(i) * 997) % in.moving.size()];
                    if (m.row == 0 || !drawing.places.OnItsWay(m.row - 1)) continue;
                    const scene::MovingShift* const shift = drawing.ShiftOf(m);
                    const cS3DBoundingBox box = shift ? scene::Shifted(m.box, *shift) : m.box;
                    float at[3] = {(box.min[0] + box.max[0]) / 2, (box.min[1] + box.max[1]) / 2, (box.min[2] + box.max[2]) / 2};
                    render->GetViewUtilities()->ProjectPointToViewportCoordinates2D(at);
                    const int x = static_cast<int>(at[0]), y = static_cast<int>(at[1]);
                    if (x < gW / 4 || x > gW * 3 / 4 || y < gH / 4 || y > gH * 3 / 4) continue;
                    platform::ToolEvent press{.kind = platform::ToolEventKind::Call, .x = x, .y = y};
                    sc4::View3DWinHost()->ViewPlace(press);
                    const auto pick = [=, number = in.places[m.row - 1].number, view = press.view, viewX = press.viewX, viewY = press.viewY](std::atomic<int>& hits) {
                        platform::ToolEvent now;
                        sc4::View3DWinHost()->ViewPlace(now);
                        const auto on = platform::ToolEvent{.x = x, .y = y, .view = view, .viewX = viewX, .viewY = viewY}.On(now);
                        hits += on && native::PickedAutomaton(on->first, on->second) == number, ++found->asked;
                    };
                    press.call = [=] { pick(found->hit); };
                    sc4::View3DWinHost()->DrawnNear(press);
                    platform::ToolEventQueue().Push(press);
                    platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = [=] { pick(found->newest); }});
                    ++clicked;
                    break;
                }
            }
            std::printf("clickcars: %d clicked, %d found where they are drawn, %d by the newest place alone; %d answers\n", clicked, found->hit.load(), found->newest.load(), found->asked.load());
        } else if (command == "simprofile") {   // simprofile [reset]: the simulator's per-agent times since the last reset (SC4_SIMPROFILE=1)
            std::string what; words >> what;
            if (what == "reset") platform::SimProfileReset(native::NativeSimDayNumber());
            else platform::SimProfilePrint(stdout, native::NativeSimDayNumber());
            native::NativeSimCounters(what == "reset" ? nullptr : "simprofile");
            std::fflush(stdout);
        } else if (command == "wait-days") {   // run frames until the simulator is DAYS days further (or LIMIT ms passed): a wait in game time
            int days = 0, limit = 120000; words >> days >> limit;
            const std::uint32_t start = native::NativeSimDayNumber();
            const double began = ScriptNowMs(), end = began + limit;
            native::NativeSimCounters(nullptr);
            {
                const native::ScriptFrames free;   // between two pictures the day is that of the last tick's end
                const auto day = [] { return !platform::OwnsCityLock() ? native::g_shownCity.Now().dateNumber : native::NativeSimDayNumber(); };
                while (day() - start < static_cast<std::uint32_t>(days) && ScriptNowMs() < end) { Frame(true); Nap(); }
            }
            native::NativeSimCounters("wait-days");
            const std::uint32_t passed = native::NativeSimDayNumber() - start;
            std::printf("scenario %d: %u days in %.0f ms\n", number, passed, ScriptNowMs() - began);
            if (passed < static_cast<std::uint32_t>(days)) {
                // why the days did not pass: the simulator's three pause counts (the player's, the hidden one of dialogs, the emergency one)
                if (sc4::cSC4Simulator* simulator = native::CitySimulatorObject())
                    std::printf("scenario %d: wait-days gave up (simulator paused %d, hidden pause %d, emergency pause %d)\n", number,
                                simulator->IsPaused() ? 1 : 0, simulator->IsHiddenPaused() ? 1 : 0, simulator->IsEmergencyPaused() ? 1 : 0);
                else
                    std::printf("scenario %d: wait-days gave up (no simulator)\n", number);
                return 5;
            }
        } else if (command == "wait-region" || command == "wait-city") {
            int limit = 3000; words >> limit;
            const bool region = command == "wait-region";
            int i = 0;
            {
                const native::ScriptFrames free;
                for (; i < limit && !(region ? OnRegionScreen() : (gAppWindow && gAppWindow->View3D() != nullptr)); ++i) { Frame(); Nap(); }
            }
            if (i >= limit) { std::printf("scenario %d: %s gave up after %d frames\n", number, command.c_str(), limit); return 5; }
            std::printf("scenario %d: reached after %d frames\n", number, i);
            if (!region) WaitForViewModels();   // the city's first load of models reaches the edge of the view
        } else if (command == "click") {
            int x = 0, y = 0; words >> x >> y;
            DoubleClick(x, y);
        } else if (command == "input") {
            std::string tokens; words >> tokens;
            RunInputScript(tokens);
        } else if (command == "uicheck") {   // uicheck [LABEL]: every visible window that leaves the screen (hidden ones and their children skipped)
            std::string label; words >> label;
            UiCheck check{label};
            if (cIGZWin* main = gMgr ? gMgr->GetMainWindow() : nullptr) {
                check.screen = main->GetAreaAbsolute();
                main->EnumChildren(nSC4UI::kChildEnumIID, &UiCheck::Visit, &check);
            }
            std::printf("uicheck %s: %d visible windows, %d outside the %dx%d game\n", label.c_str(), check.checked, check.outside, gW, gH);
            std::fflush(stdout);
        } else if (command == "displaymode") {   // displaymode windowed|borderless: the Graphic Options' display switch (ApplyDisplayMode)
            std::string which; words >> which;
            const native::DisplayMode mode = which == "borderless" ? native::DisplayMode::Borderless : native::DisplayMode::Windowed;
            const bool switched = ApplyDisplayMode(mode, native::FullscreenSize{});
            const native::ScriptFrames free;
            PlayedFrames(30);   // the window manager's answer arrives
            int ww = 0, wh = 0, wx = 0, wy = 0;
            SDL_GetWindowSize(gWindow, &ww, &wh);
            SDL_GetWindowPosition(gWindow, &wx, &wy);
            const Placement p = FramePlacement();
            std::printf("displaymode: %s %s, window %dx%d at %d,%d, game %dx%d, frame at %.0f,%.0f size %.0fx%.0f\n", which.c_str(),
                        switched ? "switched" : "FAILED", ww, wh, wx, wy, gW, gH, p.x, p.y, p.w, p.h);
            std::fflush(stdout);
        } else if (command == "indrag") {
            std::getline(words, gInDrag);
        } else if (command == "shot") {
            std::string target; words >> target;
            if (sc4::cSC43DRender* render = native::CityRenderer(); render && render->RedrawSwept()) Frame();   // the view drawn at once, as ever
            WritePng(target);
            if (std::getenv("SC4_BUFDUMP")) {   // debugging: every detailed window buffer's pixels next to the shot
                for (native::Buffer* b : native::Buffer::All()) {
                    if (!b->Detailed()) continue;
                    cGZBuffer* px = b->Pixels();
                    char name[512];
                    std::snprintf(name, sizeof name, "%s.buf_%p_%ux%u.argb", target.c_str(), static_cast<void*>(b), px->Width(), px->Height());
                    if (FILE* f = std::fopen(name, "wb")) {
                        auto* bits = static_cast<std::uint8_t*>(px->GetColorSurfaceBits());
                        for (std::uint32_t y = 0; y < px->Height(); ++y) std::fwrite(bits + std::size_t(y) * px->GetColorSurfaceStride(), 4, px->Width(), f);
                        std::fclose(f);
                    }
                }
            }
        } else if (command == "expect-region") {
            if (!OnRegionScreen()) { std::printf("scenario %d: expected the region screen\n", number); return 5; }
        } else if (command == "expect-city") {
            if (!(gAppWindow && gAppWindow->View3D())) { std::printf("scenario %d: expected a city view\n", number); return 5; }
        } else if (command == "tapin") {   // tapin PARENT CHILD: when window PARENT is open on screen, a click on its child CHILD (hex ids)
            std::string parentHex, childHex;
            words >> parentHex >> childHex;
            const std::uint32_t parentId = std::uint32_t(std::strtoul(parentHex.c_str(), nullptr, 16));
            const std::uint32_t childId = std::uint32_t(std::strtoul(childHex.c_str(), nullptr, 16));
            cIGZWin* parent = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(parentId);
            bool open = parent && parent->IsVisible();
            for (cIGZWin* p = parent ? parent->GetParentWin() : nullptr; p && open; p = p->GetParentWin()) open = p->IsVisible();
            cIGZWin* w = open ? parent->GetChildWindowFromIDRecursive(childId) : nullptr;
            if (!w) { std::printf("tapin %08x %08x: %s\n", parentId, childId, open ? "no such child" : "not open"); continue; }
            cRZRect a = w->GetArea();
            int x = a.left, y = a.top;
            for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin()) { const cRZRect pa = p->GetArea(); x += pa.left; y += pa.top; }
            const int cx = x + (a.right - a.left) / 2, cy = y + (a.bottom - a.top) / 2;
            const float fx = GameToWindowX(float(cx)), fy = GameToWindowY(float(cy));
            SdlClick(fx, fy);
            std::printf("tapin %08x %08x: clicked %d,%d\n", parentId, childId, cx, cy);
        } else if (command == "where" || command == "tapid" || command == "tapvia") {
            // where HEXID: the screen rectangle of the first window with that id (finding a button to tap);
            // tapid HEXID: the same, then a single click at its center.
            // tapvia X Y HEXID: when that window is not shown (a parent hidden), first a click at game point X,Y (the button
            // that opens its panel, as a player does), then tapid.
            int viaX = 0, viaY = 0;
            if (command == "tapvia") words >> viaX >> viaY;
            std::string hex;
            words >> hex;
            const std::uint32_t id = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            int atX = 50, atY = 50;   // tapid HEXID [PX PY]: the click point in percent of the window (default its center)
            if (command == "tapid") { if (!(words >> atX >> atY)) { atX = 50; atY = 50; } }
            if (command == "tapvia") {
                cIGZWin* target = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(id);
                bool shown = target && target->IsVisible();
                for (cIGZWin* p = target ? target->GetParentWin() : nullptr; p && shown; p = p->GetParentWin()) shown = p->IsVisible();
                if (!shown) {
                    const float x = GameToWindowX(float(viaX)), y = GameToWindowY(float(viaY));
                    SdlClick(x, y);
                    PlayedFrames(5);
                    std::printf("tapvia %08x: not shown, clicked %d,%d first\n", id, viaX, viaY);
                }
                command = "tapid";
            }
            cIGZWin* w = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(id);
            if (cIGZWin* shownOne = FindShownWindow(gMgr->GetMainWindow(), id)) w = shownOne;   // prefer the one on screen
            if (w) {
                cRZRect a = w->GetArea();
                int x = a.left, y = a.top;
                for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin()) { const cRZRect pa = p->GetArea(); x += pa.left; y += pa.top; }
                const int cx = x + (a.right - a.left) * atX / 100, cy = y + (a.bottom - a.top) * atY / 100;
                bool shown = w->IsVisible();   // shown on screen: the window and every parent visible
                for (cIGZWin* p = w->GetParentWin(); p && shown; p = p->GetParentWin()) shown = p->IsVisible();
                std::printf("%s %08x: %d,%d %dx%d visible=%d shown=%d enabled=%d center %d,%d\n", command.c_str(), id, x, y, a.right - a.left,
                            a.bottom - a.top, w->IsVisible(), shown ? 1 : 0, w->IsEnabled() ? 1 : 0, cx, cy);
                if (!shown)   // which parent hides it (id and visibility, innermost first)
                    for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin())
                        std::printf("  parent %08x visible=%d\n", p->GetID(), p->IsVisible() ? 1 : 0);
                if (command == "tapid") {   // a real SDL click (as sdlclick) at the center, in window points
                    const float x = GameToWindowX(float(cx)), y = GameToWindowY(float(cy));
                    SdlClick(x, y);
                }
            } else {
                std::printf("%s %08x: not found\n", command.c_str(), id);
            }
        } else if (command == "adlink") {   // adlink ADVISORID CODE: follow an advice link to CODE for that advisor
            int advisor = 0;
            words >> advisor;
            std::string code;
            std::getline(words, code);
            native::NativeAdviceLinkProbe(advisor, code.c_str() + (code.empty() ? 0 : 1));
        } else if (command == "cursors") {   // the game cursors loaded into the cursor platform and the one in force
            std::printf("cursors: %zu loaded, current %s\n", gCursorPlatform.NamedCount(),
                        gCursorPlatform.Current().empty() ? "(none)" : gCursorPlatform.Current().c_str());
        } else if (command == "advwin") {   // the advisor window's state
            native::NativeAdvisorWindowReport();
        } else if (command == "command") {   // command HEXID: a framework command run as a shortcut runs it (menus without keys)
            std::string hex;
            words >> hex;
            const std::uint32_t id = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            std::printf("command %08x -> status %u\n", id, native::ExecuteGameCommand(id));
        } else if (command == "pose") {   // pose N: a marker the driver splits a batched run's log at
            std::string rest;
            std::getline(words, rest);
            std::printf("pose%s\n", rest.c_str());
        } else if (command == "basecheck") {
            const SweepState now = SweepStateOf(gMgr->GetMainWindow(), nullptr);
            if (!gSweepBaseSet) { gSweepBase = now; gSweepBaseSet = true; std::printf("basecheck: recorded\n"); continue; }
            std::string left = SweepDiff(gSweepBase, now, false);
            for (int tries = 0; tries < 2 && !left.empty(); ++tries) {   // Escape, as a player backs out of a tool or menu
                for (const SDL_EventType type : {SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP}) {
                    SDL_Event k{};
                    k.type = type; k.key.windowID = SDL_GetWindowID(gWindow); k.key.key = SDLK_ESCAPE; k.key.down = type == SDL_EVENT_KEY_DOWN;
                    SDL_PushEvent(&k); PlayedFrame();
                }
                PlayedFrames(5);
                left = SweepDiff(gSweepBase, SweepStateOf(gMgr->GetMainWindow(), nullptr), false);
            }
            if (!left.empty()) {   // a tool Escape did not end (the focus outside the city view): the view's escape command drops the tools
                if (sc4::cSC4View3DWin* view = native::CityView3DWin()) {
                    const platform::CityExclusive onCity("script");
                    view->ProcessViewCommand(0x6a935cf1u, false);
                }
                PlayedFrames(5);
                left = SweepDiff(gSweepBase, SweepStateOf(gMgr->GetMainWindow(), nullptr), false);
            }
            if (left.empty()) std::printf("basecheck: clean\n");
            else { gSweepDirty = true; std::printf("basecheck: dirty (differs:%s)\n", left.c_str()); }
        } else if (command == "unwind") {   // unwind ID,ID...: the pose's path clicked again in reverse (its panels and menus close)
            std::string pathText, id;
            words >> pathText;
            std::vector<std::uint32_t> path;
            for (std::stringstream list(pathText); std::getline(list, id, ',');)
                if (!id.empty() && id != "-") path.push_back(std::uint32_t(std::strtoul(id.c_str(), nullptr, 16)));
            for (auto it = path.rbegin(); it != path.rend() && !gSweepDirty; ++it)
                if (cIGZWin* w = FindShownWindow(gMgr->GetMainWindow(), *it)) {
                    SweepPushClick(w);
                    PlayedFrames(10);
                }
        } else if (command == "modalsweep") {
            // modalsweep FROM ROOTHEX PREPATH|- OPENERHEX: the dialog OPENER runs is swept from its modal pump (ModalSweepStep).
            // A press that ends the dialog, or a state the dialog cannot get back, opens it again (built fresh from its
            // script) for the next control, while the state outside the dialog is the one it opened from.
            std::string rootText, pathText, openerText;
            int from = 0;
            words >> from >> rootText >> pathText >> openerText;
            const std::uint32_t root = std::uint32_t(std::strtoul(rootText.c_str(), nullptr, 16));
            const std::uint32_t openerId = std::uint32_t(std::strtoul(openerText.c_str(), nullptr, 16));
            if (gSweepDirty) { std::printf("presssweep %08x: skipped (dirty)\n", root); continue; }
            ModalSweep& m = gModalSweep;
            m.prepath.clear();
            for (std::stringstream list(pathText); std::getline(list, rootText, ',');)
                if (!rootText.empty() && rootText != "-") m.prepath.push_back(std::uint32_t(std::strtoul(rootText.c_str(), nullptr, 16)));
            const SweepState outside = SweepStateOf(gMgr->GetMainWindow(), nullptr);
            for (int round = 0; round < 400; ++round) {
                cIGZWin* opener = FindShownWindow(gMgr->GetMainWindow(), openerId);
                if (!opener) { std::printf("presssweep %08x: not shown (opener %08x)\n", root, openerId); break; }
                m.root = root;
                m.from = from;
                m.phase = ModalSweep::Armed;
                m.pressed = 0;
                m.stopped = -1;
                m.done = m.unreached = false;
                std::printf("modalsweep: from %d under %08x, opener %08x\n", from, root, openerId);
                SweepPushClick(opener);
                for (int i = 0; i < 20 && m.phase != ModalSweep::Over; ++i) PlayedFrame();   // the dialog's loop runs inside
                ModalSweepAfterCommand();   // a press that ended the dialog
                if (m.phase == ModalSweep::Armed) { std::printf("presssweep %08x: not shown (no dialog)\n", root); m.phase = ModalSweep::Over; break; }
                for (int i = 0; i < 200 && gMgr->ModalWindow(); ++i) PlayedFrame();
                if (m.done) { std::printf("presssweep %08x: done\n", root); break; }
                if (m.unreached || m.stopped < 0) break;
                const std::string left = SweepDiff(outside, SweepStateOf(gMgr->GetMainWindow(), nullptr), false);
                if (!left.empty()) { std::printf("presssweep: stopped at %d (differs:%s)\n", m.stopped, left.c_str()); break; }
                from = m.stopped + 1;
                if (from >= int(m.buttons.size())) { std::printf("presssweep %08x: done\n", root); break; }
            }
        } else if (command == "holdpause") {   // holdpause: the simulation and clock held for the rest of the run (as a dialog holds them), then the queued popups shown
            {
                const platform::CityExclusive onCity("script");
                sc4::SC4GamePause(true, false, false, true, true);
            }
            for (int quiet = 0, total = 0, seen = gMgr->modalCount; quiet < 600 && total < 6000; ++total) {
                PlayedFrame();
                if (gMgr->modalCount != seen) { seen = gMgr->modalCount; quiet = 0; } else ++quiet;
            }
            std::printf("holdpause: held, %d dialogs so far\n", gMgr->modalCount);
        } else if (command == "presssweep") {
            // presssweep ROOTHEX [FROM] [SKIP,SKIP...]: phase 6n's press sweep. Every button shown and enabled under the window
            // ROOTHEX (0 = the main window) is clicked once through SDL at its center, in tree order from index FROM, and what
            // changed is printed: dialogs run (each is cancelled after its frames, as every scripted dialog), windows shown /
            // hidden, button toggle states, control values (slider, list, option, text), the city tool. After each press Escape is
            // sent; when the state is not back to the starting one the same button is clicked again (a panel toggle closes), then a
            // dialog's Close, the radio button that was on, a button the press revealed, the same button up to three more times
            // (rotate); when it still differs the sweep stops ("presssweep: stopped at K"): a later run resumes from K + 1. SKIP =
            // hex IDs not pressed (quit, obliterate).
            std::string rootText, skipText;
            int from = 0;
            words >> rootText >> from >> skipText;
            const std::uint32_t rootId = std::uint32_t(std::strtoul(rootText.c_str(), nullptr, 16));
            std::set<std::uint32_t> skip;
            for (std::stringstream list(skipText); std::getline(list, rootText, ',');)
                if (!rootText.empty()) skip.insert(std::uint32_t(std::strtoul(rootText.c_str(), nullptr, 16)));
            if (gSweepDirty) { std::printf("presssweep %08x: skipped (dirty)\n", rootId); continue; }
            cIGZWin* root = rootId ? FindShownWindow(gMgr->GetMainWindow(), rootId) : gMgr->GetMainWindow();
            if (!root) { std::printf("presssweep %08x: not shown\n", rootId); continue; }
            auto state = [&](std::vector<std::uint32_t>* buttons) { return SweepStateOf(root, buttons); };
            auto diff = [](const SweepState& a, const SweepState& b, bool dialogs = true) { return SweepDiff(a, b, dialogs); };
            auto click = [&](cIGZWin* w) {
                cRZRect a = w->GetArea();
                int x = a.left, y = a.top;
                for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin()) { const cRZRect pa = p->GetArea(); x += pa.left; y += pa.top; }
                const float px = GameToWindowX(float(x + (a.right - a.left) / 2));
                const float py = GameToWindowY(float(y + (a.bottom - a.top) / 2));
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = px; e.motion.y = py;
                SDL_PushEvent(&e); PlayedFrame();
                for (const SDL_EventType type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
                    SDL_Event b{};
                    b.type = type; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
                    b.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.clicks = 1; b.button.x = px; b.button.y = py;
                    SDL_PushEvent(&b); PlayedFrame();
                }
            };
            auto escape = [&]() {
                for (const SDL_EventType type : {SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP}) {
                    SDL_Event k{};
                    k.type = type; k.key.windowID = SDL_GetWindowID(gWindow); k.key.key = SDLK_ESCAPE;
                    k.key.down = type == SDL_EVENT_KEY_DOWN;
                    SDL_PushEvent(&k); PlayedFrame();
                }
            };
            // the simulation and the clock are held as a dialog holds them (a hidden pause the speed buttons do not lift), so
            // what changes is the press's doing and not an advisor popup or a news item of the running city
            {
                const platform::CityExclusive onCity("script");
                sc4::SC4GamePause(true, false, false, true, true);
            }
            // the popups the city queued before the pause are shown (and cancelled) first: 600 quiet frames in a row
            for (int quiet = 0, total = 0, seen = gMgr->modalCount; quiet < 600 && total < 6000; ++total) {
                PlayedFrame();
                if (gMgr->modalCount != seen) { seen = gMgr->modalCount; quiet = 0; } else ++quiet;
            }
            // advisor popups (0x4a9db60c) the scripted cancel left on screen are closed with their Close button
            for (int i = 0; i < 8; ++i) {
                cIGZWin* popup = FindShownWindow(gMgr->GetMainWindow(), 0x4a9db60cu);
                cIGZWin* close = popup ? FindCloseButton(popup) : nullptr;
                if (!close) break;
                click(close);
                PlayedFrames(10);
                std::printf("presssweep: closed an advisor popup\n");
            }
            std::vector<std::uint32_t> buttons;
            const SweepState start = state(&buttons);
            std::printf("presssweep %08x: %zu buttons, from %d\n", rootId, buttons.size(), from);
            int stoppedAt = -1;
            for (int k = from; k < int(buttons.size()); ++k) {
                const std::uint32_t id = buttons[std::size_t(k)];
                cIGZWin* w = FindShownWindow(gMgr->GetMainWindow(), id);
                if (skip.count(id)) { std::printf("press %d %08x: skipped\n", k, id); continue; }
                if (!w || !w->IsEnabled()) {
                    cIGZWin* any = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(id);
                    std::printf("press %d %08x: not shown (found %d, enabled %d, by id %p visible %d)\n", k, id, w ? 1 : 0,
                                w && w->IsEnabled() ? 1 : 0, static_cast<void*>(any), any && any->IsVisible() ? 1 : 0);
                    continue;
                }
                const SweepState before = state(nullptr);
                const std::string caption = w->GetCaption().ToChar();   // a Close button destroys its own dialog
                click(w);
                PlayedFrames(10);
                const SweepState after = state(nullptr);
                const std::string changed = diff(before, after);
                std::printf("press %d %08x \"%s\":%s\n", k, id, caption.c_str(), changed.empty() ? " nothing" : changed.c_str());
                if (changed.empty()) continue;
                escape();
                PlayedFrames(5);
                std::string left = diff(start, state(nullptr), false);   // the dialog count only grows
                if (!left.empty()) {   // a panel or menu toggle: the same button again
                    std::printf("  after escape:%s\n", left.c_str());
                    if (cIGZWin* again = FindShownWindow(gMgr->GetMainWindow(), id)) { click(again); PlayedFrames(10); }
                    left = diff(start, state(nullptr), false);
                    std::printf("  after a second click:%s\n", left.empty() ? " restored" : left.c_str());
                    if (!left.empty()) {   // a tool button: the second click put the button back and started the tool again
                        escape();
                        PlayedFrames(5);
                        left = diff(start, state(nullptr), false);
                        std::printf("  after a second escape:%s\n", left.empty() ? " restored" : left.c_str());
                    }
                }
                if (!left.empty()) {   // a window left shown (a dialog the scripted cancel ended): its Close / Cancel / OK button
                    const SweepState now = state(nullptr);
                    for (std::uint32_t extra : now.windows) {
                        if (start.windows.count(extra)) continue;
                        cIGZWin* window = FindShownWindow(gMgr->GetMainWindow(), extra);
                        if (!window) continue;
                        if (cIGZWin* close = FindCloseButton(window)) {
                            std::printf("  closing %08x with %08x \"%s\"\n", extra, close->GetID(), close->GetCaption().ToChar());
                            click(close);
                            PlayedFrames(10);
                            break;
                        }
                    }
                    left = diff(start, state(nullptr), false);
                    if (left.empty()) std::printf("  after closing: restored\n");
                }
                if (!left.empty()) {   // a radio group: the button that was on at the start, clicked again
                    const SweepState now = state(nullptr);
                    for (const auto& [other, on] : start.toggles) {
                        auto it = now.toggles.find(other);
                        if (!on || it == now.toggles.end() || it->second) continue;
                        if (cIGZWin* was = FindShownWindow(gMgr->GetMainWindow(), other)) { click(was); PlayedFrames(10); }
                    }
                    left = diff(start, state(nullptr), false);
                    std::printf("  after the radio button that was on:%s\n", left.empty() ? " restored" : left.c_str());
                }
                if (!left.empty()) {   // a button the press revealed (the interface's show button after hide-UI): clicked
                    const SweepState now = state(nullptr);
                    for (std::uint32_t extra : now.windows) {
                        if (start.windows.count(extra)) continue;
                        cIGZWin* revealed = FindShownWindow(gMgr->GetMainWindow(), extra);
                        if (!revealed) continue;
                        std::vector<std::uint32_t> inside;   // the window itself when it is a button, else its first button
                        SweepStateOf(revealed, &inside);
                        cIGZWin* shownButton = inside.empty() ? nullptr : FindShownWindow(revealed, inside.front());
                        if (!shownButton) continue;
                        std::printf("  clicking the shown button %08x in %08x\n", inside.front(), extra);
                        click(shownButton);
                        PlayedFrames(10);
                        break;
                    }
                    left = diff(start, state(nullptr), false);
                    std::printf("  after the shown button:%s\n", left.empty() ? " restored" : left.c_str());
                }
                for (int turn = 0; turn < 3 && !left.empty(); ++turn) {   // a cycling button (rotate): the same button until back
                    cIGZWin* again = FindShownWindow(gMgr->GetMainWindow(), id);
                    if (!again) break;
                    click(again);
                    PlayedFrames(10);
                    left = diff(start, state(nullptr), false);
                    std::printf("  after cycling %d:%s\n", turn + 1, left.empty() ? " restored" : left.c_str());
                }
                if (!left.empty()) { std::printf("presssweep: stopped at %d (differs:%s)\n", k, left.c_str()); stoppedAt = k; break; }
            }
            if (stoppedAt < 0) std::printf("presssweep %08x: done\n", rootId);
            const platform::CityExclusive onCity("script");
            sc4::SC4GamePause(false, false, false, true, true);
        } else if (command == "mysimpanel") {   // mysimpanel: the MySim panel opened as its toolbar toggle does it (toggle 0x4988bc6a on, then DoPanelCommandGUI(0x6a935ca8))
            sc4::cSC4View3DWin* view = native::CityView3DWin();
            cIGZWin* panel = view ? view->PanelWindow() : nullptr;
            const bool toggled = panel && nsGZWinUtils::SetButtonToggleState(panel, 0x4988bc6au, true);
            if (view) view->DoPanelCommandGUI(0x6a935ca8u);
            std::printf("mysimpanel: %s (toggle %s)\n", view ? "panel 2 command sent" : "no city view", toggled ? "on" : "not found");
        } else if (command == "viewcmd") {   // viewcmd HEXID [P0]: the city view's command switch, as its toolbar buttons reach it (P0 = its first flag)
            std::string hex;
            int flag = 0;
            words >> hex >> flag;
            const std::uint32_t id = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            sc4::cSC4View3DWin* view = native::CityView3DWin();
            std::printf("viewcmd %08x -> %s\n", id, view ? (view->ProcessViewCommand(id, flag != 0) ? "handled" : "not handled") : "no city view");
        } else if (command == "neighbors") {   // neighbors [propose]: the city's deals and regional commodity record (propose: list what ProposeDeals offers, not added)
            std::string what; words >> what;
            native::NativeNeighborsReport(what == "propose");
        } else if (command == "disasterat") {   // disasterat HEXMANAGER X Z: the disaster manager's AttemptDisasterStart at a cell (what a tool click asks)
            std::string hex;
            int dx = 0, dz = 0;
            words >> hex >> dx >> dz;
            const std::uint32_t manager = std::uint32_t(std::strtoul(hex.c_str(), nullptr, 16));
            std::printf("disasterat %08x %d,%d -> %s\n", manager, dx, dz, native::NativeAttemptDisasterStart(manager, dx, dz) ? "started" : "refused");
        } else if (command == "budget") {   // budget: the budget groups, departments and line items (read only)
            native::NativeBudgetReport();
        } else if (command == "hover") {   // hover X Y: the current query tool's own OnMouseMove at a logical view point, then its tip message (read only, no input event)
            int hx = 0, hy = 0;
            words >> hx >> hy;
            sc4::cSC4View3DWin* view = native::CityView3DWin();
            auto* query = view ? dynamic_cast<sc4::cSC4ViewInputControlQuery*>(view->GetCurrentViewInputControl()) : nullptr;
            if (!query) {
                std::printf("hover %d,%d: no query tool\n", hx, hy);
            } else {
                query->OnMouseMove(hx, hy, 0);
                cRZMessage2Standard tick;
                tick.SetType(0x0a456d95);
                query->DoMessage(&tick);
                sc4::cISC4WinCalloutBox* box = query->CalloutBox();
                const bool shown = box && box->AsIGZWin() && box->AsIGZWin()->IsVisible();
                std::string title = box ? box->GetTitle().ToChar() : "", text = box ? box->GetText().ToChar() : "";
                for (char& c : text) if (c == '\n') c = '|';
                std::string cursor;
                for (const auto& entry : view->CursorTextEntries())
                    if (entry.key == 0x2a456cb1) { cursor = std::string(entry.line1.ToChar()) + " / " + entry.line2.ToChar(); }
                for (char& c : cursor) if (c == '\n') c = '|';
                std::printf("hover %d,%d: callout %s image %s title \"%s\" text \"%s\" cursor \"%s\"\n", hx, hy, shown ? "shown" : "hidden",
                            box && box->GetBackgroundImage() ? "yes" : "no", shown ? title.c_str() : "", shown ? text.c_str() : "", cursor.c_str());
            }
        } else if (command == "hovered") {   // hovered: the cell of the occupant the query tool holds after `hover` (read only)
            sc4::cSC4View3DWin* view = native::CityView3DWin();
            auto* query = view ? dynamic_cast<sc4::cSC4ViewInputControlQuery*>(view->GetCurrentViewInputControl()) : nullptr;
            float at[3] = {};
            if (auto* occupant = query ? query->HoveredOccupant() : nullptr) {
                occupant->GetPosition(at);
                std::printf("hovered: cell %d,%d\n", static_cast<int>(at[0] / 16.0f), static_cast<int>(at[2] / 16.0f));
            } else {
                std::printf("hovered: nothing\n");
            }
        } else if (command == "keydown" || command == "keyup") {
            // keydown NAME / keyup NAME: only the press (or only the release) of one key as an SDL event through the player's key
            // path, so a key stays held over the next commands (Left_Shift, Left_Ctrl, Left_Alt held over an sdlclick)
            std::string name; words >> name;
            for (char& c : name) if (c == '_') c = ' ';
            const SDL_Keycode keycode = SDL_GetKeyFromName(name.c_str());
            SDL_Event k{};
            k.type = command == "keydown" ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            k.key.windowID = SDL_GetWindowID(gWindow); k.key.key = keycode; k.key.down = command == "keydown";
            // SDL updates its modifier state before it sends a modifier key's own event: the press carries the key's bit, the
            // release has it cleared (the state is kept for the following kit keys)
            SDL_Keymod own = SDL_KMOD_NONE;
            switch (keycode) {
                case SDLK_LSHIFT: own = SDL_KMOD_LSHIFT; break; case SDLK_RSHIFT: own = SDL_KMOD_RSHIFT; break;
                case SDLK_LCTRL: own = SDL_KMOD_LCTRL; break; case SDLK_RCTRL: own = SDL_KMOD_RCTRL; break;
                case SDLK_LALT: own = SDL_KMOD_LALT; break; case SDLK_RALT: own = SDL_KMOD_RALT; break;
                default: break;
            }
            SDL_Keymod state = SDL_GetModState();
            state = k.key.down ? SDL_Keymod(state | own) : SDL_Keymod(state & ~own);
            SDL_SetModState(state);
            k.key.mod = state;
            PlayInput([&k] { SDL_PushEvent(&k); PlayedFrame(); });
            std::printf("%s %s: keycode %08x\n", command.c_str(), name.c_str(), unsigned(keycode));
        } else if (command == "key") {
            // key [ctrl+][shift+][alt+]NAME [FRAMES]: a key press and release as SDL events through the player's key path
            // (NAME as SDL names keys: X, Left, F1, Escape, /, Keypad 8 ...; "Keypad 8" is written Keypad_8), the key held
            // down for FRAMES frames (default 1). A trailing `repeat` sends the auto-repeat key-downs a held key gets from the
            // desktop (SDL's repeat flag): after 15 frames, one every 2 frames.
            std::string spec; words >> spec;
            int hold = 1; words >> hold;
            std::string extra; words >> extra;
            const bool autoRepeat = extra == "repeat";
            SDL_Keymod mod = SDL_KMOD_NONE;
            for (std::size_t plus; (plus = spec.find('+')) != std::string::npos && plus + 1 < spec.size();) {
                const std::string word = spec.substr(0, plus);
                if (word == "ctrl") mod |= SDL_KMOD_LCTRL;
                else if (word == "shift") mod |= SDL_KMOD_LSHIFT;
                else if (word == "alt") mod |= SDL_KMOD_LALT;
                else break;
                spec.erase(0, plus + 1);
            }
            for (char& c : spec) if (c == '_') c = ' ';
            const SDL_Keycode keycode = SDL_GetKeyFromName(spec.c_str());
            std::printf("key %s (mod %04x): keycode %08x\n", spec.c_str(), unsigned(mod), unsigned(keycode));
            PlayInput([&] {
                for (const SDL_EventType type : {SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP}) {
                    SDL_Event k{};
                    k.type = type; k.key.windowID = SDL_GetWindowID(gWindow); k.key.key = keycode; k.key.mod = mod;
                    k.key.down = type == SDL_EVENT_KEY_DOWN;
                    SDL_PushEvent(&k); PlayedFrame();
                    for (int i = 1; k.key.down && i < hold; ++i) {
                        if (autoRepeat && i >= 15 && i % 2 == 1) {
                            SDL_Event r = k;
                            r.key.repeat = true;
                            r.common.timestamp = 0;   // made now, not when the key went down (SC4_PERFLOG's times)
                            SDL_PushEvent(&r);
                        }
                        PlayedFrame();
                    }
                }
                PlayedFrames(5);
            });
        } else if (command == "type") {
            // type TEXT: each character as an SDL text-input event through the player's path (what typing sends besides the
            // key presses: the characters text fields and the sign tool read); "_" stands for a space.
            std::string text; words >> text;
            for (char& c : text) if (c == '_') c = ' ';
            static std::string character;   // the event keeps a pointer: it lives until the event is pumped below
            for (std::size_t at = 0, end = 1; at < text.size(); at = end++) {
                while (end < text.size() && (text[end] & 0xc0) == 0x80) ++end;   // a whole letter, as the keyboard sends it
                character = text.substr(at, end - at);
                SDL_Event t{};
                t.type = SDL_EVENT_TEXT_INPUT; t.text.windowID = SDL_GetWindowID(gWindow); t.text.text = character.c_str();
                SDL_PushEvent(&t); PlayedFrame();
            }
            std::printf("type \"%s\"\n", text.c_str());
            PlayedFrames(5);
        } else if (command == "ambience") {   // ambience: the ambience layers' freshness scores (loaded, started, playing)
            native::NativeAmbienceReport();
        } else if (command == "audio") {   // audio: the radio's station and song, the sound manager's sounds, the listener
            native::NativeAudioReport();
        } else if (command == "audiocustom") {   // audiocustom 0|1: the Audio Options' Custom Tunes box, then its Accept (both stations' lists)
            int on = 0; words >> on;
            sc4::cSC4AudioPreferencesWinProc::SetCustomTunesAndApply(on != 0);
            const native::ScriptFrames free;
            for (int i = 0; i < 5; ++i) { Frame(true); Nap(); }   // the stations' options arrive through message server 2
            std::printf("audiocustom %d\n", on);
        } else if (command == "radiopick") {   // radiopick N: the current station's next N music selections
            int n = 1; words >> n;
            native::NativeRadioPick(n);
        } else if (command == "sound") {   // sound HEXID: starts a game sound by id, as a button or a tool does
            std::string id; words >> id;
            native::PlayGameSound(static_cast<std::uint32_t>(std::strtoul(id.c_str(), nullptr, 16)));
            std::printf("sound %s\n", id.c_str());
        } else if (command == "toll") {   // toll: the toll cheat's tool when it is the current one (cursor state, lot, preview prop, effect)
            sc4::cSC4ViewInputControl* control = native::NativeViewCurrentControl();
            auto* toll = dynamic_cast<sc4::cSC4ViewInputControlTollBooth*>(control);
            if (!toll) std::printf("toll: current tool %08x is not the toll booth tool\n", control ? control->GetID() : 0u);
            else std::printf("toll: state %d lot %08x prop %d effect %d\n", toll->State(), toll->LotConfiguration(), toll->HasPreviewProp() ? 1 : 0,
                             toll->HasEffect() ? 1 : 0);
        } else if (command == "gol") {   // gol: the GOL cheat's tool when it is the current one (board size, live cells, marked cells)
            sc4::cSC4ViewInputControl* control = native::NativeViewCurrentControl();
            auto* gol = dynamic_cast<sc4::cSC4ViewInputControlGameOfLife*>(control);
            if (!gol) {
                std::printf("gol: current tool %08x is not the game of life\n", control ? control->GetID() : 0u);
            } else {
                const sc4::cSC4GameOfLifeSimulator& life = gol->Simulator();
                std::uint32_t live = 0;
                for (std::uint32_t i = 0; life.cells && i < life.width * life.height; ++i) live += life.cells[i] != 0;
                std::printf("gol: board %ux%u live %u marked %zu\n", life.width, life.height, live, gol->MarkedCellCount());
            }
        } else if (command == "cheats") {   // every registered cheat string, as the cheat code box's list has them
            auto* cheats = native::GameCheatCodeManager();
            std::uint32_t none = 0;
            const std::uint32_t count = cheats ? cheats->GetListOfAllCheatStrings(nullptr, none) : 0;
            std::vector<const cIGZString*> names(count);
            std::uint32_t got = count;
            if (count) cheats->GetListOfAllCheatStrings(names.data(), got);
            std::printf("cheats: %u registered:", count);
            for (std::uint32_t i = 0; i < got && i < count; ++i) std::printf(" \"%s\"", names[i]->ToChar());
            std::printf("\n");
        } else if (command == "citystate") {   // citystate [TAG]: the city's date, funds and residential population
            std::string tag; words >> tag;
            native::CityStateReport(tag);
        } else if (command == "closewindow") {   // the window's close button, answered as in a player's run
            SDL_Event e{};
            e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
            gScriptedCloseAsks = true;
            HandleEvent(e);
            HandleCloseRequest();
            std::printf("closewindow: %s\n", gCloseRequested ? "waiting" : gQuit ? "the game ends" : "asked");
        } else if (command == "savecity") {   // savecity [main]: what the Save menu item does (app/NativeCitySave.h) without the "saved" message box. main: with the mod
            // "simthread" too the main thread writes it (cSC4App::RequestSaveCity), with new pictures
            std::string where; words >> where;
            cSC4App* app = native::BootApplication();
            bool saved;
            if (where == "main") saved = app && app->RequestSaveCity(false, false);
            else {
                native::SavePlayersCity(false, false);
                if (native::PlayersSaveWaits()) {   // else it is made: no frame for it
                    const native::ScriptFrames free;
                    const double end = ScriptNowMs() + 120000;
                    while (native::PlayersSaveWaits() && ScriptNowMs() < end) { Frame(true); Nap(); }
                }
                saved = !native::PlayersSaveWaits() && native::PlayersSaveWorked();
            }
            std::printf("savecity: %s\n", saved ? "saved" : "not saved");
        } else if (command == "autosavenow") {   // autosavenow [main]: one auto save at once, into the folder of the others, also in a paused city; prints who wrote it. main: on
            // the main thread, with the pictures from the city's file as the other way has them. Two within one second have one name, and the second replaces the first.
            std::string where; words >> where;
            native::AutoSaveNow(where == "main");
            const native::ScriptFrames free;
            const double end = ScriptNowMs() + 120000;
            while (native::AutoSaveNowWaits() && ScriptNowMs() < end) { Frame(true); Nap(); }
        } else if (command == "establish") {   // establish: the open city becomes established, as the establish dialog's OK does it
            sc4::cSC4City* city = native::HostCity();
            const bool before = city && city->GetEstablished();
            if (city) city->SetEstablished(true);
            std::printf("establish: %s\n", !city ? "no city" : before ? "already established" : "established");
        } else if (command == "live") {   // live [LABEL]: the live-object counts (platform/LiveCount.h) and the resident memory, one line
            long pages = 0, resident = 0;
            if (FILE* statm = std::fopen("/proc/self/statm", "r")) {
                if (std::fscanf(statm, "%ld %ld", &pages, &resident) != 2) resident = 0;
                std::fclose(statm);
            }
            std::string label;
            words >> label;
            std::printf("live: %s rss_mb=%ld", label.empty() ? "-" : label.c_str(), resident * 4 / 1024);
#if defined(__GLIBC__)
            {   // the heap's bytes in use (small blocks + mmapped ones): flat while the RSS grows = freed pages the allocator keeps
                const struct mallinfo2 heap = mallinfo2();
                std::printf(" heap_mb=%zu mmap_mb=%zu", heap.uordblks / (1024 * 1024), heap.hblkhd / (1024 * 1024));
            }
#endif
            for (const auto& entry : platform::LiveCountSnapshot()) std::printf(" %s=%ld", entry.first.c_str(), entry.second);
            std::printf("\n");
            std::fflush(stdout);
        } else if (command == "livesites") {   // livesites [N]: the N most common creation stacks of the objects SC4_LIVESITES counts that are still alive
            int limit = 12;
            words >> limit;
            platform::PrintLiveSites(stdout, limit);
        } else if (command == "regionview") {   // regionview [ask]: back to the region; without ask no save question (RequestGoToRegionView(false), after a savecity)
            std::string ask;
            words >> ask;
            cSC4App* app = native::BootApplication();
            std::printf("regionview: %s\n", app && app->RequestGoToRegionView(ask == "ask") ? "done" : "refused");
        } else if (command == "regionscroll") {   // regionscroll: the region screen's scroll window (pointer scrolling, its vector, capture, flags)
            auto* screen = gAppWindow ? dynamic_cast<sc4::cSC4WinRegionScreen*>(gAppWindow->CurrentScreen()) : nullptr;
            sc4::cSC4WinRegionScroll* scroll = screen ? screen->Scroll() : nullptr;
            if (!scroll) {
                std::printf("regionscroll: no region screen\n");
            } else {
                cIGZWin* capture = gMgr ? gMgr->GZGetCapture() : nullptr;
                std::printf("regionscroll: %p scrolling %d vector %.2f,%.2f capture %s enabled %d ignorescursor %d\n", static_cast<void*>(scroll), int(scroll->MouseScrolling()),
                            scroll->MouseVectorX(), scroll->MouseVectorY(),
                            capture == nullptr ? "none" : (capture == static_cast<cIGZWin*>(scroll) ? "scroll" : "other"),
                            int(scroll->IsEnabled()), int(scroll->GetFlag(0x200000)));
            }
        } else if (command == "regiontarget") {   // regiontarget X Y: the region view's scroll target set (the screen clamps it to its bounds on the next frames), then where it settled
            float x = 0, y = 0; words >> x >> y;
            auto* screen = gAppWindow ? dynamic_cast<sc4::cSC4WinRegionScreen*>(gAppWindow->CurrentScreen()) : nullptr;
            if (screen) screen->SetTarget(x, y);
            { const native::ScriptFrames free; PlayedFrames(10); }
            if (screen) std::printf("regiontarget: %.0f,%.0f\n", screen->TargetX(), screen->TargetY());
            else std::printf("regiontarget: no region screen\n");
        } else if (command == "regioncity") {   // regioncity: the open city's regional record (what the region view and the neighbors read)
            auto* record = dynamic_cast<cSC4RegionalCity*>(native::NativeCurrentRegionalCity());
            std::vector<cISC4RegionalCity::PointOfInterest> airports, seaports;
            if (!record) std::printf("regioncity: none\n");
            else record->GetPointsOfInterest(cISC4RegionalCity::kPointOfInterestAirport, airports);
            if (record) record->GetPointsOfInterest(cISC4RegionalCity::kPointOfInterestSeaport, seaports);
            if (record) std::printf("regioncity: population %d (R$ %d), workforce %.3f, commercial jobs %d, industrial jobs %d, mayor rating %d, tax R$ %.2f, tutorial %d, airports %zu, seaports %zu\n",
                        record->GetPopulation(), record->GetPopulation(0x1010), record->GetWorkforcePercentage(), record->GetCommercialJobs(), record->GetIndustrialJobs(),
                        record->GetMayorRating(), record->GetTaxRate(0x1010), record->GetTutorialGUID(), airports.size(), seaports.size());
        } else if (command == "open-region") {   // open-region NAME: switches the region screen to a region the way the Load Region dialog does (no input)
            std::string want; std::getline(words >> std::ws, want);
            auto* screen = gAppWindow ? dynamic_cast<sc4::cSC4WinRegionScreen*>(gAppWindow->CurrentScreen()) : nullptr;
            const bool loaded = screen && screen->LoadRegion(cRZString(want.c_str()));
            std::printf("open-region %s: %s\n", want.c_str(), loaded ? "loaded" : (!screen ? "no region screen" : "not loaded"));
        } else if (command == "open-city") {   // open-city NAME | @X,Z: enters a region city the way the region screen's launch does (no input)
            std::string want; std::getline(words >> std::ws, want);   // the rest of the line (names have spaces)
            auto lower = [](std::string t) { for (char& c : t) c = char(std::tolower(static_cast<unsigned char>(c))); return t; };
            sc4::IRegionScreenHost* host = sc4::RegionScreenHost();
            auto* screen = gAppWindow ? dynamic_cast<sc4::cSC4WinRegionScreen*>(gAppWindow->CurrentScreen()) : nullptr;
            std::vector<cISC4Region::cLocation> locations;
            if (host) host->CityLocations(locations);
            sc4::RegionCityRef* found = nullptr;
            for (const cISC4Region::cLocation& at : locations) {
                sc4::RegionCityRef* ref = host->FindCity(at.x, at.z);
                cRZString name;
                if (ref && ref->get()) ref->get()->GetName(name);
                std::printf("open-city: city at %d,%d \"%s\"\n", at.x, at.z, name.ToChar());
                // "@X,Z" names the city by its region cell (several cities share a name)
                const bool byCell = want.size() > 1 && want[0] == '@' && want.substr(1) == std::to_string(at.x) + "," + std::to_string(at.z);
                if (!found && ref && (byCell || lower(name.ToChar()) == lower(want))) found = ref;
                if (!found && !ref && byCell) {   // a tile with no city yet: its regional city, as the region screen makes it on a click
                    sc4::RegionViewCity tile;
                    tile.x = at.x;
                    tile.z = at.z;
                    tile.size = static_cast<std::uint8_t>(at.size);
                    found = host->FindOrCreateCity(tile, true);
                    std::printf("open-city: new regional city at %d,%d size code %d: %s\n", at.x, at.z, at.size, found ? "made" : "FAILED");
                }
            }
            const bool launched = screen && found && screen->LaunchRegionalCity(found);
            std::printf("open-city %s: %s\n", want.c_str(), launched ? "launched" : (!screen ? "no region screen" : !found ? "no such city" : "refused"));
        } else if (command == "region-click") {   // region-click @X,Z: the mouse onto that region tile and a left click, through the
            // screen's own handlers, at the centroid of the window points the view's hit test answers with that tile (every 4th point)
            std::string at;
            words >> at;
            int tileX = -1, tileZ = -1;
            std::sscanf(at.c_str(), "@%d,%d", &tileX, &tileZ);
            auto* screen = gAppWindow ? dynamic_cast<sc4::cSC4WinRegionScreen*>(gAppWindow->CurrentScreen()) : nullptr;
            long sumX = 0, sumY = 0, hits = 0;
            if (screen && screen->View())
                for (int y = 0; y < int(screen->GetH()); y += 4)
                    for (int x = 0; x < int(screen->GetW()); x += 4)
                        if (sc4::RegionViewCity* city = screen->View()->GetCityAtPoint(x, y); city && city->x == tileX && city->z == tileZ) {
                            sumX += x, sumY += y, ++hits;
                        }
            if (hits > 0) {   // the hover selects the tile (GZOnMouseMove), the press opens its signpost
                screen->GZOnMouseMove(int(sumX / hits), int(sumY / hits), 0);
                screen->GZOnMouseDownL(int(sumX / hits), int(sumY / hits), 0);
            }
            std::printf("region-click %d,%d: %s", tileX, tileZ, hits ? "clicked" : (screen ? "tile not on screen" : "no region screen"));
            if (hits) std::printf(" at %ld,%ld (%ld points)", sumX / hits, sumY / hits, hits);
            std::printf("\n");
        } else if (command == "pollutionfx") {   // pollutionfx [N]: the pollution effect slots (first N per kind) and the worst tracts
            int limit = 4;
            words >> limit;
            native::NativePollutionEffectReport(limit);
        } else if (command == "trafficair") {   // trafficair: the traffic simulator's air-polluting traffic as the pollution simulator reads it
            native::NativeTrafficAirReport();
        } else if (command == "particlehits") {   // particlehits: the particles' building-collision queries and how many a building stopped
            int cellX = -1, cellZ = -1;
            words >> cellX >> cellZ;
            native::NativeParticleCollisionReport(cellX, cellZ);
        } else if (command == "snow") {   // snow [low high bias]: the effects manager's Snow cheat (a debug cheat the cheat box only takes in debug mode)
            std::string rest; std::getline(words >> std::ws, rest);
            const std::string text = "Snow " + rest;
            std::printf("snow: %s\n", native::RunSnowCheat(text.c_str()) ? "done" : "no effects manager");
        } else if (command == "viewdrag") {   // viewdrag CX0 CZ0 CX1 CZ1 STEPS [OVER [held]]: the city view's own press / moves / release (in process, no
            // input device) from cell CX0,CZ0 to CX1,CZ1, then OVER more steps past the end in the same direction before the release;
            // a cell coordinate may be fractional (13.5: the grid line between cells 13 and 14, where a two-cell-wide pen centres);
            // `held` leaves the button down, for `key Escape`
            float cx0 = 0, cz0 = 0, cx1 = 0, cz1 = 0;
            int steps = 10, over = 0;
            words >> cx0 >> cz0 >> cx1 >> cz1 >> steps;
            if (!(words >> over)) over = 0;
            std::string keep;
            words >> keep;
            sc4::cSC4View3DWin* view = gAppWindow ? gAppWindow->View3D() : nullptr;
            if (!view) { std::printf("viewdrag: no city view\n"); continue; }
            const int vw = view->GetW(), vh = view->GetH();
            auto screenOf = [&](float cx, float cz, int& sx, int& sy) {   // the view point whose ground is nearest the cell centre
                const float tx = cx * 16.0f + 8.0f, tz = cz * 16.0f + 8.0f;
                float best = 1e30f;
                for (int y = 0; y < vh; y += 4)
                    for (int x = 0; x < vw; x += 4) {
                        float hit[3] = {};
                        if (!view->PickTerrain(x, y, hit, false)) continue;
                        const float d = (hit[0] - tx) * (hit[0] - tx) + (hit[2] - tz) * (hit[2] - tz);
                        if (d < best) { best = d; sx = x; sy = y; }
                    }
                return best < 64.0f;
            };
            int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
            if (!screenOf(cx0, cz0, sx0, sy0) || !screenOf(cx1, cz1, sx1, sy1)) { std::printf("viewdrag: a cell is not on screen\n"); continue; }
            auto cellAt = [&](int x, int y, int& cx, int& cz) {
                float hit[3] = {};
                if (!view->PickTerrain(x, y, hit, false)) { cx = cz = -1; return; }
                cx = int(hit[0] / 16.0f); cz = int(hit[2] / 16.0f);
            };
            std::printf("viewdrag: cell %g,%g at %d,%d -> cell %g,%g at %d,%d, %d steps, %d over\n", cx0, cz0, sx0, sy0, cx1, cz1, sx1, sy1, steps, over);
            {
                sc4::cSC4ViewInputControl* tool = view->GetCurrentViewInputControl();
                std::printf("viewdrag: current tool %#x\n", tool ? tool->GetID() : 0u);
            }
            // With the simulation thread each step goes through the window manager, in the line of input, and is waited for; else the view gets it here.
            const bool threaded = platform::CitySimThreadMode() == platform::SimThreadMode::Normal;
            const auto post = [view](std::uint32_t type, int screenX, int screenY, std::uint32_t flags) {
                view->AsIGZWin()->WindowToScreenCoordinates(screenX, screenY);
                PlayInput([=] { gMgr->GZWinMsgPost_Mouse(type, screenX, screenY, flags); });
                return true;
            };
            // A pointer reaches the press point before the button goes down: one hover move through the window manager
            // (the tools place what their last move previewed).
            post(kGZMsgMouseMove, sx0, sy0, 0);
            { const native::ScriptFrames free; Frame(); }
            const std::uint32_t held = Flags() & 7u;   // Shift / Control / Alt held (keydown), as a player's drag carries them
            const bool pressed = threaded ? post(kGZMsgMouseDownL, sx0, sy0, 0x10 | held) : view->GZOnMouseDownL(sx0, sy0, held);
            std::printf("viewdrag: press %s\n", pressed ? "taken" : "not taken");
            int x = sx0, y = sy0;
            for (int i = 1; i <= steps + over; ++i) {
                // each move at the screen point over the ground the drag has reached (a player follows the row on the ground; a
                // straight screen line wanders across rows over hills and valleys); past the end, along the screen line
                const float t = float(i) / float(steps);
                if (i <= steps && !screenOf(cx0 + (cx1 - cx0) * t, cz0 + (cz1 - cz0) * t, x, y)) {
                    x = sx0 + (sx1 - sx0) * i / steps;
                    y = sy0 + (sy1 - sy0) * i / steps;
                } else if (i > steps) {
                    x = sx0 + (sx1 - sx0) * i / steps;
                    y = sy0 + (sy1 - sy0) * i / steps;
                }
                int fx = x, fy = y;
                sc4::ICityMouseRouter* router = native::NativeTutorialMouseRouter();
                const bool filterPasses = !(router && router->IsActive()) || router->ProcessMouse(fx, fy, 0);   // a move query changes nothing
                threaded ? post(kGZMsgMouseMove, x, y, 0x10 | held) : view->GZOnMouseMove(x, y, 0x10 | held);   // the left button held (the window manager's modifier flags)
                int cx = 0, cz = 0;
                cellAt(x, y, cx, cz);
                std::printf("viewdrag: move %d at %d,%d over cell %d,%d, tutorial filter %s\n", i, x, y, cx, cz, filterPasses ? "passes" : "BLOCKS");
                PumpTimers();
            }
            // The moves above went straight to the view, so the window manager still holds the pointer of the last tap; a
            // tool's ReleaseCapture re-posts that point (the network tool re-solves its drag to it). A real pointer ends the
            // drag where it is released: one move through the manager at the release point first.
            post(kGZMsgMouseMove, x, y, 0x10);
            { const native::ScriptFrames free; Frame(); }
            if (const char* held = std::getenv("SC4_VIEWDRAG_SHOT")) {   // the drag's picture while still held (a tool's live selection)
                { const native::ScriptFrames free; for (int i = 0; i < 3; ++i) { Frame(); Nap(); } }
                WritePng(held);
            }
            if (keep == "held") { std::printf("viewdrag: held\n"); continue; }
            const bool released = threaded ? post(kGZMsgMouseUpL, x, y, held) : view->GZOnMouseUpL(x, y, held);
            std::printf("viewdrag: released at %d,%d (%s)\n", x, y, released ? "taken" : "not taken");
        } else if (command == "tutorialfilter") {   // tutorialfilter X Y FLAGS: the city view's tutorial mouse filter at a view point (-1 press, 0 move, 1 release)
            int fx = 0, fy = 0, flags = 0;
            words >> fx >> fy >> flags;
            sc4::ICityMouseRouter* router = native::NativeTutorialMouseRouter();
            const int ox = fx, oy = fy;
            const bool active = router && router->IsActive();
            const bool pass = !active || router->ProcessMouse(fx, fy, static_cast<std::uint32_t>(flags));
            std::printf("tutorialfilter %d,%d flags %d: router %s, %s, now %d,%d\n", ox, oy, flags, router ? (active ? "active" : "idle") : "none",
                        pass ? "passes" : "BLOCKED", fx, fy);
        } else if (command == "hittest") {   // hittest X Y: the window the manager picks at a main-window point, and capture / focus / modal
            int hx = 0, hy = 0;
            words >> hx >> hy;
            auto id = [](cIGZWin* w) { return w ? w->GetID() : 0u; };
            std::printf("hittest %d,%d: capture %08x focus %08x modal %08x nest %u, chain:", hx, hy, id(gMgr->GZGetCapture()), id(gMgr->GZGetFocus()),
                        id(gMgr->ModalWindow()), gMgr->GetModalNestCount());
            for (cIGZWin* w = gMgr->GetMainWindow()->GetChildWindowFromPoint(hx, hy); w; w = w->GetParentWin()) std::printf(" %08x", w->GetID());
            // the deepest shown window at the point: each level's child under the point, in that window's own coordinates
            std::printf(", deepest:");
            cIGZWin* at = gMgr->GetMainWindow();
            int lx = hx, ly = hy;
            for (int level = 0; at && level < 16; ++level) {
                cIGZWin* child = at->GetChildWindowFromPoint(lx, ly);
                if (!child || child == at) break;
                const cRZRect ca = child->GetArea();
                lx -= ca.left;
                ly -= ca.top;
                std::printf(" %08x", child->GetID());
                at = child;
            }
            std::printf("\n");
        } else if (command == "tutorialdo") {   // tutorialdo: the current tutorial step done as a player does it (follows its own hints)
            native::TutorialStepInfo step;
            if (!native::NativeTutorialStep(step)) { std::printf("tutorialdo: no tutorial step\n"); continue; }
            static int lastStep = -1, repeats = 0;
            static int lastToolStep = -1;
            static std::vector<std::string> lastToolTaps;
            static bool stuck = false;
            repeats = step.number == lastStep ? repeats + 1 : 0;
            lastStep = step.number;
            if (stuck) continue;
            const int regionCells = step.x0 >= 0 ? (step.x1 - step.x0 + 1) * (step.z1 - step.z0 + 1) : 1;
            if (repeats >= std::max(4, 4 * regionCells + 8)) { stuck = true; std::printf("tutorialdo: STUCK at step %d kind %d target %08x\n", step.number, step.kind, step.target); continue; }
            char buffer[256];
            std::vector<std::string> todo;
            // the region's middle cell, rounded up: an even-sized building footprint centres on the cell past the midpoint
            const int cx = step.x0 >= 0 ? (step.x0 + step.x1 + 1) / 2 : -1, cz = step.x0 >= 0 ? (step.z0 + step.z1 + 1) / 2 : -1;
            auto look = [&] { std::snprintf(buffer, sizeof buffer, "look %d %d", cx * 16 + 8, cz * 16 + 8); todo.push_back(buffer); todo.push_back("frames 30"); };
            switch (step.kind) {
                case 1: case 2: case 0x11: {   // zone, network, power line: drag over the region
                    if (cx < 0) break;
                    // no tool yet: the menu item the tutorial highlights first (the player picks the tool the text names)
                    sc4::cSC4View3DWin* view3d = gAppWindow ? gAppWindow->View3D() : nullptr;
                    sc4::cSC4ViewInputControl* tool = view3d ? view3d->GetCurrentViewInputControl() : nullptr;
                    if (!tool && step.itemX >= 0) {
                        std::snprintf(buffer, sizeof buffer, "tapat %d %d", step.itemX, step.itemY);
                        todo.push_back(buffer);
                        todo.push_back("frames 10");
                    }
                    look();
                    // a line two cells wide (an avenue): just past the grid line between its two rows or columns (exactly on the
                    // line the pick can take either side), in the second row near the first, where the pen pairs the two
                    float fx0 = step.x0, fz0 = step.z0, fx1 = step.x1, fz1 = step.z1;
                    if (step.z1 - step.z0 == 1 && step.x1 - step.x0 > 1) fz0 = fz1 = step.z0 + 0.625f;
                    else if (step.x1 - step.x0 == 1 && step.z1 - step.z0 > 1) fx0 = fx1 = step.x0 + 0.625f;
                    std::snprintf(buffer, sizeof buffer, "viewdrag %g %g %g %g 12 0", fx0, fz0, fx1, fz1);
                    todo.push_back(buffer);
                    // a drag over water opens the bridge chooser (0x0c525b9e): Accept (0x2000) takes the bridge it offers first
                    todo.push_back("frames 20");
                    todo.push_back("tapin 0c525b9e 00002000");
                    break;
                }
                case 3: case 5: {            // place a building, act on a lot: a click in the region; a retry (the tutorial
                                             // bulldozed a misplaced building) tries the region's next cell, middle first
                    if (cx < 0) break;
                    // a one-placement building (property 0xea2e078b / 0xea3209f8) ends its tool when placed: after a misplaced
                    // one the player picks it from the menu again (the taps of the step that chose the tool)
                    {
                        sc4::cSC4View3DWin* view3d = gAppWindow ? gAppWindow->View3D() : nullptr;
                        if (step.kind == 3 && view3d && !view3d->GetCurrentViewInputControl())
                            for (const std::string& tap : lastToolTaps) { todo.push_back(tap); todo.push_back("frames 10"); }
                    }
                    look();
                    // a retry turns the building a quarter (Home, as a player does); each aim gets all four facings: first the
                    // footprint's middle cell (rounded down; a toll booth takes the road piece under the pointer), then the exact
                    // middle of the highlighted footprint (a grid line for an even size, where such a lot centres), then each cell.
                    if (step.kind == 3 && repeats > 0) { todo.push_back("key Home"); todo.push_back("frames 5"); }
                    const int w = step.x1 - step.x0 + 1;
                    const int attempt = repeats / 4;
                    float fx = float((step.x0 + step.x1) / 2), fz = float((step.z0 + step.z1) / 2);
                    if (attempt == 1) {
                        fx = (step.x0 + step.x1 + 1) * 0.5f - 0.5f;
                        fz = (step.z0 + step.z1 + 1) * 0.5f - 0.5f;
                    } else if (attempt > 1) {
                        const int index = (attempt - 2) % std::max(1, regionCells);
                        fx = float(step.x0 + index % w);
                        fz = float(step.z0 + index / w);
                    }
                    std::snprintf(buffer, sizeof buffer, "viewdrag %g %g %g %g 1 0", fx, fz, fx, fz);
                    todo.push_back(buffer);
                    break;
                }
                case 4: case 0x10:           // a button / window: tap what the step flashes (in a catalog, the flashed item)
                    if (step.itemX >= 0) { std::snprintf(buffer, sizeof buffer, "tapat %d %d", step.itemX, step.itemY); todo.push_back(buffer); }
                    else if (step.target) { std::snprintf(buffer, sizeof buffer, "tapid %08x", step.target); todo.push_back(buffer); }
                    if (!todo.empty()) {   // the taps that choose a tool, kept for a retry that needs the tool again
                        if (lastToolStep != step.number) lastToolTaps.clear();
                        lastToolStep = step.number;
                        lastToolTaps.push_back(todo.back());
                    }
                    break;
                case 0xd: case 0xf:          // population / time: let the city run, then Continue if it shows
                    todo.push_back("simspeed 2");
                    todo.push_back("wait-days 30 60000");
                    todo.push_back("tapid ca8d8595");
                    break;
                default:                     // Continue (8, 11 and the rest)
                    todo.push_back("tapid ca8d8595");
                    break;
            }
            std::printf("tutorialdo: step %d kind %d region %d,%d..%d,%d target %08x ->", step.number, step.kind, step.x0, step.z0, step.x1, step.z1, step.target);
            for (const std::string& t : todo) std::printf(" [%s]", t.c_str());
            std::printf("\n");
            for (auto it = todo.rbegin(); it != todo.rend(); ++it) injected.push_front(*it);
        } else if (command == "tutorialplay") {   // tutorialplay N: up to N tutorialdo steps, each followed by 40 frames and tutorialtask
            int count = 1; words >> count;
            for (int i = 0; i < count; ++i) { injected.push_back("tutorialdo"); injected.push_back("frames 40"); injected.push_back("tutorialtask"); }
        } else if (command == "tutorialtask") {   // tutorialtask: the current tutorial task's number, kind, target and text
            native::NativeTutorialTaskReport();
        } else if (command == "slstring") {   // slstring GROUP INSTANCE (hex): the localized string the game resolves, and the language folder
            std::string g, i;
            words >> g >> i;
            const sc4::cSLString text(std::uint32_t(std::strtoul(g.c_str(), nullptr, 16)), std::uint32_t(std::strtoul(i.c_str(), nullptr, 16)), true);
            cRZString folder;
            cRZSysServPtr<cIGZLanguageManager, kGZSID_cRZLanguageManager, kGZIID_cIGZLanguageManager> languages;
            if (languages) languages->GetLanguageDirectoryName(folder, 0);
            std::string shown;   // one line: line breaks as \n
            for (const char* c = text.ToChar(); *c; ++c) shown += *c == '\n' ? std::string("\\n") : std::string(1, *c);
            std::printf("slstring %s %s: \"%s\" (language %u, folder %s)\n", g.c_str(), i.c_str(), shown.c_str(),
                        languages ? languages->GetCurrentLanguage() : 0u, folder.ToChar());
        } else if (command == "tutorialend") {   // tutorialend: the tutorial ends as its scripts end it, the city stays open as a plain city
            std::printf("tutorialend: %s\n", native::NativeTutorialFinish() ? "ended" : "no running tutorial");
        } else if (command == "tutorialcheat") {   // tutorialcheat TEXT: the tutorial system's cheat ("Tutorial next") without the cheat box
            std::string text; std::getline(words >> std::ws, text);
            std::printf("tutorialcheat %s -> %s\n", text.c_str(), native::NativeTutorialCheat(text.c_str()) ? "sent" : "no tutorial system");
        } else if (command == "cheat") {   // cheat TEXT: what the cheat box does with its text on Enter (the rest of the line)
            std::string text; std::getline(words >> std::ws, text);
            auto* cheats = dynamic_cast<cGZCheatCodeManager*>(SL::spCCM);
            std::uint32_t id = 0;
            const bool done = cheats && cheats->DoDefaultCheatCodeProcessing(cRZString(text.c_str()), id);
            std::printf("cheat %s: %s (id %08x)\n", text.c_str(), done ? "accepted" : "not accepted", id);
        } else if (command == "cmdtext") {   // cmdtext TEXT: a command line run as text through the command server (the debug console's path), with its output
            std::string text; std::getline(words >> std::ws, text);
            cIGZCommandServer* server = native::GameCommandServer();
            cIGZCommandParameterSet* output = nullptr;
            if (server) server->CreateCommandParameterSet(&output);
            const std::uint32_t status = server ? server->ExecuteCommand(text.c_str(), std::uint32_t(text.size()), output) : 2;
            cRZString shown;
            if (server && output) server->ConvertCommandOutputToString(output, shown);
            std::printf("cmdtext %s -> status %u output \"%s\"\n", text.c_str(), status, shown.ToChar());
            if (output) output->Release();
        } else if (command == "quit") {
            return 0;
        } else {
            std::printf("scenario %d: unknown command %s\n", number, command.c_str());
            return 4;
        }
    }
    return 0;
}

}  // namespace

namespace platform {
bool RightMouseButtonDown() { return (native::g_buttons & SDL_BUTTON_RMASK) != 0; }
}  // namespace platform

// The game's windows are closed here, while everything they use is still alive. Left to the window manager's destructor (a
// global's), the city view shut down after other globals were already destroyed (the sprite cache, the audio device): an effect
// that drives automata, stopped then, made them load a sprite from the freed cache.
void CloseWindows() {
    if (!gMgr) return;
    if (cIGZWin* desktop = gMgr->GetMainWindow()) desktop->ChildDeleteAll();
}

// The AddressSanitizer build's leak check, at the end of main: after the framework shut every service down, before the C++
// static destructors run. The game's process-lifetime registries (lot configurations, flora types, the resource caches) are
// still reachable then, so a report names only objects nothing points to. Without leak detection (the default
// ASAN_OPTIONS of scratch/s19/run-linux.sh) it does nothing; the check at exit is skipped once this one ran.
#if OCB_ASAN
// The leak kit's seeing control (scratch s95_lsan, SC4_LSAN_PLANT=1): one 4 KB block nothing points to, so a working check
// must report exactly this function.
[[gnu::noinline]] static void LeakCheckPlant() {
    void* volatile block = std::malloc(4096);
    std::memset(block, 0xab, 4096);
    block = nullptr;
}
#endif
static void LeakCheckAtExit() {
#if OCB_ASAN
    if (std::getenv("SC4_LSAN_PLANT")) LeakCheckPlant();
    __lsan_do_leak_check();
#endif
}

// The session log: a player's start (no terminal to print to) writes everything the game prints to
// <state folder>/logs/session-<date>-<time>.log, the newest 10 kept (the wiki's Playing the Game lists the folder). Started from a
// terminal, or scripted (the kits keep their own logs), the output stays where it was.
// The driver's own error and warning messages (GL 4.3 or GL_KHR_debug) go to the log, the first 30 of them: a player's session
// log then shows why something did not draw. Notifications and performance hints stay out.
void APIENTRY LogGlMessage(GLenum, GLenum type, GLuint id, GLenum severity, GLsizei, const GLchar* message, const void*) {
    static std::atomic<int> count{0};
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION || type == GL_DEBUG_TYPE_PERFORMANCE || type == GL_DEBUG_TYPE_PUSH_GROUP ||
        type == GL_DEBUG_TYPE_POP_GROUP)
        return;
    const int n = ++count;
    if (n <= 30)
        std::printf("gl message: %s %u (%s): %s\n", type == GL_DEBUG_TYPE_ERROR ? "error" : "warning", id,
                    severity == GL_DEBUG_SEVERITY_HIGH ? "high" : severity == GL_DEBUG_SEVERITY_MEDIUM ? "medium" : "low", message);
    else if (n == 31)
        std::printf("gl message: more messages follow; not logged\n");
}

static SDL_GLContext CreateGameGlContext(SDL_Window* window) {
    // Some drivers return exactly the requested version. Multisample shaders need OpenGL 4.0.
    const auto create = [window](int major, int minor) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
        return SDL_GL_CreateContext(window);
    };
    SDL_GLContext context = create(4, 0);
    return context ? context : create(3, 3);
}

void EnableGlMessageLog() {
    if (std::getenv("SC4_NOGLMESSAGES") || (epoxy_gl_version() < 43 && !epoxy_has_gl_extension("GL_KHR_debug"))) return;
    glEnable(GL_DEBUG_OUTPUT);
    glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DEBUG_SEVERITY_NOTIFICATION, 0, nullptr, GL_FALSE);
    glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_PERFORMANCE, GL_DONT_CARE, 0, nullptr, GL_FALSE);
    glDebugMessageCallback(LogGlMessage, nullptr);
}

void OpenSessionLog() {
#if defined(_WIN32)
    const bool terminal = _isatty(_fileno(stdout)) != 0;
#else
    const bool terminal = isatty(fileno(stdout)) != 0;
#endif
    if (terminal || std::getenv("SC4_NOSESSIONLOG")) return;
    const std::string state = platform::StateDirectoryPath();
    if (state.empty()) return;
    std::error_code error;
    const std::filesystem::path folder = std::filesystem::path(state) / "logs";
    std::filesystem::create_directories(folder, error);
    std::vector<std::filesystem::path> old;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error))
        if (entry.path().filename().string().rfind("session-", 0) == 0) old.push_back(entry.path());
    std::sort(old.begin(), old.end());
    for (std::size_t i = 0; i + 9 < old.size(); ++i) std::filesystem::remove(old[i], error);
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &local);
    const std::string path = (folder / ("session-" + std::string(stamp) + ".log")).string();
    if (std::freopen(path.c_str(), "w", stdout)) {
        std::setvbuf(stdout, nullptr, _IOLBF, 4096);
#if defined(_WIN32)
        _dup2(_fileno(stdout), _fileno(stderr));
#else
        dup2(fileno(stdout), fileno(stderr));
#endif
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        std::printf("Open City Builder session log, started %s\n", stamp);
    }
}

int main(int argc, char** argv) {
#if defined(_WIN32)
    { WSADATA winsock{}; WSAStartup(MAKEWORD(2, 2), &winsock); }   // the game's socket layer (cRZNetSocket) needs Winsock started
#endif
    platform::MarkMainThread();
    platform::FixedStepState();       // SC4_FIXEDSTEP: the counted clock belongs to this thread
    native::StartParallelPasses();    // the worker pool behind jobs::ParallelFor (SC4_THREADS=0: none)
    platform::InstallCrashHandler();   // a crash leaves ~/.local/state/open-city-builder/crash-*.log
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // The stub SDL clock must run before the boot: a cRZTimer restarted while it reads 0 counts as stopped and never advances (the
    // animation tick manager's timer did).
    linuxapp::InstallStubClock();
    std::string shot;
    std::string scenario;   // --script FILE
    int frames = -1;
    int windowW = 0, windowH = 0;   // --size WxH: the window's size in pixels (default: most of the display; 1024x768 headless)
    double uiScale = -1;            // --scale S: the UI scale (0 or "auto": from the window height); headless default 1
    bool fullscreen = false;        // --fullscreen: borderless, the whole display
    std::vector<std::string> gameArguments;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) frames = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--script") && i + 1 < argc) scenario = argv[++i];
        else if (!std::strcmp(argv[i], "--size") && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &windowW, &windowH);
        else if (!std::strcmp(argv[i], "--scale") && i + 1 < argc) uiScale = std::strcmp(argv[i + 1], "auto") ? std::atof(argv[i + 1]) : 0.0, ++i;
        else if (!std::strcmp(argv[i], "--fullscreen")) fullscreen = true;
        else {
            if (!strncasecmp(argv[i], "-intro:", 7)) gIntroSwitch = argv[i] + 7;   // the game's own switch (-intro:off)
            gameArguments.emplace_back(argv[i]);   // the game's own switches go on to the framework's command line
        }
    }
    native::SetGameArguments(gameArguments);
    const bool interactive = shot.empty() && scenario.empty();
    gScripted = !interactive;
#if defined(_WIN32)
    // A script asks for no window messages, so Windows would call the game hung and lay its "not responding" picture over it.
    if (!interactive) DisableProcessWindowsGhosting();
#endif
    if (interactive) OpenSessionLog();
    gInteractive = interactive;
    // A scenario or a shot starts at the region screen as before unless SC4_INTRO=on asks for the intro.
    if (!interactive && gIntroSwitch.empty()) {
        const char* intro = std::getenv("SC4_INTRO");
        gIntroSwitch = intro && !strcasecmp(intro, "on") ? "on" : "off";
    }

    SDL_SetAppMetadata("Open City Builder", nullptr, kAppId);
    // The Graphic Options' Software renderer (preference +0xf13 = 0, the choice takes effect at the next start, as in the original):
    // the GL context is made by Mesa's CPU rasterizer and the driver reports itself unaccelerated. If that context cannot be made
    // (no Mesa), the game starts on the GPU instead.
    // dev: SC4_SOFTWARE_RENDERER=1 acts as the saved Software choice, SC4_FORCEHARDWARE=1 ignores it
    const bool softwareWanted = (std::getenv("SC4_SOFTWARE_RENDERER") || native::SavedPreferenceSoftwareDriver()) && !std::getenv("SC4_FORCEHARDWARE");
    if (softwareWanted) {
        setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
        setenv("__GLX_VENDOR_LIBRARY_NAME", "mesa", 1);
        setenv("GALLIUM_DRIVER", "llvmpipe", 1);
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) { std::fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    // The session log's header: which build, on what computer (a player's report starts from these lines)
    std::printf("Open City Builder %s (build %s)\n", platform::BuildVersion(), platform::BuildId());
    {
        const std::string cpu = platform::ProcessorName();
        std::printf("system: %s; %s%s%d logical cores; %d MB memory\n", platform::OperatingSystemName().c_str(), cpu.c_str(),
                    cpu.empty() ? "" : ", ", SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM());
        const char* session = std::getenv("XDG_SESSION_TYPE");
        const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
        std::printf("video: SDL %d.%d.%d, %s driver%s%s%s%s%s\n", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
                    SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "no",
                    session ? ", session " : "", session ? session : "", desktop ? ", desktop " : "", desktop ? desktop : "",
                    std::getenv("GAMESCOPE_WAYLAND_DISPLAY") ? ", under gamescope" : "");
    }
    // The window's pixel size and the UI scale fix the game's logical resolution (pixels / scale) for the session.
    SDL_Rect usable{0, 0, 1024, 768};
    float contentScale = 1.0f;
    // Graphic Options > Display at an interactive start (--fullscreen and --size override it): borderless takes the --fullscreen
    // path; fullscreen opens in the saved mode when the display still has it, else borderless.
    // debug: SC4_SAVEDDISPLAY=1 has a scripted run (no --size) start in the saved mode too
    native::DisplayMode displayMode = fullscreen ? native::DisplayMode::Borderless : native::DisplayMode::Windowed;
    SDL_DisplayMode exclusive{};
    bool savedFullscreen = false;   // the window size comes from the saved mode
    if (interactive || std::getenv("SC4_SAVEDDISPLAY")) native::SetSessionUiLook(native::LoadDisplaySettings().look);
    if ((interactive || std::getenv("SC4_SAVEDDISPLAY")) && !fullscreen && windowW <= 0) {
        const native::DisplaySettings saved = native::LoadDisplaySettings();
        displayMode = saved.mode;
        if (displayMode == native::DisplayMode::Fullscreen && !FindFullscreenMode(saved.size, exclusive)) {
            std::fprintf(stderr, "display: the saved %dx%d mode is not on this display: borderless fullscreen\n", saved.size.width, saved.size.height);
            displayMode = native::DisplayMode::Borderless;
        }
        fullscreen = savedFullscreen = displayMode != native::DisplayMode::Windowed;
    }
    // The display's bounds come in points. A scaled desktop has more pixels than points (KDE on X11 at 135%: 1280x800 pixels are
    // 948x593 points, while its content scale reads 1.00), so the sizes below are turned into pixels with the desktop mode's pixel
    // density, and the window is made in points again (pixels / scale).
    float pixelDensity = 1.0f;
    if (const SDL_DisplayID display = SDL_GetPrimaryDisplay()) {
        SDL_GetDisplayUsableBounds(display, &usable);
        contentScale = std::max(1.0f, SDL_GetDisplayContentScale(display));
        if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display); desktop && desktop->pixel_density > 1.0f)
            pixelDensity = desktop->pixel_density;
        contentScale = std::max(contentScale, pixelDensity);
        usable = {int(std::lround(usable.x * pixelDensity)), int(std::lround(usable.y * pixelDensity)), int(std::lround(usable.w * pixelDensity)),
                  int(std::lround(usable.h * pixelDensity))};
        gUsableBounds = usable;
        if (fullscreen) if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display))
            usable = {0, 0, int(std::lround(mode->w * pixelDensity)), int(std::lround(mode->h * pixelDensity))};
        if (displayMode == native::DisplayMode::Fullscreen) usable = {0, 0, exclusive.w, exclusive.h};
    }
    gContentScale = contentScale;
    // debug: SC4_AUTOSIZE=1 sizes a scripted run as a player's start (the window from the display, the automatic UI scale)
    const bool autosize = interactive || std::getenv("SC4_AUTOSIZE") != nullptr;
    if (windowW <= 0 || windowH <= 0) {
        if (!autosize && !savedFullscreen) { windowW = 1024; windowH = 768; }
        else if (fullscreen) { windowW = usable.w; windowH = usable.h; }
        else { windowW = usable.w * 9 / 10; windowH = usable.h * 9 / 10; }
    }
    if (uiScale < 0 && interactive)   // Graphic Options > Resolution: that many logical lines in the window
        if (const int chosen = native::LoadDisplayHeight(); chosen >= 480) uiScale = std::clamp(double(windowH) / chosen, 0.75, 4.0);
    if (uiScale < 0) uiScale = autosize ? 0 : 1;
    native::SetDisplayGeometry(windowW, windowH, 0);
    if (uiScale == 0) {   // auto: the resolution choice nearest 900 lines (or the desktop's own scaling, when it has one)
        const double target = contentScale > 1.0f ? windowH / contentScale : 900.0;
        int best = windowH;
        for (int i = 0; i < 4; ++i) {
            int w = 0, h = 0;
            if (native::ResolutionChoice(i, w, h) && std::fabs(h - target) < std::fabs(best - target)) best = h;
        }
        uiScale = std::max(1.0, double(windowH) / best);
    }
    // never below the original's smallest mode, 800x600: its city panels are laid out for at least that height (a smaller window
    // shows the frame scaled down)
    gW = std::max(800, int(std::lround(windowW / uiScale)));
    gH = std::max(600, int(std::lround(windowH / uiScale)));
    std::printf("display: window %dx%d pixels, UI scale %.2f -> game resolution %dx%d (usable %dx%d at %d,%d, content scale %.2f)\n", windowW,
                windowH, uiScale, gW, gH, gUsableBounds.w, gUsableBounds.h, gUsableBounds.x, gUsableBounds.y, gContentScale);
    // Windows and text are drawn at the frame's own pixel size, so a UI scale does not resample them (SC4_UIDETAIL=0: off).
    if (const char* detail = std::getenv("SC4_UIDETAIL"); !detail || detail[0] != '0') {
        gUiDetailX = float(windowW) / float(gW);
        gUiDetailY = float(windowH) / float(gH);
    }
    cGZDrawFontRenderer::SetDetailScale(gUiDetailX, gUiDetailY);
    sc4::cSC4CameraControl::SetDevicePixelScale(float(windowH) / float(gH));   // the city at window resolution, texel for pixel
    native::SetGameResolution(gW, gH, usable.w, usable.h);
    native::SetFullScreenMode(fullscreen);
    native::SetDisplayGeometry(windowW, windowH, gH);
    // The shot and scenario runs draw into a hidden window: the frame target is offscreen anyway, the window only holds the context.
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    gScriptPresent = !interactive && std::getenv("SC4_SCRIPTPRESENT") != nullptr;
    if (!interactive && !gScriptPresent) flags |= SDL_WINDOW_HIDDEN;
    if (fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    // A start that cannot go on tells the player why: started from the launcher there is no terminal, and a silent exit looks
    // like a crash.
    const auto startFailed = [&](const std::string& text) {
        std::fprintf(stderr, "%s\n", text.c_str());
        if (interactive) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Open City Builder", text.c_str(), gWindow);
        return 1;
    };
    const auto openWindow = [&](SDL_WindowFlags api) {
        if (api == SDL_WINDOW_OPENGL) {
            // SDL resets GL attributes when the video subsystem is reinitialized.
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#if defined(__APPLE__)   // macOS gives a 3.2+ core context only when it is asked forward compatible
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
            SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        }
        gWindow = SDL_CreateWindow("Open City Builder", int(windowW / contentScale), int(windowH / contentScale), flags | api);
        if (!gWindow) return false;
        if (displayMode == native::DisplayMode::Fullscreen) SDL_SetWindowFullscreenMode(gWindow, &exclusive);
        SetWindowIconFromLogo(gWindow);
        return true;
    };
    gDisplayMode = displayMode;
    gFullscreenSize = {exclusive.w, exclusive.h, exclusive.refresh_rate};
    // the built-in visual effects the player chose (Graphic Options > Effects), at an interactive start or with the saved settings;
    // before a driver makes its frame, which depends on the anti-aliasing
    if (interactive || std::getenv("SC4_SAVEDDISPLAY")) gd::SetViewEffectSettings(gd::ParseViewEffects(native::LoadDisplaySettings().effects));
    // The renderer: Graphic Options > Renderer at an interactive start (Automatic = Vulkan where it runs the game; SC4_SAVEDDISPLAY=1
    // has a scripted run read it too), OpenGL for scripted runs; SC4_RENDERER=gl|vulkan overrides both. The Software choice renders on Mesa's llvmpipe, through OpenGL. Vulkan that cannot
    // start (no loader, no device that can run the game) falls back to OpenGL and says why in the session log.
    std::unique_ptr<gd::cHostGDriver> vulkanDriver;
#if !defined(OCB_NO_VULKAN)
    {
        bool wantVulkan = false;
        if (const char* r = std::getenv("SC4_RENDERER"); r && *r) wantVulkan = std::strcmp(r, "vulkan") == 0;
        else if (interactive || std::getenv("SC4_SAVEDDISPLAY")) wantVulkan = native::LoadDisplaySettings().renderer != native::RendererChoice::OpenGL;
        if (wantVulkan && softwareWanted) {
            std::printf("renderer: OpenGL (the Software choice renders through OpenGL)\n");
            wantVulkan = false;
        }
        if (wantVulkan) {
            std::string why;
            if (!openWindow(SDL_WINDOW_VULKAN)) {
                why = std::string("no Vulkan window: ") + SDL_GetError();
            } else {
                gd::VulkanHost host;
                host.getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
                Uint32 count = 0;
                if (const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count))
                    for (Uint32 i = 0; i < count; ++i) host.instanceExtensions.emplace_back(names[i]);
                if (interactive || gScriptPresent)   // a hidden window shows nothing: no swapchain
                    host.createSurface = [](VkInstance instance) {
                        VkSurfaceKHR surface = VK_NULL_HANDLE;
                        if (!SDL_Vulkan_CreateSurface(gWindow, instance, nullptr, &surface)) {
                            std::fprintf(stderr, "renderer: no Vulkan surface: %s\n", SDL_GetError());
                            return VkSurfaceKHR(VK_NULL_HANDLE);
                        }
                        return surface;
                    };
                if (!host.getInstanceProcAddr) why = std::string("no Vulkan loader: ") + SDL_GetError();
                else vulkanDriver = gd::cVKGDriver::Create(host, std::uint32_t(gW), std::uint32_t(gH), std::uint32_t(windowW), std::uint32_t(windowH), nullptr, why);
                if (!vulkanDriver) {
                    SDL_DestroyWindow(gWindow);
                    gWindow = nullptr;
                }
            }
            if (!vulkanDriver) std::printf("renderer: Vulkan could not start (%s): OpenGL\n", why.c_str());
        }
    }
#endif
    SDL_GLContext context = nullptr;
    gUsingGL = !vulkanDriver;
    if (vulkanDriver) {
        const gd::RendererFacts facts = vulkanDriver->Facts();
        std::printf("renderer: Vulkan\nvulkan: %s / Vulkan %s\n", facts.card.c_str(), facts.apiVersion.c_str());
    } else {
        bool opened = openWindow(SDL_WINDOW_OPENGL);
        // SDL 3.4.2 (Ubuntu 26.04's) finds no GLX visual on some X servers (Xvfb) that have plenty; fixed in later 3.4 releases.
        // The same window through EGL works there, so an X11 window that fails is tried once more with EGL.
        const char* videoDriver = SDL_GetCurrentVideoDriver();
        if (!opened && videoDriver && std::strcmp(videoDriver, "x11") == 0 && !SDL_GetHintBoolean(SDL_HINT_VIDEO_FORCE_EGL, false)) {
            std::fprintf(stderr, "SDL window through GLX: %s: trying EGL\n", SDL_GetError());
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
            if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return startFailed(std::string("The game window could not be opened: ") + SDL_GetError());
            opened = openWindow(SDL_WINDOW_OPENGL);
        }
        if (!opened) return startFailed(std::string("The game window could not be opened: ") + SDL_GetError());
        context = CreateGameGlContext(gWindow);
        if (!context && softwareWanted) {   // no software rasterizer here: the GPU, and the next save keeps the Hardware choice
            std::fprintf(stderr, "software renderer unavailable (%s): using the GPU\n", SDL_GetError());
            SDL_DestroyWindow(gWindow);
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            unsetenv("LIBGL_ALWAYS_SOFTWARE");
            unsetenv("__GLX_VENDOR_LIBRARY_NAME");
            unsetenv("GALLIUM_DRIVER");
            if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { std::fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
            if (!openWindow(SDL_WINDOW_OPENGL)) { std::fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }
            context = CreateGameGlContext(gWindow);
        }
        if (!context)
            return startFailed(std::string("Open City Builder needs OpenGL 3.3, and this computer's graphics driver did not provide it (") +
                               SDL_GetError() + ").\n\nInstall your graphics card's own driver. In a virtual machine, turn on 3D acceleration "
                               "for its display.");
        const std::string glRenderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        gd::cHostGDriver::SetSoftwareRendering(softwareWanted && glRenderer.find("llvmpipe") != std::string::npos);
        if (gd::cHostGDriver::SoftwareRendering()) std::printf("renderer: software (the Graphic Options' Software choice)\n");
#ifdef __APPLE__
        SDL_GL_SetSwapInterval(0);   // Present waits for the refresh itself (WaitForRefresh)
#else
        SDL_GL_SetSwapInterval(1);
#endif
        std::printf("renderer: OpenGL\ngl: %s / %s\n", reinterpret_cast<const char*>(glGetString(GL_RENDERER)), reinterpret_cast<const char*>(glGetString(GL_VERSION)));
        EnableGlMessageLog();
    }
    std::printf("game data: %s\n", platform::GameDataDir().c_str());
    if (std::error_code missing; !std::filesystem::exists(platform::GameDataDir() + "SimCity_1.dat", missing)) {
        // started without the launcher (open-city-builder), or the folder it was given has gone
        const char* given = std::getenv("SC4_GAME_DIR");
        const std::string text = (given && *given ? "The game's files were not found in " + platform::GameDataDir() + "\n\n"
                                                  : std::string("No game folder was given.\n\n")) +
                                 "Start Open City Builder from its launcher (open-city-builder) to choose your game folder.";
        std::fprintf(stderr, "%s\n", text.c_str());
        if (interactive) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Open City Builder", text.c_str(), gWindow);
        return 3;
    }
    if (interactive) SDL_StartTextInput(gWindow);
    native::SetDisplayModeHost({FullscreenSizes, CurrentDisplayMode, ApplyDisplayMode});

    gz::SetWinTextEditHost(&gTextEditHost);
    gz::SetWinGridHost(&gGridHost);
    if (vulkanDriver) {
        gd::SetRendererFacts(vulkanDriver->Facts());
        gDriver = std::move(vulkanDriver);
    } else {
        gDriver = gd::cGLGDriver::Create(std::uint32_t(gW), std::uint32_t(gH), std::uint32_t(windowW), std::uint32_t(windowH));
        if (gDriver) gd::SetRendererFacts(gDriver->Facts());
    }
    if (gDriver && gDriver->Samples() > 1) std::printf("anti-aliasing: %d\n", gDriver->Samples());
    native::SetSnapshotFrameReader([](std::vector<std::uint8_t>& bgra, std::uint32_t& w, std::uint32_t& h) {
        return gDriver && gDriver->ReadBack(bgra, w, h);
    });
    if (gDriver) gDriver->SetColorBufferExtension(native::SnapshotColorBufferExtension());
    // However main returns, the driver stops touching GL before the static windows are torn down after it (their buffers
    // delete textures; through a dead context that crashed at exit on NVIDIA).
    struct DetachAtReturn {
        ~DetachAtReturn() {
            native::InstallModelResources(nullptr);
            if (gDriver) gDriver->DetachContext();
        }
    } detachAtReturn;
    if (!gDriver) {
        const auto glText = [](GLenum name) { const auto* t = reinterpret_cast<const char*>(glGetString(name)); return std::string(t ? t : "?"); };
        return startFailed("Open City Builder needs OpenGL 3.3, and this computer's graphics driver offers " + glText(GL_VERSION) +
                           " (" + glText(GL_RENDERER) + ").\n\nInstall your graphics card's own driver. In a virtual machine, "
                           "turn on 3D acceleration for its display.");
    }
    gAudioWanted = interactive || std::getenv("SC4_AUDIO");
    Boot();
    native::SetLoadingScreenPresenter(&gLoadingPresenter);
    cRZKeyboard::SetKeyStateFunctions(&AsyncKeyState, &ToggleKeyState);
    // A modal dialog (RunModalLoop) keeps the windows painting: interactively the events go on being dispatched; a scenario
    // shows the dialog for 30 frames, writes work/shots/modal<N>.png and cancels it (the scenario cannot press its buttons).
    // The simulation does not tick under a dialog (the original holds a game pause around every one).
    native::SetActiveWinMgr(gMgr.get());
    gMgr->modalDialogs = shot.empty();
    gMgr->quitting = [] { return gQuit; };
    gMgr->modalPump = [interactive] {
        const platform::InputScope live(nullptr);   // the dialog's frames are not part of the event that opened it
        if (gMessages2) gMessages2->SendFree(true);
        if (platform::ToolEventQueue().Asks()) platform::ToolEventQueue().ShowAsked();   // port: asked just before another dialog came; not under its own
        native::HandleToolEvents();   // what a paint of the dialog's frames asked of the city
        LateReleases().Run();
        static int frame = 0, dialog = 0;
        // SC4_MODALCLOSE: a scripted run dispatches events under a dialog too, so its close click reaches the dialog
        static const bool modalClose = std::getenv("SC4_MODALCLOSE") != nullptr;
        if (interactive || modalClose) PumpEvents();
        Nap();
        PumpTimers();
        // The original's modal loop idles the framework, so the message servers and the sound services keep ticking under a
        // dialog: what a dialog posts is delivered while it is open (the Audio Options dialog's switches, sliders, Preview
        // and Stop reach the radio at once) and the radio goes on to its next song.
        native::TickAudio();
        if (!platform::CityLockData().asking) native::TickScriptServer();   // port: a tool of the simulation thread asks; a script goes on behind the answer
        if (gModalCloseReleasePending) { gModalCloseReleasePending = false; SDL_PushEvent(&gModalCloseRelease); }   // SC4_MODALCLOSE
        if (cSC4App* app = native::BootApplication()) {
            app->RunMessageServerPump(0, 64, 4);
            app->RunMessageServer2Pump(0, 64, 4);
            if (gMessages2) gMessages2->OnTick(16);
        }
        // the region map under the dialog: its backdrop redraws it every frame like Frame() does (the clouds keep drawing over it)
        const bool regionScreen = gAppWindow && gAppWindow->CurrentScreen() && gAppWindow->CurrentScreen()->GetID() == 0xea659793;
        if (regionScreen) InvalidateTree(gMgr->GetMainWindow());
        if (gAppWindow && gAppWindow->View3D()) InvalidateTree(gMgr->GetMainWindow());
        // A dialog pauses the simulation but not the animation (cSC4AutoGamePause(false, false, true, true)): the advisor
        // heads keep talking and the props keep moving under it.
        if (gAppWindow && gAppWindow->View3D() && native::StartAnimationTicks()) native::TickAnimation();
        gMgr->Pump();
        PrepareScene();
        PlotWindows();
        Present();
        // debug: SC4_MODALINPUT="FRAME:X:Y,..." clicks inside the dialog at those frames of it (FRAME:type:TEXT, FRAME:key:VK type,
        // FRAME:shot:NAME photographs it, FRAME:sdlclick:X:Y clicks through SDL's event path in window points); SC4_MODALFRAMES its length (30)
        if (!interactive) {
            // each item fires once: a dialog's own popup (a combo's list) runs a nested modal loop that re-enters this pump at
            // the same frame, and a re-posted click would land outside the popup
            static std::set<std::string> fired;
            // "N@FRAME:..." items fire only in the N-th dialog of the run (0-based) and count FRAME from that dialog's start
            static int lastOrdinal = -1, dialogFrame = 0;
            if (gMgr->modalCount != lastOrdinal) { lastOrdinal = gMgr->modalCount; dialogFrame = 0; std::printf("modal: dialog %d begins\n", lastOrdinal); }
            ++dialogFrame;
            // `situations accept [PNG]`: on the 20th frame of a situation dialog its picture is written and the dialog is
            // accepted through the situation manager's window procedure (no input is sent).
            std::string situationShot;
            if (dialogFrame == 20 && native::NativeSituationsAcceptDue(situationShot)) {
                if (!situationShot.empty()) WritePng(situationShot);
                native::NativeSituationsAccept();
            }
            if (const char* input = std::getenv("SC4_MODALINPUT")) {
                std::stringstream list(input);
                std::string entry;
                while (std::getline(list, entry, ',')) {
                    if (fired.count(entry)) continue;
                    std::string item = entry;
                    int current = frame + 1;   // plain items: the frame count since the last dialog that ran its full length
                    if (const std::size_t atSign = entry.find('@'); atSign != std::string::npos) {
                        if (std::atoi(entry.c_str()) != lastOrdinal) continue;
                        item = entry.substr(atSign + 1);
                        current = dialogFrame;
                    }
                    int at = -1, x = 0, y = 0;
                    char text[128] = {};
                    // "FRAME:type:TEXT" types the characters, "FRAME:key:VK" presses and releases one virtual key
                    if (std::sscanf(item.c_str(), "%d:type:%127[^,]", &at, text) == 2) {
                        if (at != current) continue;
                        fired.insert(entry);
                        for (const char* c = text; *c; ++c) gMgr->GZWinMsgPost_Keyboard(kGZMsgCharacter, std::uint32_t(*c), 0);
                        std::printf("modal input: type \"%s\" at frame %d\n", text, at);
                        continue;
                    }
                    if (std::sscanf(item.c_str(), "%d:shot:%127[^,]", &at, text) == 2) {   // FRAME:shot:NAME writes work/shots/NAME.png
                        if (at != current) continue;
                        fired.insert(entry);
                        WritePng(std::string("work/shots/") + text + ".png");
                        continue;
                    }
                    if (std::sscanf(item.c_str(), "%d:sdlclick:%d:%d", &at, &x, &y) == 3) {   // a real SDL left click in window points
                        if (at != current) continue;
                        fired.insert(entry);
                        SDL_Event e{};
                        e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = float(x); e.motion.y = float(y);
                        SDL_PushEvent(&e);
                        for (const SDL_EventType type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
                            SDL_Event b{};
                            b.type = type; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
                            b.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.clicks = 1; b.button.x = float(x); b.button.y = float(y);
                            SDL_PushEvent(&b);
                        }
                        PumpEvents();
                        std::printf("modal input: sdlclick %d,%d at frame %d\n", x, y, at);
                        continue;
                    }
                    if (std::sscanf(item.c_str(), "%d:tapid:%127[0-9a-fA-F]", &at, text) == 2) {   // FRAME:tapid:HEXID clicks that window's center
                        if (at != current) continue;
                        fired.insert(entry);
                        const std::uint32_t id = std::uint32_t(std::strtoul(text, nullptr, 16));
                        cIGZWin* w = FindShownWindow(gMgr->GetMainWindow(), id);
                        if (!w) {   // a script-built dialog's children are not all reached by EnumChildren: look the id up instead
                            w = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(id);
                            bool shown = w && w->IsVisible();
                            for (cIGZWin* p = w ? w->GetParentWin() : nullptr; p && shown; p = p->GetParentWin()) shown = p->IsVisible();
                            if (!shown) w = nullptr;
                        }
                        if (!w) { std::printf("modal input: tapid %08x not shown at frame %d\n", id, at); continue; }
                        cRZRect a = w->GetArea();
                        int wx = a.left, wy = a.top;
                        for (cIGZWin* p = w->GetParentWin(); p; p = p->GetParentWin()) { const cRZRect pa = p->GetArea(); wx += pa.left; wy += pa.top; }
                        // posted to the window manager like the plain FRAME:X:Y click (SDL events wait for the loop's end)
                        const int cx = wx + (a.right - a.left) / 2, cy = wy + (a.bottom - a.top) / 2;
                        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, cx, cy, 0);
                        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, cx, cy, 0);
                        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, cx, cy, 0);
                        std::printf("modal input: tapid %08x at frame %d\n", id, at);
                        continue;
                    }
                    if (std::sscanf(item.c_str(), "%d:key:%d", &at, &x) == 2) {
                        if (at != current) continue;
                        fired.insert(entry);
                        gMgr->GZWinMsgPost_Keyboard(kGZMsgKeyDown, std::uint32_t(x), 0);
                        if (x == 0x0d || x == 0x08 || x == 0x09 || x == 0x1b)   // the character the player's key path adds (HandleEvent)
                            gMgr->GZWinMsgPost_Keyboard(kGZMsgCharacter, std::uint32_t(x), 0);
                        gMgr->GZWinMsgPost_Keyboard(kGZMsgKeyUp, std::uint32_t(x), 0);
                        std::printf("modal input: key %d at frame %d\n", x, at);
                        continue;
                    }
                    if (std::sscanf(item.c_str(), "%d:%d:%d", &at, &x, &y) == 3 && at == current) {
                        fired.insert(entry);
                        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseMove, x, y, 0);
                        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseDownL, x, y, 0);
                        gMgr->GZWinMsgPost_Mouse(kGZMsgMouseUpL, x, y, 0);
                        std::printf("modal input: click %d,%d at frame %d\n", x, y, at);
                    }
                }
            }
        }
        const char* lengthText = std::getenv("SC4_MODALFRAMES");
        const int length = lengthText ? std::max(1, std::atoi(lengthText)) : 30;
        if (!interactive) ModalSweepStep();   // the 6n dialog sweep (scenario verb modalsweep)
        const bool sweeping = gModalSweep.Sweeping() && gMgr->ModalWindow() == gModalSweep.dialog;
        if (!interactive && !sweeping && ++frame >= length) {
            frame = 0;
            if (const char* tree = std::getenv("SC4_MODALTREE")) {   // debug: the window tree under the dialog's window id (hex), or "main"
                if (std::string(tree) == "main") DumpTree(gMgr->GetMainWindow(), 0, 8);
                else if (cIGZWin* w = gMgr->GetMainWindow()->GetChildWindowFromIDRecursive(std::uint32_t(std::strtoul(tree, nullptr, 16)))) DumpTree(w, 0, 6);
            }
            WritePng("work/shots/modal" + std::to_string(dialog++) + ".png");
            // SC4_MODALCLOSE=1 (the 6n press sweep): the dialog is ended as a player ends it, by a click on its Cancel or
            // Close button, so its own end code runs in the original's order (the advisor popup's EndDialog, then the
            // tracker's FocusView3D after RunPopup). Once per dialog; a dialog the click did not end is cancelled as below.
            static int closeClicked = -1;
            cIGZWin* modal = gMgr->ModalWindow();
            cIGZWin* button = nullptr;
            if (std::getenv("SC4_MODALCLOSE") && modal && closeClicked != gMgr->modalCount) {
                for (const char* wanted : {"Cancel", "Close"}) {
                    struct Find {
                        static cIGZWin* Run(cIGZWin* w, const std::string& caption) {
                            if (!w->IsVisible()) return nullptr;
                            void* raw = nullptr;
                            if (w->QueryInterface(gz::kGZIID_cIGZWinBtn, &raw)) {
                                static_cast<gz::cIGZWinBtn*>(raw)->Release();
                                if (caption == w->GetCaption().ToChar()) return w;
                            }
                            std::pair<const std::string*, cIGZWin*> ctx(&caption, nullptr);
                            w->EnumChildren(0x22ba0121, [](cIGZWin*, std::uint32_t, void* child, void* c) {
                                auto* x = static_cast<std::pair<const std::string*, cIGZWin*>*>(c);
                                if (!x->second) x->second = Run(static_cast<cIGZWin*>(child), *x->first);
                                return true;
                            }, &ctx);
                            return ctx.second;
                        }
                    };
                    if ((button = Find::Run(modal, wanted))) break;
                }
            }
            if (button) {
                closeClicked = gMgr->modalCount;
                cRZRect a = button->GetArea();
                int x = a.left, y = a.top;
                for (cIGZWin* p = button->GetParentWin(); p; p = p->GetParentWin()) { const cRZRect pa = p->GetArea(); x += pa.left; y += pa.top; }
                const float px = GameToWindowX(float(x + (a.right - a.left) / 2));
                const float py = GameToWindowY(float(y + (a.bottom - a.top) / 2));
                std::printf("modal: dialog %d closed with its %08x \"%s\" button\n", gMgr->modalCount, button->GetID(), button->GetCaption().ToChar());
                // the move and the press now, the release one modal frame later (as a hand clicks)
                SDL_Event e{};
                e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = SDL_GetWindowID(gWindow); e.motion.x = px; e.motion.y = py;
                SDL_PushEvent(&e);
                SDL_Event b{};
                b.type = SDL_EVENT_MOUSE_BUTTON_DOWN; b.button.windowID = SDL_GetWindowID(gWindow); b.button.button = SDL_BUTTON_LEFT;
                b.button.down = true; b.button.clicks = 1; b.button.x = px; b.button.y = py;
                SDL_PushEvent(&b);
                b.type = SDL_EVENT_MOUSE_BUTTON_UP; b.button.down = false; b.common.timestamp = 0;
                gModalCloseRelease = b;
                gModalCloseReleasePending = true;
            } else {
                gMgr->PostWinMessage(gz::kWinMgrMsgEndModal, 0, 0x80000001u, 0x80000001u);
            }
        }
    };
    if (const char* dump = std::getenv("SC4_DUMPRES")) {   // debug: "type,group,instance[,file]" writes one resource's bytes
        unsigned type = 0, group = 0, instance = 0;
        char file[256] = "resource.bin";
        std::sscanf(dump, "%x,%x,%x,%255s", &type, &group, &instance, file);
        std::vector<std::uint8_t> bytes;
        if (native::LoadResourceBytes(type, group, instance, bytes)) {
            std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
            std::printf("dump: %zu bytes -> %s\n", bytes.size(), file);
        } else {
            std::printf("dump: %08x %08x %08x not found\n", type, group, instance);
        }
    }
    // The simulation thread (built-in mod "simthread"): decided now the renderer is known, after the boot (its frames tick in the
    // frame). Each time the main thread takes the city lock the GL driver runs the texture work the thread queued: before it, and what
    // is left right after. However main returns, the worker is joined first (quit, platform::CityShutdownRelease; a second call does nothing).
    platform::SetCityReacquireHook(&CityLockReacquired, &RunUploads);
    native::StartSimThread(gUsingGL, [] {
        native::TickAutomata();
        PumpTimers(cRZCallbackTimer::kCity);
        TickGlyphs();
    });
    native::g_scriptLeaves = &LeaveCity;
    struct StopSimThreadAtReturn { ~StopSimThreadAtReturn() { platform::CityShutdownRelease(); } } stopSimThreadAtReturn;
    const InputTimesAtEnd inputTimes;   // SC4_PERFLOG: the summary, when the loop or the script has ended
    if (!native::VerifyRuntimeWiring(gDriver.get(), native::AudioRunning())) { std::fprintf(stderr, "boot halted: a required dependency is not wired\n"); return 3; }
    if (!scenario.empty()) {
        const native::ScriptRuns script;
        const int result = RunScenario(scenario);
        ReportUnsupportedDriverCalls();
        platform::CityShutdownRelease();   // R4: quit, the simulation thread joined
        if (!native::ShutdownApplication()) CloseWindows();
        native::AudioPreAppShutdown();   // as the interactive exit: no audio thread may outlive main
        LeakCheckAtExit();
        return result;
    }

    if (!shot.empty()) {
        const native::ScriptRuns script;
        const int n = frames > 0 ? frames : 120;
        { const native::ScriptFrames free; for (int i = 0; i < n; ++i) { Frame(); Nap(); } }
        if (const char* click = std::getenv("SC4_CLICK")) {   // "x,y": a synthetic double click after the frames
            int cx = 0, cy = 0;
            std::sscanf(click, "%d,%d", &cx, &cy);
            const native::ScriptFrames free;
            DoubleClick(cx, cy);
        }
        if (const char* script = std::getenv("SC4_INPUT")) RunInputScript(script);
        if (std::getenv("SC4_DEBUG")) {
            cIGZWin* desktop = gMgr->GetMainWindow();
            if (std::getenv("SC4_TREE")) DumpTree(desktop, 0, std::atoi(std::getenv("SC4_TREE")));
            std::printf("debug: desktop children=%u visible=%d draws=%u programs=%u\n", desktop->GetChildCount(), desktop->IsVisible(), gDriver->DrawCalls(), gDriver->PipelineCount());
            for (auto& kv : gDriver->UnsupportedCalls()) std::printf("debug: unsupported %s x%d\n", kv.first.c_str(), kv.second);
        }
        WritePng(shot);
        platform::CityShutdownRelease();
        if (!native::ShutdownApplication()) CloseWindows();
        native::AudioPreAppShutdown();
        LeakCheckAtExit();
        return 0;
    }
    for (int n = 0; !gQuit;) {
        PumpEvents();
        Frame(true);
        Present();
        if (frames > 0 && ++n >= frames) break;
    }
    ReportUnsupportedDriverCalls();
    platform::CityShutdownRelease();
    // the framework's orderly shutdown (the city closed, the preferences saved, every service shut down) while the
    // windows, the GL context and the audio output still exist; the windows are only cleared here without it
    if (!native::ShutdownApplication()) CloseWindows();
    native::AudioPreAppShutdown();   // the sound services and the output: its voices are SDL audio streams, they go before SDL_Quit
    native::InstallModelResources(nullptr);
    if (gDriver) gDriver->DetachContext();
    if (context) SDL_GL_DestroyContext(context);
    SDL_DestroyWindow(gWindow);
    SDL_Quit();
    LeakCheckAtExit();
    return 0;
}
