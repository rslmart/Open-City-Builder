// The picture steps of the city's region view thumbnail (SC4WriteCityRegionViewThumbnail, sc4/RegionViewThumbnail.h): the
// four jittered snapshots averaged into one (SC4Make4PtAntialiasedImage, i386 0x001581f6), the cut to a rectangle
// (SC4CropImage, i386 0x001573f0) and the scan that makes the city's pixels opaque and finds the first row they reach.
//
// Quirks kept:
//  * SC4Make4PtAntialiasedImage averages only the color bytes (each masked with 0xfcfcfc, the low two bits summed apart): every
//    pixel of the result has alpha 0, and the opaque scan below sets it. The rounding constant is 2, not 0x020202, so only the
//    blue byte is rounded; red and green are truncated.
//  * The opaque scan counts a pixel as the city's when the OR of its three color bytes is above 3 (not their sum or maximum).
#pragma once
#include <cstdint>

#include "gz/Buffer.h"

namespace sc4 {

// The graphic system's new buffers (SL::spGS vslot 0x10 CreateBuffer): an uninitialized buffer with one reference.
class IThumbnailBufferSource {
public:
    virtual ~IThumbnailBufferSource() = default;
    virtual bool CreateBuffer(cIGZBuffer** out) = 0;
};

// The rectangle SC4WriteCityRegionViewThumbnail (i386 0x0015856e) photographs, from the viewport's top: the city, aimed at the viewport's
// center, with a pixel more on each side. Port: in the camera's pixels, `pixelScale` (DevicePixelScale) to one of the viewport's, in which the
// city has the original's size whatever the UI scale. They are the frame's own, except across a frame that the smallest game resolution
// (800x600) stretches. Known limit: what does not fit into the frame is black. `citySizeType` is GetCitySizeType, 0..3.
struct RegionViewThumbnailArea { int left, width, height; };
RegionViewThumbnailArea SC4RegionViewThumbnailArea(int viewportWidth, int viewportHeight, float pixelScale, int citySizeType);

// Port: where a pixel of a window axis of `units`, `perUnit` pixels to a unit, lies in a frame of `framePixels`: pixel * scale + shift. The
// window's size is rounded to whole units, so the two lengths can differ by a few pixels: they are then the same pixels, about one center.
struct FrameAxis { double scale; int shift; };
FrameAxis SC4FrameAxis(int units, float perUnit, int framePixels);

// SC4CropImage: `rect` of `image` as a new buffer of the same color type (one reference); `image` itself (AddRef'd) when the
// rectangle is its whole area; null when no buffer could be made or locked.
cIGZBuffer* SC4CropImage(IThumbnailBufferSource& graphics, cIGZBuffer* image, const cRZRect& rect);

// SC4Make4PtAntialiasedImage: the average of four same-sized ARGB8888 snapshots in a new ARGB8888 buffer (one reference); null
// when the buffer could not be made. A snapshot that cannot be locked leaves the new buffer unfilled.
cIGZBuffer* SC4Make4PtAntialiasedImage(IThumbnailBufferSource& graphics, cIGZBuffer* const images[4]);

// The scan in SC4WriteCityRegionViewThumbnail (i386 0x00158f.., Lock 0x8080): every pixel whose color bytes OR to more than 3
// gets alpha 0xff, and `top` is the first row holding one (0 when none does). False when the image cannot be locked.
bool SC4MarkRegionViewThumbnailOpaque(cIGZBuffer* image, int& top);

}  // namespace sc4
