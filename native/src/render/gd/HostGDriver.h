// cHostGDriver — what the port's window code asks of a graphics driver beyond cIGZGDriver: show the frame, read it back,
// the backing store and color-buffer extensions the renderer asks for (Punt), counters, and the facts about the device the
// configuration rules read (NativeConfigInfo). cGLGDriver (OpenGL 3.3) and cVKGDriver (Vulkan 1.1) answer it, so the game
// above them and the window code beside them do not name either.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "render/gd/CityCards.h"
#include "render/gd/GDriverBase.h"
#include "render/gd/IBackingStore.h"
#include "render/gd/ViewEffects.h"

namespace gd {

// Clear mask bits of the shipped driver (not GL's): colour 0x4000, depth 0x1000, stencil 0x2000.
constexpr std::uint32_t kClearColor = 0x4000, kClearDepth = 0x1000, kClearStencil = 0x2000;

// The graphics device as the configuration rules see it (the original asked its DirectX driver the same).
struct RendererFacts {
    std::string api;           // "OpenGL" / "Vulkan": the rules' SGL driver name
    std::string apiVersion;    // the API version the driver runs on (its SGL driver version)
    std::string vendor;        // the driver's vendor (driver name)
    std::string driverVersion;
    std::string card;          // the device's name
    int textureStages = 0;     // the image units a fragment can sample (capped at the era's 8 by the reader)
    bool dxt = false;          // S3TC / BC1-3 textures
    bool antiAliasing = false; // the device can draw with more than one sample per pixel
    float videoMemoryMB = 0;   // 0: not known here
    bool valid = false;
};
// The driver in use publishes its facts once it is made; the configuration rules read them.
void SetRendererFacts(const RendererFacts& facts);
const RendererFacts& CurrentRendererFacts();

class cHostGDriver : public cGDriverBase {
public:
    // Finishes the frame and shows it: the frame target scaled into the window's rectangle (`x`, `y` from the window's top-left,
    // `w` x `h`, all in window pixels; `windowWidth` x `windowHeight` = the window's pixel size), black around it. The OpenGL
    // driver draws into the default framebuffer and the caller swaps; the Vulkan driver presents to its swapchain itself.
    virtual void PresentFrame(int x, int y, int w, int h, int windowWidth, int windowHeight) = 0;
    // The caller swapped the window (OpenGL): the driver binds its frame target again. PresentFrame leaves the default
    // framebuffer bound, so the swap sees the window's own framebuffer.
    virtual void FrameSwapped() {}
    // The texture work the simulation thread queued (built-in mod "simthread"), run on the main thread in order. Drivers without
    // the queue: nothing.
    virtual void RunUploads() {}
    // The frame target's pixels, top-left origin, B, G, R, A bytes.
    virtual bool ReadBack(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) = 0;
    virtual IBackingStore* BackingStore() = 0;
    virtual std::uint32_t PixelWidth() const = 0;
    virtual std::uint32_t PixelHeight() const = 0;
    virtual std::uint32_t DrawCalls() const = 0;
    virtual std::uint32_t PipelineCount() const = 0;
    // The device is going away (the window closes, or the process exits with windows still alive): texture and target deletes
    // after this only forget their objects.
    virtual void DetachContext() = 0;
    // "OpenGL" or "Vulkan", for the session log and the kits.
    virtual const char* ApiName() const = 0;
    // The device as the configuration rules see it.
    virtual RendererFacts Facts() const = 0;

    // The renderer's driver-extension query (cSC43DRender::StaticSetGDriver): 0x669565fe is the buffer-region extension, i.e. the
    // backing store the static city view is kept in; 0xe69bfe2a the color-buffer extension (cSC43DRender's snapshots).
    bool Punt(std::uint32_t code, void* data) override {
        if (code == 0x669565fe && data && !std::getenv("SC4_NOBACKINGSTORE")) {   // SC4_NOBACKINGSTORE=1: A/B without it
            *static_cast<void**>(data) = BackingStore();
            return true;
        }
        if (code == kViewEffectsExtension && data) {   // the built-in visual effects (phase 21)
            IViewEffects* effects = ViewEffects();
            *static_cast<IViewEffects**>(data) = effects;
            return effects != nullptr;
        }
        if (code == kCityCardsExtension && data) {   // the built-in mod "modernbase"
            ICityCards* cards = CityCards();
            *static_cast<ICityCards**>(data) = cards;
            return cards != nullptr;
        }
        if (code == kDepthOffsetExtension && data) {
            mirror_.depthOffset = *static_cast<const int*>(data);
            return true;
        }
        if (code == 0xe69bfe2a && data && colorBufferExtension_) {
            *static_cast<void**>(data) = colorBufferExtension_;
            return true;
        }
        return cGDriverBase::Punt(code, data);
    }
    // The built-in visual effects' pass over the city view (ViewEffects.h); null: the driver has none.
    virtual IViewEffects* ViewEffects() { return nullptr; }
    // The static view in the card's memory (CityCards.h); null: the driver has none.
    virtual ICityCards* CityCards() { return nullptr; }
    // The region's pictures (built-in mod "simthread", sc4/RegionViewThumbnail.h): a cleared target of four samples, each shaded by itself, takes the
    // frame's place until EndFourSamples. `places`: where the samples lie in a pixel, 0 to 1 from its bottom left. False: the driver or the card has
    // no such target, and all is as before. ReadBack then reads what ResolveFourSamples last put into the frame: the colours, a pixel's four made one;
    // the samples and their depth stay.
    virtual bool BeginFourSamples(float (&)[4][2]) { return false; }
    virtual bool ResolveFourSamples() { return false; }
    virtual void EndFourSamples() {}
    // Takes CurrentAntiAliasing() (ViewEffects.h): true when the samples per pixel changed. The target the city is drawn into and the backing store
    // are then new and empty, so the caller has everything drawn again.
    virtual bool ApplyAntiAliasing() { return false; }
    // The samples per pixel in use (1: no anti-aliasing).
    virtual int Samples() const { return 1; }
    // The color-buffer extension object the host provides (it reads this driver's frame back); the driver does not own it.
    void SetColorBufferExtension(void* extension) { colorBufferExtension_ = extension; }

    // The player chose the Software renderer and the device renders on the CPU: the driver's mode reports itself
    // unaccelerated (+0x30), as the original's software driver did. Set before Create.
    static void SetSoftwareRendering(bool on);
    static bool SoftwareRendering();
    // debug: skip every draw whose first stage is not this texture (SC4_ONLYMODEL)
    static void SetDebugOnlyTexture(std::uint32_t id);
    static std::uint32_t DebugOnlyTexture();

private:
    void* colorBufferExtension_ = nullptr;
};

}  // namespace gd
