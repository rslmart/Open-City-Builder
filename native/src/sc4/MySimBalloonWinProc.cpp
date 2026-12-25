#include "sc4/MySimBalloonWinProc.h"

#include <algorithm>

#include "gz/WinGen.h"
#include "rz/cRZMessage2Standard.h"
#include "platform/LiveCount.h"
#include "platform/ToolEvents.h"

namespace sc4 {

namespace {
IMySimBalloonHost* g_host = nullptr;
constexpr std::uint32_t kGZIID_cIGZMessageTarget2Local = 0x452294aa;
constexpr std::uint32_t kBalloonAdviceShowing = 2;   // cISC4MySimBalloonAdvice status: on screen now
constexpr std::uint32_t kBalloonAdviceShown = 4;     // cISC4MySimBalloonAdvice status: was shown (or had no icon)

// The float -> unsigned conversion the original uses for the sound position (values below zero were clamped first).
int ToUnsigned(float value) { return static_cast<int>(static_cast<std::uint32_t>(value)); }
}  // namespace

IMySimBalloonHost* MySimBalloonHost() { return g_host; }
void SetMySimBalloonHost(IMySimBalloonHost* host) { g_host = host; }

cSC4MySimBalloonWinProc::cSC4MySimBalloonWinProc(cISC4MySim* sim) : sim_(sim) {
    if (sim_) sim_->AddRef();
    stop_balloon_sound(true);
    OCB_LIVE_INC("cSC4MySimBalloonWinProc");
}

cSC4MySimBalloonWinProc::~cSC4MySimBalloonWinProc() {
    OCB_LIVE_DEC("cSC4MySimBalloonWinProc");
    if (window_) window_->Release();
    if (sim_) sim_->Release();
}

bool cSC4MySimBalloonWinProc::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == gz::kGZIID_cIGZWinProc) {
        *out = static_cast<gz::cIGZWinProc*>(this);
    } else if (iid == kGZIID_cIGZMessageTarget2Local) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else if (iid == kGZIID_cIGZUnknown) {
        *out = static_cast<cIGZUnknown*>(static_cast<gz::cIGZWinProc*>(this));
    } else {
        return false;
    }
    AddRef();
    return true;
}

std::uint32_t cSC4MySimBalloonWinProc::Release() {
    const std::uint32_t left = refs_ == 0 ? 0 : --refs_;
    if (left == 0) delete this;
    return left;
}

cIGZWin* cSC4MySimBalloonWinProc::Win() const { return window_ ? window_->AsIGZWin() : nullptr; }

// A balloon that was shut down has no window; what was still on its way then does nothing.
template <class Call>
void cSC4MySimBalloonWinProc::OnWindow(Call call) {
    platform::ToolReplyQueue().Make([self = cRZAutoRefCount<cSC4MySimBalloonWinProc>(this), call = std::move(call)] {
        if (cIGZWin* window = self->Win()) call(*self.get(), *window);
    });
}

// tick_self: posts the tick message (the one just handled, or a new one) back to this target; the message server
// delivers it on its next tick, so the balloon runs once per frame.
void cSC4MySimBalloonWinProc::tick_self(cIGZMessage2* message) {
    cIGZMessageServer2* server = g_host ? g_host->Messages() : nullptr;
    if (!server) return;
    if (message) {
        server->GeneralMessagePostToTarget(message, static_cast<cIGZMessageTarget2*>(this));   // 0x1c
        return;
    }
    auto* tick = new cRZMessage2Standard();
    tick->AddRef();
    tick->SetType(kMessageMySimBalloonTick);
    server->GeneralMessagePostToTarget(tick, static_cast<cIGZMessageTarget2*>(this));
    tick->Release();
}

