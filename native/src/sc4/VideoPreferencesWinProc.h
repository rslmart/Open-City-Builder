// cSC4VideoPreferencesWinProc — the "Graphic Options" dialog (13 functions; Mac i386 0x002bfa30..0x002c42f8, written from
// that decompilation, not byte-matched). Script {0, 0x96a006b0, 0x8a7e052f} (_sVideoWindowInfo), window id 0x2a57cb82; its
// two pages are 0x2a57cb84 (the options) and 0x2a57cb83 (the restart notice).
//
// The controls edit the SC4VideoPreferences block of the preference blob (+0xf0c, 0x20 bytes): Low / Medium / High rows
// (values 1..3) for visual effects +0xf0d, cars / sims +0xf0e, shadows +0xf0f, texture quality +0xf10, city detail +0xf16
// and building draw speed +0xf28; check boxes clouds / fog +0xf11, waves +0xf12, colour cursor +0xf14, UI translucency
// +0xf15, variable speed automata +0xf18; renderer +0xf13 (1 hardware), resolution +0xf1c / +0xf20, colour depth +0xf24.
// The resolution buttons offer the host's four choices (their labels come from the same list, LegacyControl's
// resolution captions); the original's fixed 800x600..1600x1200 do not fit modern windows.
// Accept writes the block, saves the preferences and has the application apply it (cISC4App::ApplyVideoPreferences);
// when a setting that only takes effect at the next start changed (renderer, resolution, colour depth, city detail, UI
// translucency, colour cursor), the restart notice page shows first and its own Accept finishes. Default Settings loads
// the application's automatic choice (GetAutoVideoPreferences). Cancel leaves the preferences alone.
// Port addition: a Display group where the hidden Color Quality buttons were (the renderer is always 32-bit): Windowed,
// Borderless fullscreen or Fullscreen with the display's sizes in a combo, switched at once on Accept, kept by the host.
// Port addition (phase 20): the Renderer group's Hardware row is Vulkan and an OpenGL row joins it; both are the hardware
// renderer (+0xf13 = 1), the host keeps which one for the next start.
// Port addition (phase 21): an Effects group under them (the page grows by its height): the built-in visual effects as check boxes,
// applied at once on Accept and kept by the host.
#pragma once
#include "platform/Hook.h"
#include <cstdint>
#include <functional>
#include <string>

#include "gz/WinGen.h"
#include "gz/WinProc.h"

