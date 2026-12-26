// The effects' draws written down by the simulation thread (built-in mod "simthread", port). With it the effects move at the end of the
// city's step (cSC4EffectsManager::Update, after the animation and the messages), and the picture plays the last finished record: one step
// makes one, once a turn's picture has asked. The turn moves and draws them itself where no record is of its view: the view turned or
// zoomed since, a scroll began or ended, the first picture. A record holds values and texture names only, so what it shows may be gone;
// the effects' textures are kept for the process.
#pragma once

#include <atomic>
#include <utility>

#include "s3d/Camera.h"
#include "sc4/DrawContext.h"

namespace sc4 {

class cSC4EffectsRecords {
public:
    // What of the view is in the recorded calls. Not its place: a scroll moves the camera that they are played with.
    struct View {
        cS3DVector3 right{}, up{};   // the billboards'
        float unitsPerPixel = 0.0f;
        bool particles = true;       // kRenderParticleEffects
        bool operator==(const View& o) const {
            return right.x == o.right.x && right.y == o.right.y && right.z == o.right.z && up.x == o.up.x && up.y == o.up.y && up.z == o.up.z &&
                   unitsPerPixel == o.unitsPerPixel && particles == o.particles;
        }
    };

    // The effects' place in a picture that the main thread draws with the city. steps: the city's step is the simulation thread's.
    // move(context): the manager's Update.
    template <class Move>
    void Draw(SC4DrawContext& context, const View& view, bool steps, const Move& move) {
        asked_ = steps;
        if (steps) RecordWith(context);
        if (steps && shown_->valid && shown_->view == view) {
            context.CallLater([this](SC4DrawContext& playing) { Play(playing); });
            return;
        }
        Forget();   // older than what is drawn now
        move(context);
    }
    // Their place in a picture that the simulation thread makes: it plays the record that is shown by then, and asks for the next one.
    void DrawLater(SC4DrawContext& context) {
        Ask(context);   // after a load the steps' pictures come first: none has given one
        context.CallLater([this](SC4DrawContext& playing) { Play(playing); });
    }

    void Ask(SC4DrawContext& context) {   // with the city: for the first of them, at a load's end
        asked_ = true;
        RecordWith(context);
    }

    // The end of the city's step (its thread, with the city).
    bool Wanted() const { return asked_; }
    const SC4DrawContext& Context() const { return context_; }
    std::size_t HeldBytes() const { return writing_->tape.Held(); }   // by one of the three, which are alike
    template <class Move>
    void Record(const View& view, const Move& move) {
        if (!std::exchange(asked_, false)) return;
        SC4DrawContext::Tape& tape = writing_->tape;
        tape.Clear();
        context_.AdoptCamera(hasCamera_ ? &camera_ : nullptr);
        context_.RecordOn(&tape);
        writing_->calls.begin = tape.End();   // without the camera: the picture's own is used
        move(context_);
        writing_->calls.end = tape.End();
        context_.RecordOn(nullptr);
        writing_->view = view;
        writing_->valid = true;
        writing_ = &records_[latest_.exchange(static_cast<int>(writing_ - records_) | kFresh) & ~kFresh];
    }

    // The main thread before it draws, with or without the city. True: a newer record is shown from here on. The textures that it
    // was the first to use are in the driver's queue by now: the caller runs that first.
    bool Take() {
        if (!(latest_.load(std::memory_order_relaxed) & kFresh)) return false;   // one that comes now is the next picture's
        shown_ = &records_[latest_.exchange(static_cast<int>(shown_ - records_)) & ~kFresh];
        return true;
    }

    // The city or its renderer goes (the main thread, with the city).
    void Clear() {
        asked_ = false;
        context_ = SC4DrawContext();
        Forget();
    }

private:
    // What the next step records with: the live context and camera are the drawing's by then.
    void RecordWith(SC4DrawContext& context) {
        context_ = context;
        context_.RecordOn(nullptr);
        context_.SetRenderer(nullptr);
        hasCamera_ = context.Camera() != nullptr;
        if (hasCamera_) camera_ = *context.Camera();
    }
    struct Tape_ {
        SC4DrawContext::Tape tape;
        SC4DrawContext::Tape::Range calls;
        View view;
        bool valid = false;
    };
    void Play(SC4DrawContext& context) {
        if (shown_->valid) shown_->tape.Play(context, shown_->calls);
    }
    void Forget() {
        latest_ &= ~kFresh;
        shown_->valid = false;
    }

    Tape_ records_[3];
    Tape_ *writing_ = &records_[0], *shown_ = &records_[2];   // the step's and the main thread's
    static constexpr int kFresh = 4;
    std::atomic<int> latest_{1};   // the third, by which they exchange theirs; kFresh: it has not been taken
    bool asked_ = false;     // with the city lock, as the rest
    SC4DrawContext context_;
    s3d::cS3DCamera camera_;
    bool hasCamera_ = false;
};

}  // namespace sc4