bool cSC4MySimBalloonWinProc::Shutdown() {
    if (initialized_) {
        // Not in the original (Windows 0x00430530): its DoMessage posts the tick back to itself on every delivery, so
        // after Shutdown the proc kept ticking and kept itself and its balloon icons alive for the rest of the session
        // (six per city visit). Cancelling the pending tick lets the last reference go.
        if (cIGZMessageServer2* server = g_host ? g_host->Messages() : nullptr)
            server->CancelGeneralMessagePostsToTarget(static_cast<cIGZMessageTarget2*>(this));
        advice_ = nullptr;
        if (sim_) { sim_->Release(); sim_ = nullptr; }
        if (window_) {
            if (cIGZWin* window = Win()) window->Shutdown();               // window 0x14
            window_->Release();
            window_ = nullptr;
        }
        initialized_ = false;
    }
    return true;
}

// check_enabled: disabled (5) while the sim is not in the city; the balloon hides then, and comes back hidden (4).
bool cSC4MySimBalloonWinProc::check_enabled() {
    if (!initialized_) return false;
    if (sim_) {
        if (!sim_->IsActive()) {                                          // 0x50
            if (state_ != 5) {
                OnWindow([](auto&, cIGZWin& window) { if (window.IsVisible()) window.HideWindow(); });   // 0x11c / 0x118
                state_ = 5;
                timer_.Stop();
            }
        } else if (state_ == 5) {
            state_ = 4;
            timer_.Restart();
        }
    }
    return state_ != 5;
}

void cSC4MySimBalloonWinProc::stop_balloon_sound(bool immediate) {
    if (!g_host || !g_host->SoundSystemPresent() || !soundPlaying_) return;
    g_host->StopBalloonSound(sim_, immediate);                            // sound event 2
    soundPlaying_ = false;
}

// start_balloon_sound: the advice's sound for the sim's sex, played with the advice's chance (percent) when the sim may
// play a sound now, placed at the sim.
void cSC4MySimBalloonWinProc::start_balloon_sound() {
    if (!g_host || !g_host->SoundSystemPresent() || !advice_) return;
    const int soundId = advice_->GetSoundID(sim_->IsMale());              // 0x28(IsMale 0x48)
    const double roll = g_host->RandomPercent();
    if (!(roll < static_cast<double>(advice_->GetSoundChance())) || soundId == 0) return;   // 0x2c
    if (!sim_->RequestToPlaySound()) return;                              // 0xe0
    g_host->StartBalloonSound(static_cast<std::uint32_t>(advice_->GetSoundID(sim_->IsMale())), sim_);   // event 1
    float position[3] = {0.0f, 0.0f, 0.0f};
    if (!sim_->GetLocation(position)) return;                             // 0x38
    for (float& value : position) value = std::max(value, 0.0f);
    g_host->PlaceBalloonSound(sim_, ToUnsigned(position[0]), ToUnsigned(position[1]), ToUnsigned(position[2]));
    soundPlaying_ = true;
}

bool cSC4MySimBalloonWinProc::Init() {
    if (!initialized_) {
        if (window_) { window_->Release(); window_ = nullptr; }
        window_ = g_host ? g_host->CreateWinGen() : nullptr;
        if (window_) {
            cIGZWin* window = window_->AsIGZWin();                         // 0xc
            if (cIGZWin* view = g_host->View3DWin()) view->ChildAdd(window);   // spView3DWin 0x38
            window->PrivateBuffer(true);                                   // 0x190
            window->SetFlag(0x20, true);                                   // 0x110
            window->SetFadeEffectPeriod(fade_, fade_);                     // 0x1b4
            window->SetArea(0, 0, 100, 100);                               // 0xd8
            window_->SetWinProc(this);                                     // 0x1c
            window_->SetWinGenFlag(0x1000, true);                          // 0x18
            window->HideWindow();                                          // 0x118
            window->SetFlag(0x8000, false);
            window->SetFlag(0x200000, true);
            window->SetFlag(0x20000, true);
            window->SetFlag(0x40000, true);
            window->SetFlag(4, true);
            window->SendToBack();                                          // 0x60
            window->SetID(kMySimBalloonWindowId);                          // 0x100
        }
        initialized_ = true;
    }
    timer_.Restart();
    tick_self(nullptr);
    return true;
}

