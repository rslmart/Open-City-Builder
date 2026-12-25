// The adapter that shows a cISC4WinCalloutBox through the IMySimCallout seam (cSC4MySim::ShowResidence i386 0x00541cf0 /
// UpdateResidence): text font style, icon, background image (-1, -1), text, point of interest, and the window's ChildAdd on
// the city view, ShowWindow, SendToBack and HideWindow.
// Port (built-in mod "simthread"): the box is a window, and a sim makes, moves or hides it from the simulation thread too (its panel tracks it,
// the camera follows it, its house is demolished). There the main thread makes the call in its next frame, without the city: it needs nothing of the city
// (platform/ToolEvents.h, ToolReplies). The call holds the box, so the count of references is both threads'.
// It is placed over the sim's house in the city's view; the drawing's is on its way there in a follow or a scroll, so each picture moves the box
// by what is between the two (FollowView).
#pragma once

#include <atomic>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "platform/ToolEvents.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "sc4/ISC4WinCalloutBox.h"
#include "sc4/MySim.h"
#include "sc4/SLBuffer.h"

namespace native {

void NativeViewAddChildWindow(cIGZWin* window);   // app/NativeView3DWinHost.cpp

class CalloutView final : public sc4::IMySimCallout {
public:
    explicit CalloutView(sc4::cISC4WinCalloutBox* (*create)()) {   // answers a box with its reference
        AddRef();   // the caller's
        OnBox([create](CalloutView& self) { self.box_ = create(); });
    }
    ~CalloutView() {   // a window ends on the main thread, whoever lets go last
        if (box_) platform::ToolReplyQueue().Make([box = std::shared_ptr<sc4::cISC4WinCalloutBox>(box_, [](auto* b) {
            std::erase_if(placed_, [b](const Placed& placed) { return placed.box == b; });
            b->Release();
        })] {});
    }
    bool QueryInterface(std::uint32_t iid, void** out) override { return box_ && box_->QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { const std::uint32_t left = --refs_; if (left == 0) delete this; return left; }
    void SetStyle(std::uint32_t style) override { OnBox([style](CalloutView& self) { self.box_->SetTextFontStyle(style); }); }   // 0x2c
    void SetOptions(int) override { OnBox([](CalloutView& self) { self.box_->SetIcon(nullptr); }); }   // 0x30 SetIcon(0): ShowResidence passes 0
    void SetImage(const cGZPersistResourceKey& key) override {
        OnBox([key](CalloutView& self) {
            cSLBuffer image(key, 1, false);
            if (cIGZBuffer* buffer = image.GetBuffer()) self.box_->SetBackgroundImage(buffer, -1, -1);   // 0x10
        });
    }
    void SetText(const cIGZString& text) override { OnBox([text = cRZString(text)](CalloutView& self) { self.box_->SetText(text); }); }   // 0x20
    void SetScreenPosition(const float* xy) override {                                           // 0x3c
        cRZPoint point;
        point.x = static_cast<std::int32_t>(xy[0]);
        point.y = static_cast<std::int32_t>(xy[1]);
        std::optional<Place> view;
        if (viewPlace && platform::CitySimBeside()) view = viewPlace();
        OnBox([point, view](CalloutView& self) {
            self.box_->SetPointOfInterest(point);
            if (!view) return;
            std::erase_if(placed_, [&](const Placed& placed) { return placed.box == self.box_; });
            placed_.push_back({self.box_, point, *view});
        });
    }
    // The main thread's, before what is drawn in the view `drawn`. That of another zoom or rotation says nothing: the box stays where it was put.
    using Place = std::pair<cS3DVector2, std::uint32_t>;   // cSC43DRender::ViewPlace
    static inline Place (*viewPlace)() = nullptr;          // the caller's (app/NativeModelMaker.cpp, with the mod on)
    static void FollowView(const Place& drawn) {
        for (const auto& [box, point, view] : placed_) {
            if (view.second != drawn.second) continue;
            cRZPoint at = point;
            at.x -= static_cast<std::int32_t>(std::lround(drawn.first.x - view.first.x));
            at.y += static_cast<std::int32_t>(std::lround(drawn.first.y - view.first.y));
            box->SetPointOfInterest(at);
        }
    }
    void AddToView() override { OnBox([](CalloutView& self) { NativeViewAddChildWindow(self.box_->AsIGZWin()); }); }
    void Show() override { OnBox([](CalloutView& self) { if (cIGZWin* w = self.box_->AsIGZWin()) w->ShowWindow(); }); }
    void Activate() override { OnBox([](CalloutView& self) { if (cIGZWin* w = self.box_->AsIGZWin()) w->SendToBack(); }); }
    void Hide() override { OnBox([](CalloutView& self) { if (cIGZWin* w = self.box_->AsIGZWin()) w->HideWindow(); }); }

private:
    template <class Call>
    void OnBox(Call call) {
        platform::ToolReplyQueue().Make([self = cRZAutoRefCount<CalloutView>(this), call = std::move(call)] { call(*self.get()); });
    }
    sc4::cISC4WinCalloutBox* box_ = nullptr;   // the main thread's
    struct Placed { sc4::cISC4WinCalloutBox* box; cRZPoint point; Place view; };
    static inline std::vector<Placed> placed_;   // the main thread's: gone with the box
    std::atomic<std::uint32_t> refs_{0};
};

}  // namespace native
