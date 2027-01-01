// cVKGDriver — cIGZGDriver on Vulkan 1.1, cGLGDriver's twin: the same state mirror (cGDriverBase), texture table, stage records
// and shader logic (gd.vert / gd.frag are the GL driver's GLSL), drawing into a persistent frame target (colour + depth) that
// PresentFrame scales into the window's swapchain. What differs is only how the work reaches the device: the draws are recorded
// into one command buffer per frame (two frames in flight), their vertices, indices and state appended to a per-frame stream,
// the GL driver's program variants are pipelines specialized by constants, and each texture keeps a descriptor set per sampler.
//
// The host (the window code) owns the window: it hands over the loader entry point, the instance extensions its surface needs and
// a function that makes the surface. Without a surface (a hidden window: the kits) there is no swapchain and PresentFrame only
// finishes the frame.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "render/gd/HostGDriver.h"
#include "render/gd/VideoModes.h"
#include "render/vk/VkApi.h"

namespace gd {

struct VulkanHost {
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    std::vector<std::string> instanceExtensions;   // the window system's surface extensions
    // Makes the window's surface on the instance; empty or VK_NULL_HANDLE: no swapchain (frames are drawn, never shown).
    std::function<VkSurfaceKHR(VkInstance)> createSurface;
    bool vsync = true;
};

class cVKGDriver final : public cHostGDriver {
public:
    // `width` x `height` is the game's (logical) resolution, the frame target `pixelWidth` x `pixelHeight` (0: the same), as in
    // cGLGDriver::Create. Null with `why` filled when Vulkan cannot run the game here (no loader, no 1.1 device with the formats
    // and features needed, a call failed): the caller takes the OpenGL driver then.
    static std::unique_ptr<cVKGDriver> Create(const VulkanHost& host, std::uint32_t width, std::uint32_t height, std::uint32_t pixelWidth,
                                              std::uint32_t pixelHeight, IModeSource* modes, std::string& why);
    ~cVKGDriver() override;

    // ---- cHostGDriver ----
    void PresentFrame(int x, int y, int w, int h, int windowWidth, int windowHeight) override;
    bool ReadBack(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) override;
    IBackingStore* BackingStore() override;
    std::uint32_t PixelWidth() const override;
    std::uint32_t PixelHeight() const override;
    std::uint32_t DrawCalls() const override;
    std::uint32_t PipelineCount() const override;
    void DetachContext() override;   // waits for the device and destroys everything Vulkan (before the window goes)
    const char* ApiName() const override { return "Vulkan"; }
    IViewEffects* ViewEffects() override;
    bool ApplyAntiAliasing() override;
    int Samples() const override;
    RendererFacts Facts() const override;
    // Validation messages of the error severity seen so far (SC4_VKVALIDATE=1 turns the layer on).
    std::uint32_t ValidationErrors() const;

    // ---- cIGZGDriver ----
    void Clear(std::uint32_t mask) override;
    void ClearColor(float r, float g, float b, float a) override;
    void ColorMask(bool enable) override;
    void DepthFunc(eGDTestFunc func) override;
    void DepthMask(bool enable) override;
    void BlendFunc(eGDBlend src, eGDBlend dst) override;
    void AlphaFunc(eGDTestFunc func, float ref) override;
    void Enable(eGDDriverState state) override;
    void Disable(eGDDriverState state) override;
    void MatrixMode(eGDMatrixTarget target) override;
    void LoadMatrix(const float* m) override;
    void LoadIdentity() override;
    void InterleavedArrays(eGDVertexFormat format, int stride, const void* data) override;
    void DrawArrays(eGDPrimType mode, int first, int count) override;
    void DrawElements(eGDPrimType mode, int count, eGDType indexType, const void* indices) override;
    void Flush() override;
    void SetViewport() override;
    void SetViewport(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) override;
    void GetViewport(std::uint32_t out[4]) override;
    int VertexFormatStride(eGDVertexFormat format) const override;
    int GetError() override;
    int CountVideoModes() override;
    bool GetVideoModeInfo(std::uint32_t index, sGDMode& mode) override;
    bool GetVideoModeInfo(sGDMode& mode) override;
    bool SetVideoMode(int mode, void* window, bool windowed, bool vsync) override;

    void GenTextures(int count, std::uint32_t* ids) override;
    void DeleteTextures(int count, const std::uint32_t* ids) override;
    bool IsTexture(std::uint32_t texture) override;
    void BindTexture(eGDTextureTarget target, std::uint32_t texture) override;
    void TexParameter(eGDTextureTarget target, eGDTextureParamType param, eGDTextureParam value) override;
    void TexEnv(eGDTextureEnvTarget target, eGDTextureEnvParamType param, eGDTextureEnvModeParam mode) override;
    void TexEnv(eGDTextureEnvTarget target, eGDTextureEnvParamType param, const float* values) override;
    void SetCombiner(const cGDCombiner& combiner, std::uint32_t stage) override;
    void TexStage(std::uint32_t stage) override;
    void TexStageCoord(eGDTexCoordSource source) override;
    void TexStageMatrix(const float* m, std::uint32_t a, std::uint32_t b, eGDTexMatFlags flags) override;
    void ColorMultiplier(float r, float g, float b) override;
    void AlphaMultiplier(float a) override;
    void SetTexture(std::uint32_t texture, std::uint32_t stage) override;
    std::uint32_t GetTexture(std::uint32_t stage) const override;
    std::uint32_t CreateTexture(eGDInternalTextureFormat format, std::uint32_t width, std::uint32_t height, std::uint32_t mipLevels, eGDTextureHintFlags hint) override;
    void LoadTextureLevel(std::uint32_t texture, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, eGDTextureFormat format, eGDType type, std::uint32_t rowLength, const void* pixels) override;

private:
    cVKGDriver();
    void MarkStage(bool enabled);
    void Encode(VkPrimitiveTopology topology, const std::uint8_t* vertices, int vertexCount, const std::uint16_t* indices, int indexCount);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace gd