// on_paint: the icons into the window's private buffer, the first at the bottom center, the others centered on it.
// The original (Windows 0x00430800) returns at 0x0043080b when the balloon is not new, because nothing asks its window to paint
// again. The port's frame loop invalidates every window in every frame, and each paint begins with an emptied buffer (the
// window's 0x60000 flags): so every paint draws the icons, or they last one frame, at the start of the fade.
void cSC4MySimBalloonWinProc::on_paint() {
    cIGZWin* window = Win();
    // 0x194: the window's private buffer, as the cIGZBuffer the original holds there (the port's window buffer is an IWinBuffer)
    auto* privateBuffer = window ? static_cast<IWinBuffer*>(window->GetPrivateBuffer()) : nullptr;
    cIGZBuffer* target = privateBuffer ? privateBuffer->AsGZBuffer() : nullptr;
    if (!target || icons_.empty() || !icons_[0]) return;
    cIGZBuffer* first = icons_[0].get();
    const auto lockFlags = static_cast<cIGZBuffer::eLockFlags>(0x8010);
    target->Lock(lockFlags);                                               // 0x18
    const int down = static_cast<int>(target->Height()) - static_cast<int>(first->Height());
    const int across = static_cast<int>(static_cast<std::uint32_t>(static_cast<int>(target->Width()) -
                                                                   static_cast<int>(first->Width())) >> 1);
    auto blit = [target](cIGZBuffer* icon, int dx, int dy) {
        const cRZRect source = *icon->GetBufferArea();                     // 0x2c
        const cRZRect destination{source.left + dx, source.top + dy, source.right + dx, source.bottom + dy};
        target->Blt(icon, source, destination, nullptr);                   // 0x74
    };
    blit(first, across, down);
    for (std::size_t i = 1; i < icons_.size(); ++i) {
        cIGZBuffer* icon = icons_[i].get();
        if (!icon) continue;
        const int dy = static_cast<int>(static_cast<std::uint32_t>(static_cast<int>(first->Height()) -
                                                                   static_cast<int>(icon->Height())) >> 1) + down;
        const int dx = across + static_cast<int>(static_cast<std::uint32_t>(static_cast<int>(first->Width()) -
                                                                            static_cast<int>(icon->Width())) >> 1);
        blit(icon, dx, dy);
    }
    target->Unlock(lockFlags);                                             // 0x1c
}

bool cSC4MySimBalloonWinProc::DoWinProcMessage(cIGZWin* window, cGZMessage& message) {
    if (Win() != window) return false;
    if (message.type == kWinProcMsgPaint) {
        on_paint();
        return true;
    }
    return message.type == kWinProcMsgPaint + 1 || message.type == kWinProcMsgPaint - 1;
}

// set_new_balloon: the advice shown so far is marked shown; the sim's next event balloon is taken when it has an icon
// (it is marked shown otherwise), else the next regular balloon. The window grows to the largest icon.
bool cSC4MySimBalloonWinProc::set_new_balloon() {
    if (advice_) {
        advice_->SetStatusFlags(kBalloonAdviceShown, true);                // 0x34
        advice_->SetStatusFlags(kBalloonAdviceShowing, false);
        advice_ = nullptr;
        iconCount_ = 0;
    }
    Icons icons;
    bool taken = iconCount_ == 0;   // else what is there stays unless an advice has others
    auto takeIcons = [&](cISC4MySimBalloonAdvice* advice) {
        const int count = advice->GetIconBalloonCount();                  // 0x1c
        icons.assign(count > 0 ? static_cast<std::size_t>(count) : 0, {});
        taken = true;
        bool any = false;
        for (int i = 0; i < count; ++i) {
            if (cIGZBuffer* icon = advice->GetIconBalloon(i)) {            // 0x20
                // the city's own picture never goes to the window, also when this thread ticks (a dialog's loop, a save)
                if (platform::CitySimThreadMode() == platform::SimThreadMode::Normal) icons[static_cast<std::size_t>(i)].second = advice->GetIconBalloonID(i);
                else icons[static_cast<std::size_t>(i)].first = icon;
                any = true;
            }
        }
        return any;
    };
    if (cISC4MySimBalloonAdvice* event = sim_ ? sim_->GetNextBalloonEventAdvice() : nullptr) {   // 0xf4
        if (takeIcons(event)) {
            advice_ = cRZAutoRefCount<cISC4MySimBalloonAdvice>(event);
            advice_->SetStatusFlags(kBalloonAdviceShowing, true);
        } else {
            event->SetStatusFlags(kBalloonAdviceShown, true);
        }
    }
    cISC4MySimBalloonAdvice* regular = sim_ ? sim_->GetNextBalloonAdvice() : nullptr;          // 0xf0
    if (!advice_ && regular) {
        takeIcons(regular);
        advice_ = cRZAutoRefCount<cISC4MySimBalloonAdvice>(regular);
        advice_->SetStatusFlags(kBalloonAdviceShowing, true);
    }
    if (taken) {
        iconCount_ = icons.size();
        OnWindow([icons = std::move(icons)](cSC4MySimBalloonWinProc& self, cIGZWin&) { self.SetIcons(icons); });
        resend_ = true;
    }
    return iconCount_ != 0;
}

