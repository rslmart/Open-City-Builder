// The ground's scene of the city on the screen (built-in mod "simthread"; sc4/GroundScene.h). Null while the mod is off.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

#include "sc4/GroundScene.h"

namespace sc4 { class cSC43DRender; }

namespace native {

inline sc4::cGroundScene* g_groundScene = nullptr;

// The next picture's packet, with the city lock (app/NativeModelMaker.cpp).
void ExtractGroundScene(sc4::cSC43DRender& render);
// The end of the city's step (its thread, with the city): the next picture's data, unless nobody took the last or the picture needs the city.
void PublishStepPicture();
// The end of a load, with the city, just before it goes: the first step's picture is the first there is (cSC43DRender::AwaitStep).
void AwaitStepPicture();
// SC4_PERFLOG: what the scenes hold (sc4/SceneMemory.h). The city's owner; the main thread, once a picture is drawn.
void CountSceneMemory();
void NoteSceneMemory();

// The main thread without the city: the live terrain is not its to read. (Not of a job's thread, which works for the lock's owner.)
inline bool GroundIsAway() { return platform::OnMainThread() && !platform::OwnsCityLock(); }

// The ground's copy while the windows are painted (a scroll, the view's visible terrain, the mini map's outline, the tilted camera's
// range), and for all that the main thread asks without the city. Null: with the city and not painting (input, tools and ticks ask the
// live terrain), the mod off, or no copy that is whole and of this picture; then the live terrain answers, and such a pick is counted.
// But not while GroundIsAway (a city's first picture has not come, or its changes went over the limit and the next whole packet has not):
// then there is no ground.
inline std::optional<scene::GroundDrawing::Surface> PaintedGround() {
    if (!g_groundScene || !(platform::Painting() || GroundIsAway())) return std::nullopt;
    const bool whole = g_groundScene->HasSurface();
    ++(whole ? g_groundScene->pickCount.prepared : g_groundScene->pickCount.live);
    if (!whole) return std::nullopt;
    return g_groundScene->drawing.CurrentSurface();
}

// SC4_SCENECHECK=1: in every picture drawn from prepared arrays the same arrays are also built from the live city and compared
// batch by batch, in the order they are drawn. Each difference is printed; the sums when the city view goes.
inline bool GroundSceneCheck() {
    static const bool on = std::getenv("SC4_SCENECHECK") != nullptr;
    return on;
}
inline void ReportGroundScene() {
    if (!g_groundScene || !GroundSceneCheck()) return;
    const auto line = [](const char* what, const sc4::cGroundScene::Count& count, unsigned builds) {
        std::fprintf(stderr, "scenecheck: %s: %u pictures prepared (%u builds), %u live (last: %s), %u differences\n", what, count.prepared, builds,
                     count.live, count.cause, count.differences);
    };
    line("shadows", g_groundScene->shadowCount, g_groundScene->drawing.shadowBuilds);
    std::fprintf(stderr, "scenecheck: terrain: %u draws from the copy as it was, %u after more came or live (last: %s), %u differences\n",
                 g_groundScene->terrainCount.prepared, g_groundScene->terrainCount.live, g_groundScene->terrainCount.cause, g_groundScene->terrainCount.differences);
    line("decals", g_groundScene->decalCount, g_groundScene->drawing.decalBuilds);
    const sc4::cGroundScene::Count& picks = g_groundScene->pickCount;
    std::fprintf(stderr, "scenecheck: picks while painting: %u from the copy, %u live, %u differences\n", picks.prepared, picks.live, picks.differences);
}
// SC4_SCENECHECK=1 also makes each pick on the copy a second time on the live terrain.
template <class Live>
void CheckPick(bool hit, const float* at, Live&& live) {
    if (!GroundSceneCheck() || !platform::OwnsCityLock()) return;
    float other[3] = {};
    if (live(other) == hit && (!hit || std::memcmp(other, at, sizeof other) == 0)) return;
    if (++g_groundScene->pickCount.differences <= 20)
        std::fprintf(stderr, "scenecheck: a pick on the copy differs: %d %.3f,%.3f,%.3f, live %.3f,%.3f,%.3f\n", hit, at[0], at[1], at[2], other[0], other[1], other[2]);
}

}  // namespace native
