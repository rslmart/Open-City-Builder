// Occupant shadows on the native Metal application: the recovered cSTEOverlayManager keeps the shadow decals the model maker adds
// (AddShadow projects the model along the light with the recovered lighting manager); a view object after the terrain draws them as
// terrain-conforming triangles whose texture coordinates are the overlay's shadow matrix applied to the world position.
#pragma once

#include <cstdint>

#include "render/scene/GroundArrays.h"

namespace sc4 { class cSC43DRender; class cSTETerrain; class IShadowOverlay; class cSTEOverlayManager; }

namespace native {

// Creates the overlay manager for this terrain and puts its drawing in the render (once per city view).
void AttachShadowOverlay(sc4::cSC43DRender& render, sc4::cSTETerrain& terrain);
void DetachShadowOverlay();   // the closing city's overlay manager goes (its models removed their shadows first)
// The model maker's view of it (null before AttachShadowOverlay).
sc4::IShadowOverlay* TheShadowOverlay();
// What an occupant's placeable object does with the overlay ids it was given (models rebuilt / occupant hidden).
void RemoveShadowOverlay(std::uint32_t id);
void SetShadowOverlayEnabled(std::uint32_t id, bool enabled);

// The pass as the next picture will draw it, with these row tables of the terrain view; and the manager of its model shadows.
scene::ShadowView NextShadowView(const scene::ViewRows& rows);
sc4::cSTEOverlayManager* ShadowOverlayManager();

// The kept shadow arrays (built-in mod "keptshadows"), counted since the start of the process. SC4_SHADOWCHECK=1 also builds fresh
// arrays in every picture that would draw the kept ones, compares the two and prints each difference.
struct KeptShadowStats {
    unsigned pictures = 0, rebuilds = 0, differences = 0;
    const char* cause = "";   // of the last rebuild
};
const KeptShadowStats& KeptShadows();

}  // namespace native
