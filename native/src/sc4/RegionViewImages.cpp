// The region view thumbnail's picture steps (see RegionViewImages.h).
#include "sc4/RegionViewImages.h"

#include <cmath>

namespace sc4 {
namespace {
cIGZBuffer::eLockFlags Flags(std::uint32_t flags) { return static_cast<cIGZBuffer::eLockFlags>(flags); }
// The snapshot below the frame's center and its width, per city size (i386 0x00845980 / 0x0084598c).
// Port (phase 14): a fourth entry for size code 3, the 512-cell city, twice the large one.
constexpr int kSnapshotPixelBottomHeights[4] = {32, 64, 128, 256};
constexpr int kSnapshotPixelWidths[4] = {128, 256, 512, 1024};
}  // namespace

RegionViewThumbnailArea SC4RegionViewThumbnailArea(int viewportWidth, int viewportHeight, float pixelScale, int citySizeType) {
    const auto half = [&](int viewport) { return static_cast<int>(std::lround(static_cast<float>(viewport) * pixelScale)) / 2; };
    const int width = kSnapshotPixelWidths[citySizeType] + 2;
    return {half(viewportWidth) - width / 2, width, half(viewportHeight) + kSnapshotPixelBottomHeights[citySizeType]};
}

FrameAxis SC4FrameAxis(int units, float perUnit, int framePixels) {
    if (units <= 0) return {1.0, 0};
    const int pixels = static_cast<int>(std::lround(static_cast<float>(units) * perUnit));
    if (std::fabs(static_cast<float>(framePixels - pixels)) <= 3.0f * perUnit) return {1.0, framePixels / 2 - pixels / 2};
    return {double(framePixels) / pixels, 0};
}

// i386 0x001573f0
cIGZBuffer* SC4CropImage(IThumbnailBufferSource& graphics, cIGZBuffer* image, const cRZRect& rect) {
    const cRZRect* area = image->GetBufferArea();
    if (rect.left == area->left && rect.top == area->top && rect.right == area->right && rect.bottom == area->bottom) {
        image->AddRef();
        return image;
    }
    cIGZBuffer* cropped = nullptr;
    if (!graphics.CreateBuffer(&cropped) || !cropped) return nullptr;
    const cGZBufferColorType type = image->GetColorType();
    std::uint32_t bits = 0;
    switch (type.type) {
        case 2: bits = 8; break;
        case 3: case 4: case 5: case 6: case 7: bits = 0x10; break;
        case 8: case 9: bits = 0x20; break;
        default: bits = 0; break;
    }
    if (cropped->Init(static_cast<std::uint32_t>(rect.right - rect.left), static_cast<std::uint32_t>(rect.bottom - rect.top),
                      cGZBufferColorType{type.type, bits}) &&
        cropped->Lock(Flags(0x8010))) {
        cropped->Blt(image, rect, *cropped->GetBufferArea(), nullptr);
        cropped->Unlock(Flags(0x8010));
        return cropped;
    }
    cropped->Release();
    return nullptr;
}

// i386 0x001581f6
cIGZBuffer* SC4Make4PtAntialiasedImage(IThumbnailBufferSource& graphics, cIGZBuffer* const images[4]) {
    const cRZRect area = *images[0]->GetBufferArea();
    const int width = area.right - area.left, height = area.bottom - area.top;
    cIGZBuffer* average = nullptr;
    if (!graphics.CreateBuffer(&average) || !average) return nullptr;
    if (!average->Init(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), cGZBufferColorType{kBufferColorARGB8888, 0x20})) {
        average->Release();
        return nullptr;
    }
    if (average->Lock(Flags(0x8040))) {
        if (images[0]->Lock(Flags(0x40))) {
            if (images[1]->Lock(Flags(0x40))) {
                if (images[2]->Lock(Flags(0x40))) {
                    if (images[3]->Lock(Flags(0x40))) {
                        auto* out = static_cast<std::uint8_t*>(average->GetColorSurfaceBits());
                        auto* a = static_cast<const std::uint8_t*>(images[0]->GetColorSurfaceBits());
                        auto* b = static_cast<const std::uint8_t*>(images[1]->GetColorSurfaceBits());
                        auto* c = static_cast<const std::uint8_t*>(images[2]->GetColorSurfaceBits());
                        auto* d = static_cast<const std::uint8_t*>(images[3]->GetColorSurfaceBits());
                        const std::uint32_t outStride = average->GetColorSurfaceStride();
                        const std::uint32_t aStride = images[0]->GetColorSurfaceStride(), bStride = images[1]->GetColorSurfaceStride();
                        const std::uint32_t cStride = images[2]->GetColorSurfaceStride(), dStride = images[3]->GetColorSurfaceStride();
                        for (int y = 0; y < height; ++y) {
                            auto* o = reinterpret_cast<std::uint32_t*>(out);
                            auto* pa = reinterpret_cast<const std::uint32_t*>(a);
                            auto* pb = reinterpret_cast<const std::uint32_t*>(b);
                            auto* pc = reinterpret_cast<const std::uint32_t*>(c);
                            auto* pd = reinterpret_cast<const std::uint32_t*>(d);
                            for (int x = 0; x < width; ++x) {
                                const std::uint32_t high = (pa[x] & 0xfcfcfc) + (pb[x] & 0xfcfcfc) + (pc[x] & 0xfcfcfc) + (pd[x] & 0xfcfcfc);
                                const std::uint32_t low = ((pa[x] & 0x30303) + (pb[x] & 0x30303) + (pc[x] & 0x30303) + 2 + (pd[x] & 0x30303)) & 0xc0c0c;
                                o[x] = (high + low) >> 2;
                            }
                            out += outStride;
                            a += aStride;
                            b += bStride;
                            c += cStride;
                            d += dStride;
                        }
                        images[3]->Unlock(Flags(0x40));
                    }
                    images[2]->Unlock(Flags(0x40));
                }
                images[1]->Unlock(Flags(0x40));
            }
            images[0]->Unlock(Flags(0x40));
        }
        average->Unlock(Flags(0x8040));
    }
    return average;
}

bool SC4MarkRegionViewThumbnailOpaque(cIGZBuffer* image, int& top) {
    top = 0;
    if (!image->Lock(Flags(0x8080))) return false;
    const cRZRect* area = image->GetBufferArea();
    const int width = area->right - area->left, height = area->bottom - area->top;
    bool found = false;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::uint32_t pixel = image->GetPixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
            if (((pixel & 0xff) | (pixel >> 16 & 0xff) | (pixel >> 8 & 0xff)) > 3) {
                image->SetPixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y), pixel | 0xff000000);
                // the original also keeps the left, right and bottom extent here; only the top row is used
                if (!found || y <= top) top = y;
                found = true;
            }
        }
    }
    image->Unlock(Flags(0x8080));
    return true;
}

}  // namespace sc4