void cSC4MySimBalloonWinProc::SetIcons(const Icons& icons) {
    icons_.clear();
    int width = 0, height = 0;
    for (const auto& [buffer, id] : icons) {
        icons_.push_back(buffer);
        if (id != 0) *icons_.back().AsOutParam() = g_host ? g_host->LoadIcon(id) : nullptr;
        const cIGZBuffer* icon = icons_.back().get();
        if (!icon) continue;
        width = std::max(width, static_cast<int>(icon->Width()));          // 0x24
        height = std::max(height, static_cast<int>(icon->Height()));       // 0x28
    }
    cIGZWin* window = Win();
    if (window->GetW() < width || window->GetH() < height) window->SetSize(width, height);   // 0xa4 / 0xa8 / 0xd4
}

bool cSC4MySimBalloonWinProc::DoMessage(cIGZMessage2* message) {
    cIGZMessage2Standard* standard = nullptr;
    if (!message || !message->QueryInterface(kGZIID_cIGZMessage2Standard, reinterpret_cast<void**>(&standard)) ||
        !standard) {
        return false;
    }
    if (standard->GetType() != kMessageMySimBalloonTick) {
        standard->Release();
        return false;
    }
    tick_self(message);
    if (check_enabled()) {
        int x = 0, y = 0;
        const bool onScreen = sim_->GetCurrentScreenLocationXY(&x, &y);    // 0xd8
        const std::pair<bool, std::pair<int, int>> place{onScreen, {x, y}};
        if (std::exchange(resend_, false) || place != sent_ || !platform::OnSimThread()) {
            sent_ = place;
            OnWindow([onScreen, x, y](auto&, cIGZWin& window) {
                const int w = window.GetW(), h = window.GetH();
                window.GZWinMoveTo(onScreen ? x - w / 2 : -w, onScreen ? y - h - 8 : -h);   // 0xe0
            });
        }
        switch (state_) {
            case 1:                                                        // fading in
                if (timer_.GetElapsedTimeU32() > static_cast<std::uint32_t>(fade_)) {
                    start_balloon_sound();
                    state_ = 3;
                    timer_.Restart();
                }
                break;
            case 2:                                                        // fading out
                if (timer_.GetElapsedTimeU32() > static_cast<std::uint32_t>(fade_)) {
                    stop_balloon_sound(false);
                    state_ = 4;
                    timer_.Restart();
                }
                break;
            case 3:                                                        // shown
                if (timer_.GetElapsedTimeU32() > static_cast<std::uint32_t>(shown_)) {
                    OnWindow([](auto&, cIGZWin& window) { window.HideWindow(); });
                    state_ = 2;
                    timer_.Restart();
                }
                break;
            case 4:                                                        // hidden: the next balloon when there is one
                if (timer_.GetElapsedTimeU32() > static_cast<std::uint32_t>(hidden_) && set_new_balloon()) {
                    stop_balloon_sound(false);
                    state_ = 1;
                    timer_.Restart();
                    OnWindow([](auto&, cIGZWin& window) {
                        window.ShowWindow();                               // 0x114
                        window.InvalidateSelfAndParents();                 // 0x170
                    });
                }
                break;
            default:
                break;
        }
    }
    standard->Release();
    return true;
}

}  // namespace sc4
