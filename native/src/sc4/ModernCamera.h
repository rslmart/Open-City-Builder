// Modern Camera: the built-in mod "moderncamera" (off by default). The player tilts the city view (one pitch for every
// zoom, in place of the per-zoom table angle) and zooms smoothly with the wheel (a custom magnification inside each zoom
// stage). This file holds the mod's state and arithmetic; cSC4CameraControl and SC4ViewUtilities ask EffectivePitch for
// their pitch, cSC4View3DWin feeds the input, cSC43DRender rebuilds its grid when PitchGeneration moves.
//
// Adapted from SC4-ModernCamera (c) UncleUncleRj, GPL-3.0, https://github.com/UncleUncleRj/SC4-ModernCamera @f672440739bf; modified 2026-12 for Open City Builder
// (Dev/src/SC4CameraController.cpp and Dev/src/Main.cpp: the mod writes the pitch into the game's tables in memory and
// calls the camera routines by address; here the same logic is asked by the port's own classes. Not ported: free
// rotation, the Alt classic hold, bookmarks, settings.)
//
// Header only, so the camera control keeps linking without sc4/ViewUtilities.cpp and both read one pitch.
// With the mod off nothing here changes a value: EffectivePitch answers the table angle it is given.
#pragma once
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace sc4::moderncamera {

// The lowest pitch. The mod's kMinPitch is 0.261 (15 degrees); here it is 0.48 (27.5 degrees), chosen when the camera
// control's far plane was 1.5 * reach for every pitch and cut the view's top into a band of the clear colour. While tilted
// the planes now reach the view's far and near corners (UpdateCameraZoomAndRotationParams), so the band no longer limits
// the pitch; 0.48 stays because lower pitches cost much more per pan frame (slice 1: about 28 ms median, 37 ms p95 at
// 0.261) and the buildings are drawn for the shipped angles.
constexpr float kMinPitch = 0.48f;
constexpr float kDefaultPitch = 0.52359879f;                // kDefaultPitch: the table's angle at zoom 0 (above kMinPitch)
constexpr float kMaxPitch = 1.483f;                         // kMaxPitch
constexpr float kMouseRotationSensitivity = 0.005f;         // radians per pixel of a middle-button drag (Main.cpp)
constexpr float kMagnificationScalePerWheelNotch = 1.04f;   // the magnification's factor per wheel notch
constexpr float kZoomRangeMagnificationMin = 0.5f;          // the magnification kept inside one zoom stage
constexpr float kZoomRangeMagnificationMax = 2.0f;
constexpr float kMinimumMagnification = 0.001f;             // safety bounds of any magnification
constexpr float kMaximumMagnification = 10.0f;

// The city's owner's: with the built-in mod "simthread" the drawing goes by its own camera (cSC4CameraControl::Mirror) and reads none
// of it but `on`, which changes on the main thread only.
struct State {
    bool on = false;            // the mod is on (the city view asks its host every frame)
    bool synced = false;        // `pitch` is the player's (the mod's anglesInitialized); until then the table angle shows
    bool classicHold = false;   // the region thumbnail is being drawn: the table angle shows
    float pitch = kDefaultPitch;
    std::uint32_t generation = 0;   // counts the changes of what EffectivePitch answers
    float terrainLow = 0.0f, terrainHigh = 0.0f;   // the city's lowest and highest terrain (the tilted clip planes)
    std::uint32_t switched = 0;     // counts the times it went on or off: what was asked of it before is not done after (Ask)
};
inline State g_state;

inline bool On() { return g_state.on; }
inline bool Tilted() { return g_state.on && g_state.synced && !g_state.classicHold; }
// The camera's pitch at a zoom: `classic` (the table's angle) unless the player's pitch applies.
inline float EffectivePitch(float classic) { return Tilted() ? g_state.pitch : classic; }
// Moves whenever EffectivePitch may answer differently; the renderer's grid is laid out for one pitch.
inline std::uint32_t PitchGeneration() { return g_state.generation; }
// The renderer, once the mod is off and its grid is back at the table's pitch (cSC43DRender::RebuildQuadGrid).
inline void ResetPitchGeneration() { g_state.generation = 0; }

inline float SanitizePitch(float pitch) { return std::clamp(pitch, kMinPitch, kMaxPitch); }   // SanitizePitch
inline void PitchChanged(bool wasTilted) {
    if (wasTilted || Tilted()) ++g_state.generation;
}

// The terrain's height range, for the tilted clip planes; true when it changed (the planes are then worked out again).
inline bool SetTerrainHeights(float low, float high) {
    if (low == g_state.terrainLow && high == g_state.terrainHigh) return false;
    g_state.terrainLow = low;
    g_state.terrainHigh = high;
    return true;
}

// SC4CameraController::Reset (the mod turns on, a city opens): the next camera action starts from the pitch the view
// has then. SC4_CAMPITCH (radians) starts tilted instead (scripted runs).
inline void Reset() {
    const bool was = Tilted();
    const char* forced = std::getenv("SC4_CAMPITCH");
    g_state.synced = forced != nullptr;
    g_state.pitch = SanitizePitch(forced ? static_cast<float>(std::atof(forced)) : kDefaultPitch);
    PitchChanged(was);
}
inline void SetOn(bool on) {
    if (on == g_state.on) return;
    const bool was = Tilted();
    g_state.on = on;
    ++g_state.switched;
    PitchChanged(was);
    if (on) Reset();
}
inline void SetClassicHold(bool hold) {
    const bool was = Tilted();
    g_state.classicHold = hold;
    PitchChanged(was);
}
// SC4CameraController::ApplyDelta's pitch half, with SyncAngles: the first action takes the pitch the camera has
// (`cameraPitch`), every one adds `delta` inside the limits. A zoom passes 0: zooming never changes the pitch.
inline void AddPitch(float cameraPitch, float delta) {
    const bool was = Tilted();
    const float before = g_state.pitch;
    if (!g_state.synced) {
        g_state.pitch = SanitizePitch(cameraPitch);
        g_state.synced = true;
    }
    g_state.pitch = SanitizePitch(g_state.pitch + delta);
    if (was != Tilted() || before != g_state.pitch) PitchChanged(was);
}

// The city's status icons (props of occupant group 0x5001: no power, no water, no road access, no work) are models whose
// picture is made for the table's pitch. The mod gives each the rotation "current camera axes x baked camera axes"; without
// free rotation that is the view's quarter turn times a tilt by (table pitch - current pitch) about the camera's right axis.
constexpr int kStatusIconModel = 0x100;   // port: the bit of a model's properties that marks them (cSC4ModelMaker::AddModel)
// `turn` is the angle about Y (minus the view's quarter turn), `yaw` the camera's at rotation 0. With tilt 0 the values are
// cSC4ModelMaker::FindModelTransform's.
inline void IconRotation(float turn, float tilt, float yaw, float out[3][3]) {
    const float sine = std::sin(turn), cosine = std::cos(turn);
    const float s = std::sin(tilt), c = std::cos(tilt), rightX = std::cos(yaw), rightZ = std::sin(yaw);
    const float x[3] = {1.0f - (1.0f - c) * rightZ * rightZ, -s * rightZ, (1.0f - c) * rightX * rightZ};   // the tilt's rows
    const float y[3] = {s * rightZ, c, -s * rightX};
    const float z[3] = {(1.0f - c) * rightX * rightZ, s * rightX, 1.0f - (1.0f - c) * rightX * rightX};
    for (int i = 0; i < 3; ++i) {
        out[0][i] = cosine * x[i] + sine * z[i];
        out[1][i] = y[i];
        out[2][i] = cosine * z[i] - sine * x[i];
    }
}
// Turned about Y only. The four terms, not rotation[1][1]: a tiny tilt's cosine rounds to 1.
inline bool Upright(const float r[3][3]) { return r[0][1] == 0.0f && r[1][0] == 0.0f && r[1][2] == 0.0f && r[2][1] == 0.0f; }

// SC4CameraController::ZoomByNotches: `wheelNotches` (positive zooms in) scale the magnification; past the stage's range
// the zoom stage steps and the magnification wraps, so the stage stays the nearest one (the models' level of detail and
// the backing store follow it) and the magnification stays in [0.5, 2].
struct ZoomTarget {
    int zoom;
    float magnification;
};
inline ZoomTarget ZoomByNotches(int zoom, float magnification, float wheelNotches, int minZoom, int maxZoom) {
    float targetMagnification = magnification * std::pow(kMagnificationScalePerWheelNotch, wheelNotches);
    int targetZoom = zoom;
    const float minContinuousZoom = static_cast<float>(minZoom) + std::log2(kZoomRangeMagnificationMin);
    const float maxContinuousZoom = static_cast<float>(maxZoom) + std::log2(kZoomRangeMagnificationMax);
    targetMagnification = std::clamp(targetMagnification, kMinimumMagnification, kMaximumMagnification);
    while (targetMagnification > kZoomRangeMagnificationMax && targetZoom < maxZoom) {
        targetMagnification *= kZoomRangeMagnificationMin;
        ++targetZoom;
    }
    while (targetMagnification < kZoomRangeMagnificationMin && targetZoom > minZoom) {
        targetMagnification *= kZoomRangeMagnificationMax;
        --targetZoom;
    }
    float targetContinuousZoom = static_cast<float>(targetZoom) + std::log2(std::max(targetMagnification, kMinimumMagnification));
    targetContinuousZoom = std::clamp(targetContinuousZoom, minContinuousZoom, maxContinuousZoom);
    targetZoom = std::clamp(static_cast<int>(std::lround(targetContinuousZoom)), minZoom, maxZoom);
    targetMagnification = std::pow(2.0f, targetContinuousZoom - static_cast<float>(targetZoom));
    return {targetZoom, targetMagnification};
}

// ... inside the view's own limits. The upper one is a virtual zoom (4 at the lowest texture quality): above 1.5 the top stage counts as the next.
inline ZoomTarget ZoomInView(int zoom, float magnification, float wheelNotches, int zoomMin, int zoomMax) {
    ZoomTarget target = ZoomByNotches(zoom, magnification, wheelNotches, std::max(zoomMin, 0), std::min(zoomMax, 4));
    if (target.zoom >= zoomMax && target.magnification > 1.5f) target.magnification = 1.5f;
    return target;
}

// Port (built-in mod "simthread"): what the player asks of the camera without a turn; the next step does it (cSC43DRender::TakeViewMail).
// A key's part is done first, as a turn does it: `level` (a shipped zoom level, which puts the magnification back to 1) or `zoomBy`
// steps from the virtual zoom there is then, and `turnBy` quarter turns. Then the tilt and the wheel's notches.
struct Ask {
    int zoomBy = 0, turnBy = 0, level = -1;
    float tilt = 0.0f, notches = 0.0f;
    int zoomMin = 0, zoomMax = 5;        // the view's limits
    std::uint32_t switched = 0;          // g_state.switched when it was asked (cSC43DRender::AskCamera)
    bool Key() const { return zoomBy != 0 || turnBy != 0 || level >= 0; }
};
// The asks that wait, in the order they came in, so that a step that takes several ends where steps that take one each do. Only what
// adds up to the same joins the last one: a tilt, and notches the same way (two ways are held at the range's end differently).
inline void AddAsk(std::vector<Ask>& asks, const Ask& more) {
    if (asks.empty() || more.Key() || asks.back().notches * more.notches < 0.0f) return asks.push_back(more);
    asks.back().tilt += more.tilt;
    asks.back().notches += more.notches;
    asks.back().zoomMin = more.zoomMin;
    asks.back().zoomMax = more.zoomMax;
}

// GetOnScreenZoomLevel: the doublings of on-screen size from stage 0 at magnification 1. `stagePixels` is
// kViewportCellPixelWidth (the mod's kZoomStageLevels are the same ratios, measured). The mod also subtracts its ortho
// fit factor, cos|yaw| + sin|yaw| (CityWidthFromOrthoView here); the yaw is the table's in every view until free
// rotation is ported, so the term is the same on both sides of every comparison and is left out.
inline float OnScreenZoomLevel(int zoom, float magnification, const int stagePixels[5]) {
    return std::log2(static_cast<float>(stagePixels[std::clamp(zoom, 0, 4)]) / static_cast<float>(stagePixels[0])) +
           std::log2(std::max(magnification, kMinimumMagnification));
}
// GetNearestClassicZoomLevel: the shipped zoom level 0..5 whose on-screen size is closest (5 is stage 4 at
// magnification 2, the camera control's virtual zoom).
inline int NearestClassicZoomLevel(float onScreenZoomLevel, const int stagePixels[5]) {
    int nearest = 0;
    float nearestDistance = FLT_MAX;
    for (int level = 0; level < 6; ++level) {
        const float distance = std::abs(OnScreenZoomLevel(level < 5 ? level : 4, level < 5 ? 1.0f : 2.0f, stagePixels) - onScreenZoomLevel);
        if (distance < nearestDistance) {
            nearest = level;
            nearestDistance = distance;
        }
    }
    return nearest;
}
// SC4_CAMLOG=1: one line on stderr whenever the camera's zoom stage, magnification, pitch, rotation or clip planes changed,
// one line with the view target (x, z) at every camera update, changed or not (a scroll held against the city's edge
// shows as repeated targets), and the renderer's lines about its full view updates (cSC43DRender::DoFullViewUpdate,
// DoViewPitchChange).
inline bool LogOn() {
    static const bool enabled = std::getenv("SC4_CAMLOG") != nullptr;
    return enabled;
}
inline void LogCameraState(int zoom, float magnification, float pitch, int rotation, float nearPlane, float farPlane,
                           float targetX, float targetZ) {
    if (!LogOn()) return;
    static int lastZoom = -1, lastRotation = -1;
    static float lastMagnification = 0.0f, lastPitch = 0.0f, lastNear = 0.0f, lastFar = 0.0f;
    if (zoom != lastZoom || rotation != lastRotation || magnification != lastMagnification || pitch != lastPitch ||
        nearPlane != lastNear || farPlane != lastFar) {
        lastZoom = zoom;
        lastRotation = rotation;
        lastMagnification = magnification;
        lastPitch = pitch;
        lastNear = nearPlane;
        lastFar = farPlane;
        std::fprintf(stderr, "camera: zoom %d magnification %.6f pitch %.6f rotation %d near %.1f far %.1f\n", zoom,
                     static_cast<double>(magnification), static_cast<double>(pitch), rotation, static_cast<double>(nearPlane),
                     static_cast<double>(farPlane));
    }
    std::fprintf(stderr, "camera: target %.2f %.2f\n", static_cast<double>(targetX), static_cast<double>(targetZ));
}

}  // namespace sc4::moderncamera
