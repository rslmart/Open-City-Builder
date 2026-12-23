// The ground's scene of the city on the screen (built-in mod "simthread"; sc4/GroundScene.h). Null while the mod is off.
#pragma once

#include <cstdio>
#include <cstdlib>

#include "sc4/GroundScene.h"

namespace sc4 { class cSC43DRender; }

namespace native {

inline sc4::cGroundScene* g_groundScene = nullptr;

// The next picture's packet, with the city lock (app/NativeModelMaker.cpp).
void ExtractGroundScene(sc4::cSC43DRender& render);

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
}

}  // namespace native
