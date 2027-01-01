#include "sc4/VideoPreferencesWinProc.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "gz/WinBtn.h"
#include "gz/WinCombo.h"
#include "rz/cRZString.h"
#include "sc4/DialogWinProcs.h"

namespace sc4 {

namespace {
constexpr std::uint32_t kDialogInstance = 0x8a7e052f, kDialogWindowId = 0x2a57cb82;
constexpr std::uint32_t kNoticePage = 0x2a57cb83, kOptionsPage = 0x2a57cb84;
constexpr std::uint32_t kAccept = 0xea57da59, kNoticeAccept = 0xea57da6f, kCancel = 0x6a57da48, kDefaults = 0xea5e99d9;
constexpr std::uint32_t kBtnActivated = 0x287259f6, kMessagePreferencesChanged = 0x231bbf91;
constexpr std::uint32_t kWinFlagKeepFocus = 0x1000, kWinFlagVisible = 1, kEndDialogCode = 0xf;
constexpr std::size_t kBlock = 0xf0c, kBlockSize = 0x20;   // SC4VideoPreferences in the preference blob

bool g_displayed = false;
VideoPreferencesServices g_services;

// The Low / Medium / High rows and the other radio groups: the byte (absolute offset) and the value of each button.
struct Choice { std::uint32_t id; std::size_t offset; std::uint32_t value; };
constexpr Choice kChoices[] = {
    {0x6a57da49, 0xf0d, 1}, {0x6a57da4a, 0xf0d, 2}, {0x6a57da4b, 0xf0d, 3},        // visual effects
    {0x6a57da4c, 0xf0e, 1}, {0x6a57da4d, 0xf0e, 2}, {0x6a57da4e, 0xf0e, 3},        // cars / sims
    {0x6a57da4f, 0xf0f, 1}, {0x6a57da50, 0xf0f, 2}, {0x6a57da51, 0xf0f, 3},        // shadows
    {0xab81ded5, 0xf28, 1}, {0xab81ded6, 0xf28, 2}, {0xab81ded7, 0xf28, 3},        // building draw speed
    {0x0b85cf92, 0xf10, 1}, {0x2b85cf9f, 0xf10, 2}, {0x2b85cfaa, 0xf10, 3},        // texture quality
    {0x2ab6c373, 0xf16, 1}, {0x2ab6c374, 0xf16, 2}, {0x2ab6c375, 0xf16, 3},        // city detail
    {0x2ab6c376, 0xf24, 16}, {0x2ab6c377, 0xf24, 32},                              // colour quality (a u32)
    {0x6a57da57, 0xf13, 1}, {0x6a57da58, 0xf13, 0},                                // renderer: hardware, software
};
// The resolution buttons (+0xf1c width, +0xf20 height, u32 each): the host's choices 0..3.
constexpr std::uint32_t kResolutionIds[4] = {0x6a57da5a, 0x6a57da5b, 0x6a57da5c, 0x6a57da5d};
bool ResolutionAt(int index, std::uint32_t& width, std::uint32_t& height) {
    int w = 0, h = 0;
    if (!g_services.resolution || !g_services.resolution(index, w, h)) return false;
    width = static_cast<std::uint32_t>(w);
    height = static_cast<std::uint32_t>(h);
    return true;
}
// The check boxes: on = 1.
struct Check { std::uint32_t id; std::size_t offset; };
constexpr Check kChecks[] = {{0x6a57da54, 0xf11}, {0x6a57da55, 0xf12}, {0x6a57da60, 0xf14}, {0x6a57da56, 0xf15}, {0x0a8b7e00, 0xf18}};
// The settings that only take effect at the next start (the dialog's notice says so).
constexpr std::size_t kRestartFields[] = {0xf13, 0xf14, 0xf15, 0xf16, 0xf1c, 0xf20, 0xf24};


std::uint32_t Read(const std::uint8_t* p, std::size_t at, bool wide) {
    if (!wide) return p[at];
    std::uint32_t v = 0;
    std::memcpy(&v, p + at, 4);
    return v;
}
void Write(std::uint8_t* p, std::size_t at, bool wide, std::uint32_t v) {
    if (!wide) p[at] = static_cast<std::uint8_t>(v);
    else std::memcpy(p + at, &v, 4);
}
bool Wide(std::size_t at) { return at == 0xf24 || at == 0xf1c || at == 0xf20; }

gz::cIGZWinBtn* Button(cIGZWin* window, std::uint32_t id) {
    gz::cIGZWinBtn* out = nullptr;
    if (!window || !window->GetChildAsRecursive(id, gz::kGZIID_cIGZWinBtn, reinterpret_cast<void**>(&out)) || !out) return nullptr;
    out->Release();   // borrowed: the window keeps it
    return out;
}
void SetOn(cIGZWin* window, std::uint32_t id, bool on) {
    if (gz::cIGZWinBtn* button = Button(window, id)) on ? button->ToggleOn() : button->ToggleOff();
}
bool IsOn(cIGZWin* window, std::uint32_t id) {
    gz::cIGZWinBtn* button = Button(window, id);
    return button && button->IsOn();
}
gz::cIGZWinCombo* Combo(cIGZWin* window, std::uint32_t id) {
    gz::cIGZWinCombo* out = nullptr;
    if (!window || !window->GetChildAsRecursive(id, gz::kGZIID_cIGZWinCombo, reinterpret_cast<void**>(&out)) || !out) return nullptr;
    out->Release();   // borrowed: the window keeps it
    return out;
}
constexpr std::uint32_t kWinFlagEnabled = 2;
}  // namespace

VideoPreferencesServices& GetVideoPreferencesServices() { return g_services; }
bool cSC4VideoPreferencesWinProc::Displayed() { return g_displayed; }

bool cSC4VideoPreferencesWinProc::QueryInterface(std::uint32_t iid, void** out) {
    if (iid != 1 && iid != 0x22e85d8e) return false;
    *out = this;
    AddRef();
    return true;
}

std::uint32_t cSC4VideoPreferencesWinProc::Release() {
    if (refCount_ > 1) return --refCount_;
    if (dialog_) dialog_->Release();
    delete this;
    return 0;
}

bool cSC4VideoPreferencesWinProc::ShowDialog() {
    if (g_displayed) return false;
    if (dialog_) {
        gz::cIGZWinGen* old = dialog_;
        dialog_ = nullptr;
        old->Release();
    }
    const cGZPersistResourceKey key{0, kUIScriptGroup, kDialogInstance};
    if (!SC4CreateWindowFromScript(key, nullptr, kDialogWindowId, gz::kGZIID_cIGZWinGen, reinterpret_cast<void**>(&dialog_)) || !dialog_)
        return false;
    g_displayed = true;
    cIGZWin* window = dialog_->AsIGZWin();
    if (cIGZWin* parent = window->GetParentWin()) {   // the dialog covers its parent (the original: 640 x 480 without one)
        window->SetW(parent->GetW());
        window->SetH(parent->GetH());
    }
    dialog_->SetWinProc(this);
    SetButtonsBasedOnPreferences();
    for (const Choice& c : kChoices) if (cIGZWin* w = window->GetChildWindowFromIDRecursive(c.id)) w->SetNotificationTarget(window);
    for (int i = 0; i < 4; ++i) {
        cIGZWin* w = window->GetChildWindowFromIDRecursive(kResolutionIds[i]);
        std::uint32_t width = 0, height = 0;
        if (!w) continue;
        w->SetNotificationTarget(window);
        if (!ResolutionAt(i, width, height)) w->SetFlag(kWinFlagVisible, false);   // no such choice for this window
    }
    for (const Check& c : kChecks) if (cIGZWin* w = window->GetChildWindowFromIDRecursive(c.id)) w->SetNotificationTarget(window);
    for (std::uint32_t id : {kAccept, kNoticeAccept, kCancel, kDefaults})
        if (cIGZWin* w = window->GetChildWindowFromIDRecursive(id)) w->SetNotificationTarget(window);
    // Colour quality: the native renderer is always 32-bit, and the script control blanks these labels (the colour depth
    // resource strings, as the original does), so the two buttons are hidden.
    for (std::uint32_t id : {0x2ab6c376u, 0x2ab6c377u}) if (cIGZWin* w = window->GetChildWindowFromIDRecursive(id)) w->SetFlag(kWinFlagVisible, false);
    SetDisplayControls();
    if (cIGZWin* w = window->GetChildWindowFromIDRecursive(kRendererOpenGLId)) w->SetNotificationTarget(window);
    effects_ = -1;
    if (g_services.viewEffects && g_services.applyViewEffects && window->GetChildWindowFromIDRecursive(kEffectIds[4])) {
        effects_ = g_services.viewEffects();
        for (int i = 0; i < 5; ++i) {
            SetOn(window, kEffectIds[i], (effects_ >> i) & 1);
            if (cIGZWin* w = window->GetChildWindowFromIDRecursive(kEffectIds[i])) w->SetNotificationTarget(window);
        }
        if (!g_services.antiAliasingOffered || !g_services.antiAliasingOffered())
            for (std::uint32_t id : {kEffectIds[4], kEffectLabelIds[4]}) if (cIGZWin* w = window->GetChildWindowFromIDRecursive(id)) w->SetFlag(kWinFlagVisible, false);
        if (std::getenv("SC4_DEBUG")) std::printf("graphic options: effects %d\n", effects_);
    }
    look_ = -1;
    if (g_services.look && g_services.applyLook && window->GetChildWindowFromIDRecursive(kLookIds[1])) {
        look_ = g_services.look();
        for (int i = 0; i < kLookCount; ++i) {
            SetOn(window, kLookIds[i], i == look_);
            if (cIGZWin* w = window->GetChildWindowFromIDRecursive(kLookIds[i])) w->SetNotificationTarget(window);
        }
    }
    if (cIGZWin* notice = window->GetChildWindowFromIDRecursive(kNoticePage)) notice->SetFlag(kWinFlagVisible, false);
    if (cIGZWin* options = window->GetChildWindowFromIDRecursive(kOptionsPage)) options->SetFlag(kWinFlagVisible, true);
    return true;
}

// The Display group: the host's sizes in the combo, the running mode's button on. Without the host's hooks (or without the
// group in the script) its controls are hidden and Accept leaves the window alone.
void cSC4VideoPreferencesWinProc::SetDisplayControls() {
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    displayMode_ = displaySize_ = -1;
    if (!window) return;
    const bool offered = g_services.fullscreenSize && g_services.displayMode && g_services.applyDisplay &&
                         window->GetChildWindowFromIDRecursive(kDisplayModeIds[2]) && Combo(window, kDisplaySizeComboId);
    std::vector<std::uint32_t> ids = {kDisplayHeadingId, kDisplaySizeComboId};
    ids.insert(ids.end(), std::begin(kDisplayModeIds), std::end(kDisplayModeIds));
    ids.insert(ids.end(), std::begin(kDisplayLabelIds), std::end(kDisplayLabelIds));
    for (std::uint32_t id : ids) if (cIGZWin* w = window->GetChildWindowFromIDRecursive(id)) w->SetFlag(kWinFlagVisible, offered);
    if (!offered) return;
    for (std::uint32_t id : kDisplayModeIds) if (cIGZWin* w = window->GetChildWindowFromIDRecursive(id)) w->SetNotificationTarget(window);
    gz::cIGZWinCombo* combo = Combo(window, kDisplaySizeComboId);
    combo->AsIGZWin()->SetNotificationTarget(window);   // a size picked: Fullscreen
    combo->SetEditable(false);
    combo->RemoveAllStrings();
    std::string caption;
    int count = 0;
    for (; g_services.fullscreenSize(count, caption); ++count) combo->InsertString(cRZString(caption.c_str()), count);
    displayMode_ = g_services.displayMode(displaySize_);
    if (displayMode_ < 0 || displayMode_ > 2) displayMode_ = 0;
    if (displaySize_ < 0 || displaySize_ >= count) displaySize_ = count > 0 ? 0 : -1;
    if (displaySize_ >= 0) combo->SetSelection(displaySize_, false);
    SelectDisplayMode(count > 0 || displayMode_ != 2 ? displayMode_ : 1);
    if (count == 0)   // no size to offer: Fullscreen and the list cannot be chosen
        for (std::uint32_t id : {kDisplayModeIds[2], kDisplaySizeComboId})
            if (cIGZWin* w = window->GetChildWindowFromIDRecursive(id)) w->SetFlag(kWinFlagEnabled, false);
    if (std::getenv("SC4_DEBUG")) std::printf("graphic options: display mode %d, %d fullscreen sizes, size %d\n", displayMode_, count, displaySize_);
}

void cSC4VideoPreferencesWinProc::SelectDisplayMode(int mode) {
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    if (!window) return;
    for (int i = 0; i < 3; ++i) SetOn(window, kDisplayModeIds[i], i == mode);
}

bool cSC4VideoPreferencesWinProc::RendererOffered() const {
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    return window && g_services.renderer && g_services.applyRenderer && window->GetChildWindowFromIDRecursive(kRendererOpenGLId);
}

// The buttons from the block (Mac i386 0x002c0a86); remembers the block for the restart test.
void cSC4VideoPreferencesWinProc::SetButtonsBasedOnPreferences() {
    const std::uint8_t* p = g_services.preferences ? g_services.preferences() : nullptr;
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    if (!p || !window) return;
    std::memcpy(opened_, p + kBlock, kBlockSize);
    for (const Choice& c : kChoices) SetOn(window, c.id, Read(p, c.offset, Wide(c.offset)) == c.value);
    for (const Check& c : kChecks) SetOn(window, c.id, p[c.offset] != 0);
    renderer_ = 0;
    if (RendererOffered()) {   // the hardware renderer: Vulkan (the original Hardware button) or OpenGL
        renderer_ = g_services.renderer() == 1 ? 1 : 2;
        const bool hardware = p[0xf13] == 1;
        SetOn(window, 0x6a57da57, hardware && renderer_ == 2);
        SetOn(window, kRendererOpenGLId, hardware && renderer_ == 1);
        if (std::getenv("SC4_DEBUG")) std::printf("graphic options: renderer %s\n", !hardware ? "software" : renderer_ == 1 ? "opengl" : "vulkan");
    }
    const std::uint32_t running = g_services.currentHeight ? static_cast<std::uint32_t>(g_services.currentHeight()) : Read(p, 0xf20, true);
    for (int i = 0; i < 4; ++i) {   // the choice the game runs at now
        std::uint32_t width = 0, height = 0;
        const bool on = ResolutionAt(i, width, height) && height == running;
        SetOn(window, kResolutionIds[i], on);
        if (on && std::getenv("SC4_DEBUG")) std::printf("graphic options: resolution %ux%u checked\n", width, height);
    }
}

// The block from the buttons (Mac i386 0x002bfd7c); notes whether a next-start setting changed.
void cSC4VideoPreferencesWinProc::SetPreferenceOptions() {
    std::uint8_t* p = g_services.preferences ? g_services.preferences() : nullptr;
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    if (!p || !window) return;
    for (const Choice& c : kChoices) if (IsOn(window, c.id)) Write(p, c.offset, Wide(c.offset), c.value);
    if (renderer_ && IsOn(window, kRendererOpenGLId)) p[0xf13] = 1;   // OpenGL is the hardware renderer too
    for (const Check& c : kChecks) p[c.offset] = IsOn(window, c.id) ? 1 : 0;
    for (int i = 0; i < 4; ++i) {
        std::uint32_t width = 0, height = 0;
        if (IsOn(window, kResolutionIds[i]) && ResolutionAt(i, width, height)) { Write(p, 0xf1c, true, width); Write(p, 0xf20, true, height); }
    }
    restartNeeded_ = false;
    for (std::size_t at : kRestartFields)
        if (Read(p, at, Wide(at)) != Read(opened_, at - kBlock, Wide(at))) restartNeeded_ = true;
    if (renderer_ && (IsOn(window, kRendererOpenGLId) ? 1 : IsOn(window, 0x6a57da57) ? 2 : renderer_) != renderer_) restartNeeded_ = true;
    if (look_ >= 0 && !IsOn(window, kLookIds[look_])) restartNeeded_ = true;
    if (restartNeeded_) p[kBlock] = 1;   // the original's "changed" byte (+0xf0c) when the renderer switches
}

// Saves, applies, tells everyone and closes (the Accept tail of HandleControlMessage).
void cSC4VideoPreferencesWinProc::Finish() {
    std::uint8_t* p = g_services.preferences ? g_services.preferences() : nullptr;
    // the Display group switches the window at once (a host setting: the preference blob does not hold it)
    if (cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr; window && displayMode_ >= 0 && g_services.applyDisplay) {
        int mode = displayMode_;
        for (int i = 0; i < 3; ++i) if (IsOn(window, kDisplayModeIds[i])) mode = i;
        const gz::cIGZWinCombo* combo = Combo(window, kDisplaySizeComboId);
        const int size = combo ? combo->GetSelection() : -1;
        if (mode != displayMode_ || (mode == 2 && size != displaySize_)) g_services.applyDisplay(mode, size);
    }
    // the hardware renderer chosen, kept by the host for the next start
    if (cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr; window && renderer_) {
        const int chosen = IsOn(window, kRendererOpenGLId) ? 1 : IsOn(window, 0x6a57da57) ? 2 : 0;
        if (chosen && chosen != renderer_) g_services.applyRenderer(chosen);
    }
    if (cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr; window && look_ >= 0)
        for (int i = 0; i < kLookCount; ++i) if (i != look_ && IsOn(window, kLookIds[i])) g_services.applyLook(i);
    // the effects, at once (they change no preference of the original)
    if (cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr; window && effects_ >= 0) {
        int bits = 0;
        for (int i = 0; i < 5; ++i) if (IsOn(window, kEffectIds[i])) bits |= 1 << i;
        if (bits != effects_) g_services.applyViewEffects(bits);
        if (std::getenv("SC4_DEBUG")) std::printf("graphic options: effects %d accepted\n", bits);
    }
    if (g_services.savePreferences) g_services.savePreferences();
    if (p && g_services.applyVideo) g_services.applyVideo(p + kBlock);
    if (g_services.postMessage) g_services.postMessage(kMessagePreferencesChanged);
    EndDialog();
}

bool cSC4VideoPreferencesWinProc::HandleControlMessage(std::uint32_t id) {   // Mac i386 0x002c24b8
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    if (!window) return true;
    if (std::getenv("SC4_DEBUG")) std::printf("graphic options: control %08x\n", id);
    if (id == kCancel) { EndDialog(); return true; }
    if (id == kNoticeAccept) { Finish(); return true; }
    if (id == kDefaults) {
        std::uint8_t* p = g_services.preferences ? g_services.preferences() : nullptr;
        if (p && g_services.automaticVideo) {
            std::uint8_t saved[kBlockSize];
            std::memcpy(saved, opened_, kBlockSize);
            g_services.automaticVideo(p + kBlock);
            SetButtonsBasedOnPreferences();
            std::memcpy(opened_, saved, kBlockSize);   // the restart test still compares with the block the dialog opened on
        }
        return true;
    }
    if (id == kAccept) {
        SetPreferenceOptions();
        if (restartNeeded_) {   // the notice first: its Accept finishes
            if (cIGZWin* options = window->GetChildWindowFromIDRecursive(kOptionsPage)) options->SetFlag(kWinFlagVisible, false);
            if (cIGZWin* notice = window->GetChildWindowFromIDRecursive(kNoticePage)) notice->SetFlag(kWinFlagVisible, true);
            return true;
        }
        Finish();
        return true;
    }
    // a radio button: it on, the rest of its group off
    auto group = [&](std::size_t offset) {
        for (const Choice& c : kChoices) if (c.offset == offset) SetOn(window, c.id, c.id == id);
    };
    if (id == kRendererOpenGLId) {   // the renderer group's third button
        group(0xf13);
        SetOn(window, kRendererOpenGLId, true);
        return true;
    }
    for (const Choice& c : kChoices)
        if (c.id == id) {
            group(c.offset);
            if (c.offset == 0xf13) SetOn(window, kRendererOpenGLId, false);
            return true;
        }
    for (int i = 0; i < 3; ++i) if (kDisplayModeIds[i] == id) { SelectDisplayMode(i); return true; }
    if (std::find(std::begin(kLookIds), std::end(kLookIds), id) != std::end(kLookIds)) {
        for (std::uint32_t look : kLookIds) SetOn(window, look, look == id);
        return true;
    }
    for (std::uint32_t resolutionId : kResolutionIds)
        if (resolutionId == id) {
            for (std::uint32_t other : kResolutionIds) SetOn(window, other, other == id);
            return true;
        }
    return true;   // the check boxes toggle themselves
}

bool cSC4VideoPreferencesWinProc::DoWinProcMessage(cIGZWin* window, cGZMessage& message) {
    if (!dialog_ || window != dialog_->AsIGZWin() || !window->IsVisible()) return false;
    if (message.type == kGZMsgKeyDown && message.param1 == 0x1b) { HandleControlMessage(kCancel); return true; }
    if (message.type == kGZMsgCommand && static_cast<std::uint32_t>(message.param1) == gz::kComboChanged &&
        static_cast<std::uint32_t>(message.param2) == kDisplaySizeComboId) {   // the size list stays usable in every mode:
        SelectDisplayMode(2);                                                   // picking a size chooses Fullscreen
        if (std::getenv("SC4_DEBUG")) std::printf("graphic options: size %d picked: fullscreen\n", Combo(window, kDisplaySizeComboId)->GetSelection());
        return true;
    }
    if (message.type != kGZMsgCommand || static_cast<std::uint32_t>(message.param1) != kBtnActivated) return false;
    HandleControlMessage(static_cast<std::uint32_t>(message.param2));
    return true;
}

bool cSC4VideoPreferencesWinProc::DoModalWin() {
    VideoPreferencesServices& s = g_services;
    cIGZWinMgr* manager = s.windowManager ? s.windowManager() : nullptr;
    cIGZWin* window = dialog_ ? dialog_->AsIGZWin() : nullptr;
    if (!manager || !window) return false;
    if (s.gamePause) s.gamePause(true);
    cIGZWin* previousFocus = manager->GZGetFocus();
    window->AddRef();
    manager->GZSetFocus(window);
    manager->RunPopup(window);
    if (manager->IsWindowValid(previousFocus)) manager->GZSetFocus(previousFocus);
    EndDialog();
    window->Release();
    if (s.gamePause) s.gamePause(false);
    return true;
}

void cSC4VideoPreferencesWinProc::EndDialog() {
    if (!g_displayed) return;
    AddRef();
    if (dialog_) {
        cIGZWin* window = dialog_->AsIGZWin();
        if (cIGZWinMgr* manager = window->GetWindowManager()) {
            if (window->GetFlag(kWinFlagKeepFocus)) manager->EndDialog(kEndDialogCode, window, 1);
            manager->DestroyWindow(window);
        }
        gz::cIGZWinGen* dialog = dialog_;
        dialog_ = nullptr;
        dialog->Release();
    }
    g_displayed = false;
    Release();
}

}  // namespace sc4
