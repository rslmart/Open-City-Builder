// The built-in visual effects (phase 21): Graphic Options choices, each off by default, applied to the 3D city view only. The
// renderer (cSC43DRender::Draw, both its exits) asks the driver for the extension below (Punt, like the backing store) once the
// city is drawn and before the windows over it are: the driver runs one pass over the view's rectangle that reads a copy of the
// picture and the depth buffer and writes the picture back. The windows drawn after it are untouched.
#pragma once
#include <cstdint>
#include <string>

namespace gd {

struct ViewEffectSettings {
    bool ambientOcclusion = false;   // darkens creases from the depth buffer (unsharp masking of the depth)
    bool sharpen = false;            // contrast-adaptive sharpening
    bool colorGrade = false;         // a gentle contrast / vibrance / warmth preset
    bool bloom = false;              // bright parts glow
    bool antiAliasing = false;       // smooth edges: how the drivers draw (CurrentAntiAliasing) and a smoothing along edges
    bool test = false;               // dev (SC4_VIEWFX=test): halves the picture, to see an effect never compounds
    bool depth = false;              // dev (SC4_VIEWFX=depth): the view distance as gray bands, the ambient occlusion as red
    // Whether the pass over the city view has anything to do.
    bool Any() const { return ambientOcclusion || sharpen || colorGrade || bloom || antiAliasing || test || depth; }
};
// The settings in force (the host sets them at start and when Graphic Options are accepted). SC4_VIEWFX=ao,sharpen,grade,bloom,aa,
// test (or "none") overrides whatever is set, for kits.
void SetViewEffectSettings(const ViewEffectSettings& settings);
ViewEffectSettings CurrentViewEffectSettings();
// "ao,sharpen,grade,bloom,aa" <-> settings (display.conf's effects= line)
ViewEffectSettings ParseViewEffects(const std::string& text);
std::string FormatViewEffects(const ViewEffectSettings& settings);

// The samples per pixel of the frame target: 4 with anti-aliasing on (8 look the same, and every Vulkan device has 4), else 1. The
// driver takes the most the device offers up to it (cHostGDriver::ApplyAntiAliasing). SC4_MSAA=1|2|4|8 overrides it, for kits.
int CurrentAntiAliasing();
// Whether a city is on screen (the host says so every frame; false at start). Only a city is drawn with anti-aliasing. The other
// screens are flat pictures with nothing to smooth, and the region view's map is drawn in tiles, each clipped to whole pixels: at a
// UI scale that puts a tile's edge inside a pixel, some of that pixel's samples would belong to no tile and stay black.
void SetCityOnScreen(bool city);
// The settings for the pass over the view on screen now: the ones in force, the anti-aliasing's smoothing only over a city.
ViewEffectSettings ActiveViewEffectSettings();

// The driver extension the renderer asks for with Punt(kViewEffectsExtension, &pointer).
constexpr std::uint32_t kViewEffectsExtension = 0x0cb2f0e1;   // a port code (not the original's)
class IViewEffects {
public:
    virtual ~IViewEffects() = default;
    // The renderer starts to draw the view. With anti-aliasing it goes into a target of its own with several samples per pixel, until
    // ApplyToView copies it into the frame. The renderer calls that for every view it began, whatever effects are on.
    virtual void BeginScene() = 0;
    // The view is complete: the effects in force over it. The view's rectangle in the game's (logical) coordinates, origin bottom-left
    // as SetViewport's; the scene's projection matrix (16 floats, row-major as cS3DCamera::ProjectionMatrix gives it) turns the depth buffer back into distances.
    virtual void ApplyToView(int x, int y, int width, int height, const float* projection) = 0;
};

// The shader's parameters (view_effects.glsl P0..P3), the same for both drivers.
struct ViewEffectParams {
    float p0[4];   // texel width, texel height, flags, frame width in pixels
    float p1[4];   // projection terms (row-major): m[10], m[11], m[14], m[15] (depth -> view distance)
    float p2[4];   // m[0] (x scale), ambient occlusion radius (pixels), its strength, sharpness
    float p3[4];   // color grade strength, bloom strength, how far above the ground its shadows are drawn (world units), 0
};
// The bloom passes' parameters (bloom.glsl B0, B1): the source's and the quarter-size target's texel sizes, the blur direction,
// the threshold and its knee.
struct BloomParams {
    float b0[4];
    float b1[4];
};
BloomParams MakeBloomParams(std::uint32_t sourceWidth, std::uint32_t sourceHeight, std::uint32_t targetWidth, std::uint32_t targetHeight,
                            float directionX, float directionY);
// The quarter-size bloom targets of a frame.
inline std::uint32_t BloomSize(std::uint32_t frame) { return frame / 4 > 0 ? frame / 4 : 1; }
enum : int { kFxAO = 1, kFxSharpen = 2, kFxGrade = 4, kFxBloom = 8, kFxTest = 16, kFxDepth = 32, kFxSmooth = 64 };
ViewEffectParams MakeViewEffectParams(const ViewEffectSettings& settings, std::uint32_t frameWidth, std::uint32_t frameHeight,
                                      const float* projection, float pixelScale);

}  // namespace gd