namespace sc4 {

struct VideoPreferencesServices {
    platform::Hook<"VideoPreferencesServices::windowManager", cIGZWinMgr*()> windowManager;
    platform::Hook<"VideoPreferencesServices::preferences", std::uint8_t*()> preferences;                 // SL::spPreferences (the 0x1734-byte blob)
    platform::Hook<"VideoPreferencesServices::savePreferences", void()> savePreferences;                      // cISC4App::SavePreferences
    platform::Hook<"VideoPreferencesServices::applyVideo", void(std::uint8_t* block)> applyVideo;        // cISC4App::ApplyVideoPreferences(blob + 0xf0c)
    platform::Hook<"VideoPreferencesServices::automaticVideo", void(std::uint8_t* block)> automaticVideo;    // cISC4App::GetAutoVideoPreferences(blob + 0xf0c)
    platform::Hook<"VideoPreferencesServices::postMessage", void(std::uint32_t type)> postMessage;        // SL::spMS2->MessagePost
    platform::Hook<"VideoPreferencesServices::gamePause", void(bool begin)> gamePause;
    // The resolution buttons: choice 0..3 (false when there is none) and the resolution running now (preselected).
    platform::Hook<"VideoPreferencesServices::resolution", bool(int index, int& width, int& height)> resolution;
    platform::Hook<"VideoPreferencesServices::currentHeight", int()> currentHeight;
    // The Display group (a port addition): the display's fullscreen sizes 0..n as captions ("1920x1080 60 Hz"), the mode the
    // window runs in now (0 windowed, 1 borderless fullscreen, 2 fullscreen) with its size's index (-1 = none), and the
    // switch, made at once on Accept. Unset: the group stays hidden.
    platform::Hook<"VideoPreferencesServices::fullscreenSize", bool(int index, std::string& caption)> fullscreenSize;
    platform::Hook<"VideoPreferencesServices::displayMode", int(int& sizeIndex)> displayMode;
    platform::Hook<"VideoPreferencesServices::applyDisplay", void(int mode, int sizeIndex)> applyDisplay;
    // The Renderer group's hardware choices (a port addition, phase 20): the original Hardware row is Vulkan, a row copied from
    // it is OpenGL, Software stays. `renderer` answers the choice to show (1 OpenGL, 2 Vulkan: the saved one, or the renderer
    // running when none was saved); `applyRenderer` keeps a new one for the next start. Unset: the original two rows.
    platform::Hook<"VideoPreferencesServices::renderer", int()> renderer;
    platform::Hook<"VideoPreferencesServices::applyRenderer", void(int choice)> applyRenderer;
    // The Effects group (a port addition, phase 21): the built-in visual effects on now (bits 1 ambient occlusion, 2 sharpening,
    // 4 color grading, 8 bloom, 16 anti-aliasing) and the change, applied at once on Accept and kept. Unset: the group is not there.
    platform::Hook<"VideoPreferencesServices::viewEffects", int()> viewEffects;
    platform::Hook<"VideoPreferencesServices::applyViewEffects", void(int bits)> applyViewEffects;
    // The Interface row (a port addition): the look chosen for the next start (0 Original, 1 Faithful) and a new choice.
    platform::Hook<"VideoPreferencesServices::look", int()> look;
    platform::Hook<"VideoPreferencesServices::applyLook", void(int look)> applyLook;
    // Whether the renderer running can smooth outlines. Unset or false: the Anti-Aliasing check box is hidden.
    platform::Hook<"VideoPreferencesServices::antiAliasingOffered", bool()> antiAliasingOffered;
};
// The Display group's controls (port ids in the Graphic Options script, laid out by the host's script patch).
constexpr std::uint32_t kDisplayHeadingId = 0x4f43b500;
constexpr std::uint32_t kDisplayModeIds[3] = {0x4f43b501, 0x4f43b502, 0x4f43b503};     // the radio buttons
constexpr std::uint32_t kDisplayLabelIds[3] = {0x4f43b504, 0x4f43b505, 0x4f43b506};    // their captions
constexpr std::uint32_t kDisplaySizeComboId = 0x4f43b507;
// The Renderer group's OpenGL row (its radio button and caption) and the Hardware row's caption, re-captioned Vulkan.
constexpr std::uint32_t kRendererOpenGLId = 0x4f43b508, kRendererOpenGLLabelId = 0x4f43b509, kRendererVulkanLabelId = 0x4f43b50a;
// The Effects group: its heading and the check boxes with their captions (ambient occlusion, sharpening, color grading, bloom,
// anti-aliasing).
constexpr std::uint32_t kEffectsHeadingId = 0x4f43b510;
constexpr std::uint32_t kEffectIds[5] = {0x4f43b511, 0x4f43b512, 0x4f43b513, 0x4f43b514, 0x4f43b519};
constexpr std::uint32_t kEffectLabelIds[5] = {0x4f43b515, 0x4f43b516, 0x4f43b517, 0x4f43b518, 0x4f43b51a};
// The Interface row: its caption, the radio buttons (Original, Faithful, Modern) and their captions.
constexpr std::uint32_t kLookHeadingId = 0x4f43b520;
constexpr int kLookCount = 3;
constexpr std::uint32_t kLookIds[kLookCount] = {0x4f43b521, 0x4f43b522, 0x4f43b525};
constexpr std::uint32_t kLookLabelIds[kLookCount] = {0x4f43b523, 0x4f43b524, 0x4f43b526};
VideoPreferencesServices& GetVideoPreferencesServices();

class cSC4VideoPreferencesWinProc final : public gz::cIGZWinProc {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override { return ++refCount_; }
    std::uint32_t Release() override;
    bool DoWinProcMessage(cIGZWin* window, cGZMessage& message) override;

    bool ShowDialog();                                           // false when the script did not load or it is already up
    bool DoModalWin();
    void EndDialog();
    static bool Displayed();

private:
    void SetButtonsBasedOnPreferences();
    void SetPreferenceOptions();
    bool HandleControlMessage(std::uint32_t id);
    void Finish();
    void SetDisplayControls();                                   // the Display group from the host (ShowDialog)
    void SelectDisplayMode(int mode);                            // its radio buttons (a size picked in the list: Fullscreen)
    bool RendererOffered() const;                                // the OpenGL row is there and the host answers the choice

    std::uint32_t refCount_ = 0;
    gz::cIGZWinGen* dialog_ = nullptr;
    std::uint8_t opened_[0x20] = {};                             // the block as the dialog found it (the restart test)
    bool restartNeeded_ = false;
    int displayMode_ = -1, displaySize_ = -1;                    // as the dialog opened (-1: no Display group)
    int renderer_ = 0;                                           // the hardware choice shown as the dialog opened (0: no OpenGL row)
    int effects_ = -1;                                           // the effects on as the dialog opened (-1: no Effects group)
    int look_ = -1;                                              // the look chosen as the dialog opened (-1: no Interface row)
};

}  // namespace sc4
