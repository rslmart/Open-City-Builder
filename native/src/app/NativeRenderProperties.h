// SL::spRenderProperties read by index (the table of sc4/RenderPropertyDefaults.inc), falling back to the table's default
// before the application has made the properties. Graphics Rules.sgr and the Graphic Options write them
// (sc4/ConfigRuleManager.cpp).
#pragma once
#include <cstdint>

#include "sc4/RenderProperties.h"
#include "sc4/ServiceLocator.h"

namespace native {

inline sc4::cSC4RenderProperties* RenderProperties() { return dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties); }
inline bool RenderBool(std::uint32_t index) {
    sc4::cSC4RenderProperties* p = RenderProperties();
    if (p && p->NumBoolProperties() > index) return p->BoolValue(index);
    return sc4::DefaultRenderProperties().bools[index].value;
}
inline std::int32_t RenderInt(std::uint32_t index) {
    sc4::cSC4RenderProperties* p = RenderProperties();
    if (p && p->NumIntProperties() > static_cast<std::int32_t>(index)) return p->IntValue(index);
    return sc4::DefaultRenderProperties().ints[index].value;
}
inline float RenderFloat(std::uint32_t index) {
    sc4::cSC4RenderProperties* p = RenderProperties();
    if (p && p->NumFloatProperties() > static_cast<std::int32_t>(index)) return p->FloatValue(index);
    return sc4::DefaultRenderProperties().floats[index].value;
}

// bool indices
constexpr std::uint32_t kRenderWaterEffects = 3;   // the shore ripples (cSTEWaterRipple::Update)
constexpr std::uint32_t kRenderUseOverlayCulling = 27;
constexpr std::uint32_t kRenderIntStringTextureCacheSize = 23;   // KB (the glyph texture manager's string cache)
constexpr std::uint32_t kRenderShadows = 9, kRenderUseSecondStage = 11;   // the shadow pass (cSTEOverlayManager::DrawOverlays)
constexpr std::uint32_t kRenderTerrain = 15;    // the terrain draws (cSTETerrainView3D::Update)
constexpr std::uint32_t kRenderSnapshot = 28;   // set by the region view thumbnail for its frames
constexpr std::uint32_t kRenderPreferOpaque = 33;   // cSLBuffer loads the group-1 (opaque) bitmap
// int indices
constexpr std::uint32_t kRenderShadowDebug = 4, kRenderShadowQuality = 12, kRenderModelLODOffset = 22;
// float indices
constexpr std::uint32_t kRenderShadowModelThreshold = 7, kRenderModelThreshold = 9;

}  // namespace native
