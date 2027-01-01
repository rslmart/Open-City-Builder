#include "render/gd/VKGDriver.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>

#include "platform/LiveCount.h"
#include "render/GDIndexOps.h"
#include "render/SimGL.h"
#include "render/TextureStageData.h"
#include "render/dx7/dx7_to_metal_bridge.h"
#include "render/gd/TextureTable.h"

namespace gd {

namespace {

// gd.vert / gd.frag compiled to SPIR-V by the build (scripts/build_linux_game.sh: glslangValidator --vn)
#include "vk_gd_vert.inc"
#include "vk_gd_frag.inc"
#include "vk_gd_bounds_geom.inc"
#include "vk_gd_ms_bounds_frag.inc"
#include "vk_gd_ms_frag.inc"
#include "vk_fx_vert.inc"
#include "vk_fx_frag.inc"
#include "vk_fx_ms_frag.inc"
#include "vk_bloom_bright_frag.inc"
#include "vk_bloom_blur_frag.inc"

using vkapi::Functions;

// A Vulkan structure with its type set and every other field zero.
template <class T> T Make(VkStructureType type) {
    T v{};
    v.sType = type;
    return v;
}
using vkapi::ResultName;

constexpr int kFrames = 2;                                   // frames in flight
constexpr VkFormat kColorFormat = VK_FORMAT_B8G8R8A8_UNORM;   // the frame target and every uncompressed texture (the table's BGRA8)
constexpr VkDeviceSize kChunkBytes = 32ull << 20;            // one piece of a frame's stream
constexpr VkDeviceSize kFlushBytes = 64ull << 20;            // a frame that streamed this much is run before it streams more
constexpr VkDeviceSize kBlockBytes = 64ull << 20;            // one block of device memory images are placed in
constexpr std::uint32_t kSetsPerPool = 4096;

// The game's textures alive in the driver and their size, on the scenario verb `live` row: the OpenGL driver's counters (gltex,
// gltex_kb), so the leak kits read either driver the same way.
std::atomic<long>& LiveTextures() { static std::atomic<long>& n = platform::LiveCount("gltex"); return n; }
std::atomic<long>& LiveTextureKB() { static std::atomic<long>& n = platform::LiveCount("gltex_kb"); return n; }
// The driver's own memory on the same row: the frames' streams and the device memory blocks images are placed in (MB).
std::atomic<long>& StreamMB() { static std::atomic<long>& n = platform::LiveCount("vkstream_mb"); return n; }
std::atomic<long>& ImageHeapMB() { static std::atomic<long>& n = platform::LiveCount("vkheap_mb"); return n; }
long TextureKB(std::uint32_t format, std::uint32_t w, std::uint32_t h, std::uint32_t levels) {
    std::uint64_t bytes = 0;
    for (std::uint32_t l = 0; l < levels; ++l) {
        const std::uint32_t lw = std::max<std::uint32_t>(1, w >> l), lh = std::max<std::uint32_t>(1, h >> l);
        if (format == kFmtDXT1 || format == kFmtDXT3 || format == kFmtDXT5)
            bytes += std::uint64_t((lw + 3) / 4) * ((lh + 3) / 4) * (format == kFmtDXT1 ? 8 : 16);
        else
            bytes += std::uint64_t(lw) * lh * 4;
    }
    return long((bytes + 1023) / 1024);
}

struct DebugSwitches {
    bool red = std::getenv("SC4_GDRED") != nullptr;
    std::uint32_t mode = std::getenv("SC4_GDMODE") ? static_cast<std::uint32_t>(std::atoi(std::getenv("SC4_GDMODE"))) : 0u;
    bool noCull = std::getenv("SC4_GDNOCULL") != nullptr;
    bool noDepth = std::getenv("SC4_GDNODEPTH") != nullptr;
};
const DebugSwitches& Debug() {
    static const DebugSwitches switches;
    return switches;
}

VkBlendFactor Factor(eGDBlend b) {
    static const VkBlendFactor table[11] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    return b < 11 ? table[b] : VK_BLEND_FACTOR_ONE;
}
VkCompareOp Compare(eGDTestFunc f) {
    static const VkCompareOp table[8] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
                                         VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    return table[f & 7];
}
VkFormat TextureFormat(std::uint32_t format) {
    if (format == kFmtDXT1) return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    if (format == kFmtDXT3) return VK_FORMAT_BC2_UNORM_BLOCK;
    if (format == kFmtDXT5) return VK_FORMAT_BC3_UNORM_BLOCK;
    return kColorFormat;
}

// One texture stage as the D3D texture-stage states describe it (cTextureStageData::Apply* emit these): cGLGDriver's StageCfg.
struct StageCfg {
    std::uint32_t texture = 0;
    int colorOp = 1, colorArg1 = 2, colorArg2 = 1, alphaOp = 1, alphaArg1 = 2, alphaArg2 = 1;   // the shim's start-up values
    int magFilter = 1, minFilter = 1, mipFilter = 1, addressU = 1, addressV = 1;
    bool Active() const { return colorOp > 1; }
    StageCfg Blended() const { StageCfg c = *this; c.magFilter = c.minFilter = 2; return c; }
    std::uint32_t SamplerKey() const {
        return std::uint32_t(magFilter) | std::uint32_t(minFilter) << 4 | std::uint32_t(mipFilter) << 8 | std::uint32_t(addressU) << 12 |
               std::uint32_t(addressV) << 16;
    }
};

// Everything a pipeline is made from (cGLGDriver's ProgramKey plus the fixed-function state OpenGL sets per draw).
struct PipelineKey {
    std::uint8_t alphaTest, alphaFunc, on[2], ops[2][6];
    std::uint8_t blend, blendSrc, blendDst, depthTest, depthWrite, depthFunc, cull, topology;
    std::uint8_t layout;      // 0: V3F_T2F (no colour), 1: colour, then texture coordinates by stride
    std::uint8_t mark;        // DrawMark
    std::uint8_t samples;     // per pixel of the target drawn into
    std::uint8_t layer;       // LayerOf
    std::uint32_t stride;
    bool operator<(const PipelineKey& o) const { return std::memcmp(this, &o, sizeof *this) < 0; }
};
static_assert(sizeof(PipelineKey) == 32, "PipelineKey is compared as bytes");

// Device memory blocks that images are placed in (first fit, freed ranges merged): a vkAllocateMemory per texture would run into
// the device's allocation limit (4096 on many drivers) long before the game's texture count.
struct Placement {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::uint32_t block = ~0u;
    VkDeviceSize offset = 0, size = 0;
};
class ImageHeap {
public:
    void Init(const Functions* f, VkDevice d) { f_ = f; device_ = d; }
    bool Place(std::uint32_t type, VkDeviceSize bytes, VkDeviceSize align, Placement& out) {
        if (bytes > kBlockBytes) {   // a dedicated allocation
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, bytes, type};
            if (f_->vkAllocateMemory(device_, &ai, nullptr, &out.memory) != VK_SUCCESS) return false;
            ImageHeapMB() += long(bytes >> 20);
            out.block = ~0u;
            out.offset = 0;
            out.size = bytes;
            return true;
        }
        for (int pass = 0; pass < 2; ++pass) {
            for (std::uint32_t b = 0; b < blocks_.size(); ++b) {
                Block& k = blocks_[b];
                if (k.type != type || !k.memory) continue;
                for (auto it = k.free.begin(); it != k.free.end(); ++it) {
                    const VkDeviceSize start = (it->first + align - 1) / align * align;
                    if (start + bytes > it->first + it->second) continue;
                    const VkDeviceSize freeStart = it->first, freeEnd = it->first + it->second;
                    k.free.erase(it);
                    if (start > freeStart) k.free[freeStart] = start - freeStart;
                    if (start + bytes < freeEnd) k.free[start + bytes] = freeEnd - (start + bytes);
                    out = Placement{k.memory, b, start, bytes};
                    return true;
                }
            }
            if (pass == 0) {   // a new block
                Block k;
                k.type = type;
                VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, kBlockBytes, type};
                if (f_->vkAllocateMemory(device_, &ai, nullptr, &k.memory) != VK_SUCCESS) return false;
                ImageHeapMB() += long(kBlockBytes >> 20);
                k.free[0] = kBlockBytes;
                blocks_.push_back(std::move(k));
            }
        }
        return false;
    }
    void Release(const Placement& p) {
        if (p.block == ~0u) {
            if (p.memory) { f_->vkFreeMemory(device_, p.memory, nullptr); ImageHeapMB() -= long(p.size >> 20); }
            return;
        }
        auto& free = blocks_[p.block].free;
        VkDeviceSize start = p.offset, size = p.size;
        auto next = free.lower_bound(start);
        if (next != free.end() && start + size == next->first) { size += next->second; next = free.erase(next); }
        if (next != free.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == start) { prev->second += size; return; }
        }
        free[start] = size;
    }
    void Destroy() {
        for (Block& k : blocks_)
            if (k.memory) { f_->vkFreeMemory(device_, k.memory, nullptr); ImageHeapMB() -= long(kBlockBytes >> 20); }
        blocks_.clear();
    }

private:
    struct Block {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::uint32_t type = 0;
        std::map<VkDeviceSize, VkDeviceSize> free;
    };
    const Functions* f_ = nullptr;
    VkDevice device_ = VK_NULL_HANDLE;
    std::vector<Block> blocks_;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    Placement memory;
};

struct Texture {
    Image image;
    std::uint32_t format = 0, levels = 1, width = 0, height = 0;
    long kb = 0;
    std::uint64_t lastDrawn = ~0ull;   // the command segment that last sampled it
    struct Set { std::uint32_t sampler; VkDescriptorSet set; VkDescriptorPool pool; };
    std::vector<Set> sets;             // one per sampler it was drawn with
};

// A host-visible buffer a frame streams vertices, indices, shader state and texture uploads through.
struct Chunk {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::uint8_t* mapped = nullptr;
    VkDeviceSize size = 0;
    VkDescriptorSet stateSet = VK_NULL_HANDLE;   // the state block as a dynamic uniform buffer in this chunk
    std::uint32_t idle = 0;                      // frames since it was last used
};

struct Frame {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer upload = VK_NULL_HANDLE, draw = VK_NULL_HANDLE;
    bool uploadOpen = false, drawOpen = false;
    VkFence fence = VK_NULL_HANDLE;
    bool submitted = false;
    VkSemaphore acquired = VK_NULL_HANDLE;
    std::vector<Chunk> chunks;
    std::size_t chunk = 0;      // the chunk being filled
    VkDeviceSize pos = 0;       // within it
    std::size_t chunksUsed = 0;
    VkDeviceSize streamed = 0;  // bytes since the slot was recycled
    std::vector<std::function<void()>> deletes;   // run once the frame's work is done
};

VKAPI_ATTR VkBool32 VKAPI_CALL OnValidation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++*static_cast<std::atomic<std::uint32_t>*>(user);
    std::fprintf(stderr, "vulkan validation: %s\n", data && data->pMessage ? data->pMessage : "?");
    return VK_FALSE;
}

}  // namespace

struct cVKGDriver::Impl {
    Functions f;
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    std::atomic<std::uint32_t> validationErrors{0};
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
    bool vsync = true;
    bool gone = false;   // DetachContext: nothing Vulkan from here on
    ImageHeap heap;

    std::uint32_t width = 0, height = 0;             // the game's (logical) resolution
    std::uint32_t pixelWidth = 0, pixelHeight = 0;   // the frame target
    int PX(std::uint32_t x) const { return int(std::lround(double(x) * pixelWidth / width)); }
    int PY(std::uint32_t y) const { return int(std::lround(double(y) * pixelHeight / height)); }

    // What the game draws into: a color and a depth image with `samples` samples per pixel, and the pass over them.
    struct Target {
        Image color, depth;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkRenderPass pass = VK_NULL_HANDLE;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    };
    // `frame` and `scene`: as cGLGDriver's (the scene target exists with anti-aliasing only, and the backing store has its samples).
    Target frame, scene;
    bool inScene = false;
    Target& At() { return inScene ? scene : frame; }
    VkSampleCountFlagBits sceneSamples = VK_SAMPLE_COUNT_1_BIT;
    bool StoreMatches() const { return inScene || !scene.framebuffer; }
    bool inPass = false;

    VkDescriptorSetLayout stateLayout = VK_NULL_HANDLE, textureLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkShaderModule vertexShader = VK_NULL_HANDLE, fragmentShader = VK_NULL_HANDLE, multisampleShader = VK_NULL_HANDLE;
    VkShaderModule boundsShader = VK_NULL_HANDLE, boundedShader = VK_NULL_HANDLE;   // a cutout's bounds in its texture; null without geometry shaders
    bool geometryShaders = false;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    VkDescriptorPool statePool = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> texturePools;
    VkDeviceSize stateAlign = 256;
    VkBuffer constants = VK_NULL_HANDLE;   // binding 1: the white colour and zero coordinates a vertex format lacks
    VkDeviceMemory constantsMemory = VK_NULL_HANDLE;
    std::map<PipelineKey, VkPipeline> pipelines;
    std::unordered_map<std::uint32_t, VkSampler> samplers;
    Texture white;

    Frame frames[kFrames];
    int slot = 0;
    std::uint64_t segment = 1;   // counts submissions: a texture drawn in this segment is not uploaded ahead of the draws

    // swapchain
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D swapExtent{};
    std::vector<VkImage> swapImages;
    std::vector<VkSemaphore> rendered;   // one per swapchain image
    bool swapStale = false;

    // what the current draw command buffer has bound
    struct Bound {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet stateSet = VK_NULL_HANDLE;
        std::uint32_t stateOffset = ~0u;
        VkDescriptorSet textureSet[2] = {};
        float viewport[4] = {};
        bool viewportSet = false;
        VkRect2D scissor{{-1, -1}, {0, 0}};
        dx7::MetalRenderState state{};
        bool stateValid = false;
    } bound;

    // the game's state
    float colorMulRgba[4] = {1, 1, 1, 1};
    dx7::StateRecorder recorder;
    std::uint32_t vx = 0, vy = 0, vw = 0, vh = 0;
    bool scissor = false;
    eGDMatrixTarget matrixTarget = 0;
    eGDVertexFormat format = 0;
    int stride = 0;
    const std::uint8_t* base = nullptr;
    int error = 0;
    std::uint32_t draws = 0;
    std::vector<std::uint16_t> scratchIndices;
    std::vector<std::uint32_t> scratchWide;

    // ---- textures and stages ----
    struct Backend final : ITextureBackend {
        Impl* m;
        explicit Backend(Impl* impl) : m(impl) {}
        bool CreateSurface(std::uint32_t texId, std::uint32_t format, std::uint32_t w, std::uint32_t h, std::uint32_t mips) override {
            if (m->gone) return false;
            std::uint32_t maxLevels = 1;
            for (std::uint32_t d = std::max(w, h); d > 1; d >>= 1) ++maxLevels;
            const std::uint32_t levels = std::max<std::uint32_t>(1, std::min(mips, maxLevels));
            DestroySurface(texId);
            Texture t;
            t.format = format;
            t.levels = levels;
            t.width = w;
            t.height = h;
            if (!m->MakeTexture(t)) return false;
            t.kb = TextureKB(format, w, h, levels);
            ++LiveTextures();
            LiveTextureKB() += t.kb;
            OCB_LIVE_TRACK("gltex", reinterpret_cast<const void*>(std::uintptr_t(texId) + 1));
            m->textures[texId] = std::move(t);
            return true;
        }
        void DestroySurface(std::uint32_t texId) override {
            auto it = m->textures.find(texId);
            if (it == m->textures.end()) return;
            m->Retire(it->second);
            --LiveTextures();
            LiveTextureKB() -= it->second.kb;
            OCB_LIVE_UNTRACK("gltex", reinterpret_cast<const void*>(std::uintptr_t(texId) + 1));
            m->textures.erase(it);
        }
        bool UploadLevel(std::uint32_t texId, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                         const std::uint8_t* data, bool compressed) override {
            auto it = m->textures.find(texId);
            if (m->gone || it == m->textures.end() || level >= it->second.levels) return false;
            const std::uint32_t f = it->second.format;
            const VkDeviceSize bytes = compressed ? VkDeviceSize((w + 3) / 4) * ((h + 3) / 4) * (f == kFmtDXT1 ? 8 : 16) : VkDeviceSize(w) * h * 4;
            return m->Upload(it->second, level, x, y, w, h, data, bytes);
        }
    } backend{this};
    cTextureTable table{&backend};
    std::unique_ptr<cVideoModeList> modeList;
    std::unordered_map<std::uint32_t, Texture> textures;
    nSGLDX7::cTextureStageData records[2];
    StageCfg cfg[2];
    bool anyStageDirty = false, bindMode = false;
    std::uint32_t stageCount = 2;
    sGDMode currentMode{};

    struct StageHost final : nSGLDX7::ITextureStageHost {
        Impl* m;
        explicit StageHost(Impl* impl) : m(impl) {}
        bool IsTextureUsable(std::uint32_t id) override { return m->table.HasTexture(id); }
        void BindTexture(int stage, std::uint32_t id) override { m->cfg[stage & 1].texture = id; }
        void SetTextureStageState(int stage, int state, int value) override {
            StageCfg& c = m->cfg[stage & 1];
            switch (state) {
            case nSGLDX7::kTssColorOp: c.colorOp = value; break;
            case nSGLDX7::kTssColorArg1: c.colorArg1 = value; break;
            case nSGLDX7::kTssColorArg2: c.colorArg2 = value; break;
            case nSGLDX7::kTssAlphaOp: c.alphaOp = value; break;
            case nSGLDX7::kTssAlphaArg1: c.alphaArg1 = value; break;
            case nSGLDX7::kTssAlphaArg2: c.alphaArg2 = value; break;
            case nSGLDX7::kTssAddressU: c.addressU = value; break;
            case nSGLDX7::kTssAddressV: c.addressV = value; break;
            case nSGLDX7::kTssMagFilter: c.magFilter = value; break;
            case nSGLDX7::kTssMinFilter: c.minFilter = value; break;
            case nSGLDX7::kTssMipFilter: c.mipFilter = value; break;
            default: break;
            }
        }
    } stageHost{this};

    void ApplyDirtyStages() {
        if (!anyStageDirty) return;
        for (std::uint32_t i = 0; i < stageCount; ++i)
            if (records[i].dirty) records[i].ApplyState(static_cast<int>(i), stageHost);
        anyStageDirty = false;
    }

    // ---- backing store: persistent colour + depth copies of the frame (IBackingStore: top-left origin, like the frame) ----
    struct Store final : IBackingStore {
        Impl* m;
        Image color, depth;
        std::uint32_t w = 0, h = 0;
        std::uint32_t wantedW = 0, wantedH = 0;   // the size last asked for, kept when there was no memory for it
        explicit Store(Impl* impl) : m(impl) {}
        bool Create(std::uint32_t width, std::uint32_t height) override {
            if (width == 0 || height == 0 || m->gone) return false;
            return CreatePixels(std::uint32_t(m->PX(width)), std::uint32_t(m->PY(height)));   // the store holds pixels; its rectangles arrive logical
        }
        bool CreatePixels(std::uint32_t width, std::uint32_t height) {
            Destroy();
            w = wantedW = width;
            h = wantedH = height;
            const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            // the sample counts a device offers are given for attachments
            const VkImageUsageFlags colorUse = m->sceneSamples != VK_SAMPLE_COUNT_1_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0;
            const VkImageUsageFlags depthUse = m->sceneSamples != VK_SAMPLE_COUNT_1_BIT ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0;
            if (!m->MakeImage(kColorFormat, w, h, 1, usage | colorUse, VK_IMAGE_ASPECT_COLOR_BIT, color, m->sceneSamples) ||
                !m->MakeImage(m->depthFormat, w, h, 1, usage | depthUse, VK_IMAGE_ASPECT_DEPTH_BIT, depth, m->sceneSamples)) {
                Destroy();
                return false;
            }
            VkCommandBuffer cb = m->DrawCmd();
            m->EndPass();
            m->Barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
            m->Barrier(cb, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
            return true;
        }
        void Destroy() override {
            if (color.image) m->RetireImage(color);
            if (depth.image) m->RetireImage(depth);
            color = Image{};
            depth = Image{};
            w = h = 0;
        }
        bool Exists() const override { return color.image != VK_NULL_HANDLE; }
        void Copy(bool toStore, int sx, int sy, int cw, int ch, int dx, int dy) {
            if (!Exists() || m->gone || cw <= 0 || ch <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0) return;
            const int x0 = m->PX(std::uint32_t(sx)), y0 = m->PY(std::uint32_t(sy));
            const int x1 = m->PX(std::uint32_t(dx)), y1 = m->PY(std::uint32_t(dy));
            cw = m->PX(std::uint32_t(sx + cw)) - x0;
            ch = m->PY(std::uint32_t(sy + ch)) - y0;
            sx = x0; sy = y0; dx = x1; dy = y1;
            const int srcH = int(toStore ? m->pixelHeight : h), dstH = int(toStore ? h : m->pixelHeight);
            const int srcW = int(toStore ? m->pixelWidth : w), dstW = int(toStore ? w : m->pixelWidth);
            cw = std::min(cw, std::min(srcW - sx, dstW - dx));
            ch = std::min(ch, std::min(srcH - sy, dstH - dy));
            static const bool debug = std::getenv("SC4_BSDEBUG") != nullptr;
            if (debug) std::fprintf(stderr, "bs: %s src %d,%d dst %d,%d size %dx%d store %ux%u frame %ux%u\n", toStore ? "save" : "restore", sx, sy, dx, dy, cw, ch, w, h, m->pixelWidth, m->pixelHeight);
            if (cw <= 0 || ch <= 0) return;
            m->CopyFrameAndStore(*this, toStore, sx, sy, dx, dy, cw, ch);
        }
        bool MovesByFramePixels() const override { return true; }
        void RestoreMovedByFramePixels(int moveX, int moveY) override {
            if (!Exists() || m->gone) return;
            const int cw = std::min(int(w), int(m->pixelWidth)) - std::abs(moveX);
            const int ch = std::min(int(h), int(m->pixelHeight)) - std::abs(moveY);
            if (cw <= 0 || ch <= 0) return;
            m->CopyFrameAndStore(*this, false, std::max(0, -moveX), std::max(0, -moveY), std::max(0, moveX), std::max(0, moveY), cw, ch);
        }
        void SaveFromFrame(int sx, int sy, int cw, int ch, int dx, int dy) override { Copy(true, sx, sy, cw, ch, dx, dy); }
        void RestoreToFrame(int sx, int sy, int cw, int ch, int dx, int dy) override { Copy(false, sx, sy, cw, ch, dx, dy); }
    } store{this};

    // ================================================================================================================
    bool Check(VkResult r, const char* what) {
        if (r == VK_SUCCESS) return true;
        std::fprintf(stderr, "cVKGDriver: %s failed: %s\n", what, ResultName(r));
        return false;
    }

    std::uint32_t MemoryType(std::uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer = 0) const {
        for (int pass = 0; pass < 2; ++pass) {
            const VkMemoryPropertyFlags need = pass == 0 ? want | prefer : want;
            for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
                if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & need) == need) return i;
        }
        return ~0u;
    }

    bool MakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool readBack, VkBuffer& buffer, VkDeviceMemory& mem, std::uint8_t*& mapped) {
        auto bi = Make<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bi.size = size;
        bi.usage = usage;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (!Check(f.vkCreateBuffer(device, &bi, nullptr, &buffer), "vkCreateBuffer")) return false;
        VkMemoryRequirements req{};
        f.vkGetBufferMemoryRequirements(device, buffer, &req);
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        const std::uint32_t type = MemoryType(req.memoryTypeBits, want, readBack ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type};
        if (type == ~0u || !Check(f.vkAllocateMemory(device, &ai, nullptr, &mem), "vkAllocateMemory (buffer)")) {
            f.vkDestroyBuffer(device, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
            return false;
        }
        f.vkBindBufferMemory(device, buffer, mem, 0);
        void* p = nullptr;
        f.vkMapMemory(device, mem, 0, VK_WHOLE_SIZE, 0, &p);
        mapped = static_cast<std::uint8_t*>(p);
        return true;
    }

    bool MakeImage(VkFormat fmt, std::uint32_t w, std::uint32_t h, std::uint32_t levels, VkImageUsageFlags usage, VkImageAspectFlags aspect, Image& out,
                   VkSampleCountFlagBits imageSamples = VK_SAMPLE_COUNT_1_BIT) {
        auto ii = Make<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = fmt;
        ii.extent = {w, h, 1};
        ii.mipLevels = levels;
        ii.arrayLayers = 1;
        ii.samples = imageSamples;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = usage;
        ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!Check(f.vkCreateImage(device, &ii, nullptr, &out.image), "vkCreateImage")) return false;
        VkMemoryRequirements req{};
        f.vkGetImageMemoryRequirements(device, out.image, &req);
        const std::uint32_t type = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == ~0u || !heap.Place(type, req.size, req.alignment, out.memory)) {
            std::fprintf(stderr, "cVKGDriver: no device memory for a %ux%u image\n", w, h);
            f.vkDestroyImage(device, out.image, nullptr);
            out = Image{};
            return false;
        }
        f.vkBindImageMemory(device, out.image, out.memory.memory, out.memory.offset);
        if (!(usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)))
            return true;   // copied only (the backing store): no view
        auto vi = Make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vi.image = out.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = fmt;
        vi.subresourceRange = {aspect, 0, levels, 0, 1};
        if (!Check(f.vkCreateImageView(device, &vi, nullptr, &out.view), "vkCreateImageView")) {
            f.vkDestroyImage(device, out.image, nullptr);
            heap.Release(out.memory);
            out = Image{};
            return false;
        }
        return true;
    }
    void DestroyImageNow(Image& i) {
        if (i.view) f.vkDestroyImageView(device, i.view, nullptr);
        if (i.image) f.vkDestroyImage(device, i.image, nullptr);
        if (i.image) heap.Release(i.memory);
        i = Image{};
    }
    // after the frames that may still use it
    void RetireImage(Image i) {
        if (gone || !i.image) return;
        frames[slot].deletes.push_back([this, i]() mutable { DestroyImageNow(i); });
    }
    void Retire(Texture& t) {
        if (gone) return;
        RetireImage(t.image);
        for (const Texture::Set& s : t.sets) {
            const VkDescriptorSet set = s.set;
            const VkDescriptorPool p = s.pool;
            frames[slot].deletes.push_back([this, set, p] { f.vkFreeDescriptorSets(device, p, 1, &set); });
        }
        t.sets.clear();
        t.image = Image{};
    }

    void Barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags srcStage,
                 VkAccessFlags srcAccess, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess, std::uint32_t levels = VK_REMAINING_MIP_LEVELS) {
        auto b = Make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = dstAccess;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {aspect, 0, levels, 0, 1};
        f.vkCmdPipelineBarrier(cb, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    // ---- command buffers ----
    VkCommandBuffer Begin(VkCommandBuffer cb) {
        auto bi = Make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        f.vkBeginCommandBuffer(cb, &bi);
        return cb;
    }
    VkCommandBuffer DrawCmd() {
        Frame& fr = frames[slot];
        if (!fr.drawOpen) {
            Begin(fr.draw);
            fr.drawOpen = true;
            bound = Bound{};
            const VkViewport vp{0.0f, float(pixelHeight), float(pixelWidth), -float(pixelHeight), 0.0f, 1.0f};   // y-up, as OpenGL
            f.vkCmdSetViewport(fr.draw, 0, 1, &vp);
            const VkDeviceSize zero = 0;
            f.vkCmdBindVertexBuffers(fr.draw, 1, 1, &constants, &zero);
        }
        return fr.draw;
    }
    VkCommandBuffer UploadCmd() {
        Frame& fr = frames[slot];
        if (!fr.uploadOpen) {
            Begin(fr.upload);
            fr.uploadOpen = true;
        }
        return fr.upload;
    }
    void EnsurePass() {
        if (inPass) return;
        VkCommandBuffer cb = DrawCmd();
        auto rb = Make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        rb.renderPass = At().pass;
        rb.framebuffer = At().framebuffer;
        rb.renderArea = {{0, 0}, {pixelWidth, pixelHeight}};
        f.vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
        inPass = true;
    }
    void EndPass() {
        if (!inPass) return;
        f.vkCmdEndRenderPass(frames[slot].draw);
        inPass = false;
    }

    // Appends `bytes` to the frame's stream; returns the chunk and offset (`align` a power of two or any multiple of 4).
    bool Stream(VkDeviceSize bytes, VkDeviceSize align, std::size_t& chunk, VkDeviceSize& offset, std::uint8_t*& at) {
        Frame& fr = frames[slot];
        for (;;) {
            if (fr.chunk < fr.chunks.size()) {
                Chunk& c = fr.chunks[fr.chunk];
                const VkDeviceSize start = (fr.pos + align - 1) / align * align;
                if (start + bytes <= c.size) {
                    fr.pos = start + bytes;
                    fr.streamed += bytes;
                    chunk = fr.chunk;
                    offset = start;
                    at = c.mapped + start;
                    fr.chunksUsed = std::max(fr.chunksUsed, fr.chunk + 1);
                    c.idle = 0;
                    return true;
                }
                ++fr.chunk;
                fr.pos = 0;
                continue;
            }
            Chunk c;
            c.size = std::max(kChunkBytes, (bytes + 0xffff) & ~VkDeviceSize(0xffff));
            const VkBufferUsageFlags usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            if (!MakeBuffer(c.size, usage, false, c.buffer, c.memory, c.mapped)) return false;
            StreamMB() += long(c.size >> 20);
            auto ai = Make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            ai.descriptorPool = statePool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &stateLayout;
            if (!Check(f.vkAllocateDescriptorSets(device, &ai, &c.stateSet), "vkAllocateDescriptorSets (state)")) return false;
            VkDescriptorBufferInfo info{c.buffer, 0, sizeof(dx7::MetalRenderState)};
            auto w = Make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            w.dstSet = c.stateSet;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            w.pBufferInfo = &info;
            f.vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
            fr.chunks.push_back(c);
        }
    }

    // Submits what the slot recorded (uploads first, then the draws); `wait`/`signal`: the swapchain's semaphores.
    void Submit(VkSemaphore wait, VkSemaphore signal) {
        Frame& fr = frames[slot];
        EndPass();
        VkSubmitInfo infos[2]{};
        std::uint32_t n = 0;
        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        if (fr.uploadOpen) {
            f.vkEndCommandBuffer(fr.upload);
            fr.uploadOpen = false;
            infos[n] = Make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
            infos[n].commandBufferCount = 1;
            infos[n].pCommandBuffers = &fr.upload;
            ++n;
        }
        if (fr.drawOpen) {
            f.vkEndCommandBuffer(fr.draw);
            fr.drawOpen = false;
            infos[n] = Make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
            infos[n].commandBufferCount = 1;
            infos[n].pCommandBuffers = &fr.draw;
            if (wait) {
                infos[n].waitSemaphoreCount = 1;
                infos[n].pWaitSemaphores = &wait;
                infos[n].pWaitDstStageMask = &waitStage;
            }
            if (signal) {
                infos[n].signalSemaphoreCount = 1;
                infos[n].pSignalSemaphores = &signal;
            }
            ++n;
        }
        if (n == 0) return;
        f.vkResetFences(device, 1, &fr.fence);
        Check(f.vkQueueSubmit(queue, n, infos, fr.fence), "vkQueueSubmit");
        fr.submitted = true;
        ++segment;
    }
    // The slot's work is done (its fence waited): its stream and command buffers are reused, its deletions run.
    void Recycle(Frame& fr) {
        if (fr.submitted) {
            f.vkWaitForFences(device, 1, &fr.fence, VK_TRUE, ~0ull);
            fr.submitted = false;
        }
        for (auto& d : fr.deletes) d();
        fr.deletes.clear();
        f.vkResetCommandPool(device, fr.pool, 0);
        // a chunk no frame needed for a while goes (a loading frame streams far more than a played one)
        for (std::size_t i = 0; i < fr.chunks.size(); ++i)
            if (i >= fr.chunksUsed) ++fr.chunks[i].idle;
        while (fr.chunks.size() > 1 && fr.chunks.back().idle > 30) {
            Chunk& c = fr.chunks.back();
            f.vkFreeDescriptorSets(device, statePool, 1, &c.stateSet);
            f.vkDestroyBuffer(device, c.buffer, nullptr);
            f.vkFreeMemory(device, c.memory, nullptr);
            StreamMB() -= long(c.size >> 20);
            fr.chunks.pop_back();
        }
        fr.chunk = 0;
        fr.pos = 0;
        fr.chunksUsed = 0;
        fr.streamed = 0;
    }
    void NextFrame() {
        slot = (slot + 1) % kFrames;
        Recycle(frames[slot]);
    }
    // A loading frame uploads thousands of textures: once the frame streamed kFlushBytes, what it recorded so far runs and the
    // stream starts over, so it stays a few chunks long (it grew past a gigabyte without this). Only where no command buffer
    // is held: the start of a draw or an upload.
    void BoundStream() {
        if (frames[slot].streamed >= kFlushBytes) FinishAll();
    }
    // Everything recorded so far runs and is finished when this returns (read-back, a new frame target).
    void FinishAll() {
        Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        f.vkQueueWaitIdle(queue);
        for (Frame& fr : frames) Recycle(fr);
    }

    // ---- frame target ----
    void MakeFrame() {
        MakeScene();
        DeleteTarget(frame);
        MakeTarget(frame);
    }
    // The scene target for sceneSamples (none for one sample). One that cannot be made (no memory) leaves the anti-aliasing off.
    void MakeScene() {
        inScene = false;
        DeleteTarget(scene);
        if (sceneSamples == VK_SAMPLE_COUNT_1_BIT) return;
        scene.samples = sceneSamples;
        if (MakeTarget(scene)) return;
        DeleteTarget(scene);
        samplesRefused = true;
        sceneSamples = VK_SAMPLE_COUNT_1_BIT;
        fx.Destroy();   // its shader reads a depth with the scene's samples
        fx.failed = false;
    }
    void DeleteTarget(Target& t) {
        if (t.framebuffer || t.color.image || t.depth.image) {
            FinishAll();
            fx.DestroyTargets();
        }
        if (t.framebuffer) f.vkDestroyFramebuffer(device, t.framebuffer, nullptr);
        if (t.color.image) DestroyImageNow(t.color);
        if (t.depth.image) DestroyImageNow(t.depth);
        if (t.pass) f.vkDestroyRenderPass(device, t.pass, nullptr);
        t = Target{};
    }
    bool MakeTarget(Target& t) {
        if (!CreateFramePass(t)) return false;
        if (!MakeImage(kColorFormat, pixelWidth, pixelHeight, 1,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, t.color,
                       t.samples) ||
            !MakeImage(depthFormat, pixelWidth, pixelHeight, 1,
                       VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                           VK_IMAGE_USAGE_SAMPLED_BIT,   // the effects pass reads it
                       VK_IMAGE_ASPECT_DEPTH_BIT, t.depth, t.samples))
            return false;
        const VkImageView views[2] = {t.color.view, t.depth.view};
        auto fi = Make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fi.renderPass = t.pass;
        fi.attachmentCount = 2;
        fi.pAttachments = views;
        fi.width = pixelWidth;
        fi.height = pixelHeight;
        fi.layers = 1;
        if (!Check(f.vkCreateFramebuffer(device, &fi, nullptr, &t.framebuffer), "vkCreateFramebuffer")) return false;
        // cleared (color 0, depth 1) and left in the attachment layouts, as cGLGDriver's MakeFrame
        VkCommandBuffer cb = DrawCmd();
        EndPass();
        Barrier(cb, t.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        Barrier(cb, t.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkClearColorValue black{};
        const VkClearDepthStencilValue far{1.0f, 0};
        const VkImageSubresourceRange colorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, depthRange{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        f.vkCmdClearColorImage(cb, t.color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &colorRange);
        f.vkCmdClearDepthStencilImage(cb, t.depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far, 1, &depthRange);
        ToAttachment(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        fx.stale = true;   // its source and framebuffer follow the targets at its next use
        return true;
    }
    void BeginScene() {
        if (gone || !scene.framebuffer || inScene) return;
        EndPass();
        inScene = true;
    }
    // The finished scene into the frame: the mean of each pixel's samples.
    void EndScene() {
        if (!inScene) return;
        VkCommandBuffer cb = DrawCmd();
        EndPass();
        inScene = false;
        ToTransfer(cb, scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
        ToTransfer(cb, frame, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
        VkImageResolve region{};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {pixelWidth, pixelHeight, 1};
        f.vkCmdResolveImage(cb, scene.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, frame.color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        ToAttachment(cb, scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
        ToAttachment(cb, frame, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
    }
    // a target: attachment layouts -> transfer layouts (`color`, `depth`; VK_IMAGE_LAYOUT_UNDEFINED leaves that one) and back
    void ToTransfer(VkCommandBuffer cb, const Target& at, VkImageLayout color, VkImageLayout depth) {
        const VkAccessFlags t = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        if (color != VK_IMAGE_LAYOUT_UNDEFINED)
            Barrier(cb, at.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, color, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, t);
        if (depth != VK_IMAGE_LAYOUT_UNDEFINED)
            Barrier(cb, at.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, depth,
                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, t);
    }
    void ToAttachment(VkCommandBuffer cb, const Target& at, VkImageLayout color, VkImageLayout depth) {
        const VkAccessFlags t = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        if (color != VK_IMAGE_LAYOUT_UNDEFINED)
            Barrier(cb, at.color.image, VK_IMAGE_ASPECT_COLOR_BIT, color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, t,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        if (depth != VK_IMAGE_LAYOUT_UNDEFINED)
            Barrier(cb, at.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, t,
                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    }
    // The finished picture, ready to be copied from; FrameSourceDone after the copy.
    VkImage FrameSource(VkCommandBuffer cb) {
        ToTransfer(cb, frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
        return frame.color.image;
    }
    void FrameSourceDone(VkCommandBuffer cb) { ToAttachment(cb, frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED); }
    void CopyFrameAndStore(Store& s, bool toStore, int sx, int sy, int dx, int dy, int cw, int ch) {
        if (!StoreMatches()) return;   // as cGLGDriver's
        const Target& at = At();
        VkCommandBuffer cb = DrawCmd();
        EndPass();
        const VkImageLayout frameLayout = toStore ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ToTransfer(cb, at, frameLayout, frameLayout);
        VkImageCopy regions[2]{};
        for (int i = 0; i < 2; ++i) {
            regions[i].srcSubresource = {VkImageAspectFlags(i == 0 ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT), 0, 0, 1};
            regions[i].dstSubresource = regions[i].srcSubresource;
            regions[i].srcOffset = {sx, sy, 0};
            regions[i].dstOffset = {dx, dy, 0};
            regions[i].extent = {std::uint32_t(cw), std::uint32_t(ch), 1};
        }
        if (toStore) {
            f.vkCmdCopyImage(cb, at.color.image, frameLayout, s.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &regions[0]);
            f.vkCmdCopyImage(cb, at.depth.image, frameLayout, s.depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &regions[1]);
        } else {
            f.vkCmdCopyImage(cb, s.color.image, VK_IMAGE_LAYOUT_GENERAL, at.color.image, frameLayout, 1, &regions[0]);
            f.vkCmdCopyImage(cb, s.depth.image, VK_IMAGE_LAYOUT_GENERAL, at.depth.image, frameLayout, 1, &regions[1]);
        }
        // the store's next copy after this one
        auto mb = Make<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        ToAttachment(cb, at, frameLayout, frameLayout);
    }

    // ---- textures ----
    bool MakeTexture(Texture& t) {
        if (!MakeImage(TextureFormat(t.format), t.width, t.height, t.levels, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, t.image))
            return false;
        // A new texture is not drawn yet: it starts in the uploads, cleared to 0 where the format can be (OpenGL leaves it
        // undefined; a defined start keeps two runs alike), then in the layout the draws sample it in.
        VkCommandBuffer cb = UploadCmd();
        const bool compressed = t.format == kFmtDXT1 || t.format == kFmtDXT3 || t.format == kFmtDXT5;
        if (!compressed) {
            Barrier(cb, t.image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            const VkClearColorValue zero{};
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, t.levels, 0, 1};
            f.vkCmdClearColorImage(cb, t.image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
            Barrier(cb, t.image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        } else {
            Barrier(cb, t.image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        }
        return true;
    }
    // A level's pixels: ahead of the frame's draws when this segment has not drawn the texture yet, otherwise between them (the
    // render pass ends around the copy), so every draw samples what OpenGL would have at that point.
    bool Upload(Texture& t, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h, const std::uint8_t* data,
                VkDeviceSize bytes) {
        BoundStream();
        std::size_t chunk = 0;
        VkDeviceSize offset = 0;
        std::uint8_t* at = nullptr;
        if (!Stream(bytes, 16, chunk, offset, at)) return false;
        std::memcpy(at, data, std::size_t(bytes));
        const bool inline_ = t.lastDrawn == segment && frames[slot].drawOpen;
        VkCommandBuffer cb = inline_ ? DrawCmd() : UploadCmd();
        if (inline_) EndPass();
        Barrier(cb, t.image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy region{};
        region.bufferOffset = offset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        region.imageOffset = {std::int32_t(x), std::int32_t(y), 0};
        region.imageExtent = {w, h, 1};
        f.vkCmdCopyBufferToImage(cb, frames[slot].chunks[chunk].buffer, t.image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        Barrier(cb, t.image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        return true;
    }
    VkSampler Sampler(const StageCfg& c) {
        const std::uint32_t key = c.SamplerKey();
        auto it = samplers.find(key);
        if (it != samplers.end()) return it->second;
        auto si = Make<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        si.magFilter = c.magFilter == 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        si.minFilter = c.minFilter == 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        si.mipmapMode = c.mipFilter == 3 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.maxLod = c.mipFilter == 2 || c.mipFilter == 3 ? VK_LOD_CLAMP_NONE : 0.25f;   // no mip filter: the base level only, as GL_LINEAR / GL_NEAREST
        si.addressModeU = c.addressU == 3 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeV = c.addressV == 3 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        VkSampler s = VK_NULL_HANDLE;
        Check(f.vkCreateSampler(device, &si, nullptr, &s), "vkCreateSampler");
        samplers[key] = s;
        return s;
    }
    // The texture's descriptor set for the stage's sampler.
    VkDescriptorSet TextureSet(Texture& t, const StageCfg& c) {
        const std::uint32_t key = c.SamplerKey();
        for (const Texture::Set& s : t.sets)
            if (s.sampler == key) return s.set;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorPool from = VK_NULL_HANDLE;
        for (int attempt = 0; attempt < 2 && !set; ++attempt) {
            if (attempt == 1 || texturePools.empty()) {
                const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool};
                auto pi = Make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
                pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
                pi.maxSets = kSetsPerPool;
                pi.poolSizeCount = 1;
                pi.pPoolSizes = &size;
                VkDescriptorPool p = VK_NULL_HANDLE;
                if (!Check(f.vkCreateDescriptorPool(device, &pi, nullptr, &p), "vkCreateDescriptorPool")) return VK_NULL_HANDLE;
                texturePools.push_back(p);
            }
            auto ai = Make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            ai.descriptorPool = texturePools.back();
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &textureLayout;
            if (f.vkAllocateDescriptorSets(device, &ai, &set) != VK_SUCCESS) set = VK_NULL_HANDLE;
            else from = texturePools.back();
        }
        if (!set) return VK_NULL_HANDLE;
        VkDescriptorImageInfo info{Sampler(c), t.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        auto w = Make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = set;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &info;
        f.vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
        t.sets.push_back({key, set, from});
        return set;
    }

    // ---- pipelines ----
    VkPipeline Pipeline(const PipelineKey& k) {
        auto it = pipelines.find(k);
        if (it != pipelines.end()) return it->second;
        // binding 0: the draw's vertices; binding 1 (stride 0): white and zero for what the format lacks, as glVertexAttrib4f
        VkVertexInputBindingDescription bindings[2] = {{0, k.stride, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}};
        VkVertexInputAttributeDescription attributes[4] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                           {1, 1, VK_FORMAT_R8G8B8A8_UNORM, 0},
                                                           {2, 1, VK_FORMAT_R32G32_SFLOAT, 4},
                                                           {3, 1, VK_FORMAT_R32G32_SFLOAT, 4}};
        if (k.layout == 0) {
            attributes[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 12};
        } else {
            attributes[1] = {1, 0, VK_FORMAT_R8G8B8A8_UNORM, 12};
            if (k.stride >= 24) attributes[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 16};
            if (k.stride >= 32) attributes[3] = {3, 0, VK_FORMAT_R32G32_SFLOAT, 24};
        }
        auto vertexInput = Make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        vertexInput.vertexBindingDescriptionCount = 2;
        vertexInput.pVertexBindingDescriptions = bindings;
        vertexInput.vertexAttributeDescriptionCount = 4;
        vertexInput.pVertexAttributeDescriptions = attributes;
        auto assembly = Make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        assembly.topology = VkPrimitiveTopology(k.topology);
        auto viewport = Make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        auto raster = Make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = k.cull ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;   // Enable(CullFace) = D3DCULL_CW -> FrontFace(CCW) + cull back, as on GL (the y flip keeps GL's winding)
        raster.lineWidth = 1.0f;
        auto multisample = Make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        multisample.rasterizationSamples = At().samples;
        auto depth = Make<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
        depth.depthTestEnable = k.depthTest;
        depth.depthWriteEnable = k.depthWrite;
        depth.depthCompareOp = Compare(k.depthFunc);
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = k.blend;
        blend.srcColorBlendFactor = Factor(k.blendSrc);
        blend.dstColorBlendFactor = Factor(k.blendDst);
        blend.srcAlphaBlendFactor = k.layer == kLayerStreet ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;   // the frame's alpha stays (DrawMark), or LayerOf changes it
        blend.dstAlphaBlendFactor = k.layer != kLayerNone && k.layer != kLayerStreet ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE;
        blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = 0xf;
        auto blendState = Make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blendState.attachmentCount = 1;
        blendState.pAttachments = &blend;
        blendState.blendConstants[3] = LayerMark(LayerKind(k.layer));
        const VkDynamicState dynamics[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        auto dynamic = Make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamics;
        // the fragment shader's specialization (gd.frag's constant ids)
        std::int32_t values[18] = {k.alphaTest, k.alphaFunc, k.on[0], k.ops[0][0], k.ops[0][1], k.ops[0][2], k.ops[0][3], k.ops[0][4], k.ops[0][5],
                                   k.on[1], k.ops[1][0], k.ops[1][1], k.ops[1][2], k.ops[1][3], k.ops[1][4], k.ops[1][5], k.samples, k.mark};
        VkSpecializationMapEntry entries[18];
        for (std::uint32_t i = 0; i < 18; ++i) entries[i] = {i, i * 4, 4};
        VkSpecializationInfo spec{18, entries, sizeof values, values};
        VkPipelineShaderStageCreateInfo stages[3]{};
        stages[0].sType = stages[1].sType = stages[2].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexShader;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = k.samples > 1 ? multisampleShader : fragmentShader;
        stages[1].pName = "main";
        stages[1].pSpecializationInfo = &spec;
        // anti-aliased cutouts: each triangle's part of the texture (picture_bounds.glsl)
        const bool bounds = boundsShader && k.samples > 1 && k.mark == kDrawCutout && k.topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        if (bounds) {
            stages[1].module = boundedShader;
            stages[2].stage = VK_SHADER_STAGE_GEOMETRY_BIT;
            stages[2].module = boundsShader;
            stages[2].pName = "main";
        }
        auto pi = Make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        pi.stageCount = bounds ? 3 : 2;
        pi.pStages = stages;
        pi.pVertexInputState = &vertexInput;
        pi.pInputAssemblyState = &assembly;
        pi.pViewportState = &viewport;
        pi.pRasterizationState = &raster;
        pi.pMultisampleState = &multisample;
        pi.pDepthStencilState = &depth;
        pi.pColorBlendState = &blendState;
        pi.pDynamicState = &dynamic;
        pi.layout = pipelineLayout;
        pi.renderPass = At().pass;
        VkPipeline p = VK_NULL_HANDLE;
        Check(f.vkCreateGraphicsPipelines(device, pipelineCache, 1, &pi, nullptr, &p), "vkCreateGraphicsPipelines");
        pipelines[k] = p;
        return p;
    }

    // NDC of the game's viewport (vx, vy bottom-left, vw x vh logical) -> NDC of the whole frame (cGLGDriver's ViewportTransform)
    void ViewportTransform(float out[4]) const {
        out[0] = float(vw) / float(width);
        out[1] = float(vh) / float(height);
        out[2] = float(2.0 * vx + vw) / float(width) - 1.0f;
        out[3] = float(2.0 * vy + vh) / float(height) - 1.0f;
    }
    // The scissor (the game's viewport while SetViewport(x, y, w, h) holds, else the frame) in the frame target's top-down pixels.
    VkRect2D ScissorRect() const {
        if (!scissor) return {{0, 0}, {pixelWidth, pixelHeight}};
        return PixelRect(vx, vy, vw, vh);
    }
    // A logical rectangle (origin bottom-left, as SetViewport's) in the frame target's top-down pixels, kept inside it.
    VkRect2D PixelRect(std::uint32_t rx, std::uint32_t ry, std::uint32_t rw, std::uint32_t rh) const {
        int x0 = PX(rx), y0 = PY(ry), x1 = PX(rx + rw), y1 = PY(ry + rh);   // bottom-left
        x0 = std::clamp(x0, 0, int(pixelWidth));
        x1 = std::clamp(x1, x0, int(pixelWidth));
        y0 = std::clamp(y0, 0, int(pixelHeight));
        y1 = std::clamp(y1, y0, int(pixelHeight));
        return {{x0, int(pixelHeight) - y1}, {std::uint32_t(x1 - x0), std::uint32_t(y1 - y0)}};
    }

    const Image& SceneDepth() const { return scene.framebuffer ? scene.depth : frame.depth; }   // of the finished view
    // ---- the built-in visual effects' pass (ViewEffects.h): the view's rectangle copied to `source`, the frame's depth read in a
    // read-only layout, one triangle drawn back into the frame's colour in a pass of its own ----
    struct Effects final : IViewEffects {
        Impl* m;
        explicit Effects(Impl* impl) : m(impl) {}
        VkRenderPass pass = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        Image source;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        bool stale = true, failed = false;
        // bloom (bloom.glsl): a pass of its own over two quarter-size half-float targets, the bright pass and the blur pipelines
        static constexpr VkFormat kBloomFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        VkRenderPass bloomPass = VK_NULL_HANDLE;
        VkDescriptorSetLayout bloomSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout bloomLayout = VK_NULL_HANDLE;
        VkPipeline brightPipeline = VK_NULL_HANDLE, blurPipeline = VK_NULL_HANDLE;
        VkShaderModule brightShader = VK_NULL_HANDLE, blurShader = VK_NULL_HANDLE;
        VkSampler linear = VK_NULL_HANDLE;
        VkDescriptorSet brightSet = VK_NULL_HANDLE, blurSet[2] = {};   // blurSet[i] reads bloom[i]
        Image bloom[2];
        VkFramebuffer bloomFramebuffer[2] = {};
        std::uint32_t bloomWidth = 0, bloomHeight = 0;

        bool Objects() {
            if (pipeline) return true;
            if (failed) return false;
            failed = true;   // until everything below is made
            auto& f = m->f;
            const VkDevice d = m->device;
            VkAttachmentDescription att{};
            att.format = kColorFormat;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sub.colorAttachmentCount = 1;
            sub.pColorAttachments = &ref;
            VkSubpassDependency deps[2]{};
            deps[0] = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
            deps[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, 0};
            auto rp = Make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
            rp.attachmentCount = 1;
            rp.pAttachments = &att;
            rp.subpassCount = 1;
            rp.pSubpasses = &sub;
            rp.dependencyCount = 2;
            rp.pDependencies = deps;
            if (!m->Check(f.vkCreateRenderPass(d, &rp, nullptr, &pass), "vkCreateRenderPass (effects)")) return false;
            const VkDescriptorSetLayoutBinding bindings[3] = {
                {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
            auto li = Make<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
            li.bindingCount = 3;
            li.pBindings = bindings;
            if (!m->Check(f.vkCreateDescriptorSetLayout(d, &li, nullptr, &setLayout), "vkCreateDescriptorSetLayout (effects)")) return false;
            li.bindingCount = 1;
            if (!m->Check(f.vkCreateDescriptorSetLayout(d, &li, nullptr, &bloomSetLayout), "vkCreateDescriptorSetLayout (bloom)")) return false;
            {   // the bloom targets' pass: written whole (nothing loaded), then read by the next pass's fragments
                VkAttachmentDescription ba{};
                ba.format = kBloomFormat;
                ba.samples = VK_SAMPLE_COUNT_1_BIT;
                ba.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                ba.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                ba.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                ba.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                ba.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                ba.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                const VkAttachmentReference bref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
                VkSubpassDescription bsub{};
                bsub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
                bsub.colorAttachmentCount = 1;
                bsub.pColorAttachments = &bref;
                VkSubpassDependency bdeps[2]{};
                bdeps[0] = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
                bdeps[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0};
                auto brp = Make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
                brp.attachmentCount = 1;
                brp.pAttachments = &ba;
                brp.subpassCount = 1;
                brp.pSubpasses = &bsub;
                brp.dependencyCount = 2;
                brp.pDependencies = bdeps;
                if (!m->Check(f.vkCreateRenderPass(d, &brp, nullptr, &bloomPass), "vkCreateRenderPass (bloom)")) return false;
                const VkPushConstantRange bpush{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BloomParams)};
                auto bpl = Make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
                bpl.setLayoutCount = 1;
                bpl.pSetLayouts = &bloomSetLayout;
                bpl.pushConstantRangeCount = 1;
                bpl.pPushConstantRanges = &bpush;
                if (!m->Check(f.vkCreatePipelineLayout(d, &bpl, nullptr, &bloomLayout), "vkCreatePipelineLayout (bloom)")) return false;
            }
            const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ViewEffectParams)};
            auto pl = Make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
            pl.setLayoutCount = 1;
            pl.pSetLayouts = &setLayout;
            pl.pushConstantRangeCount = 1;
            pl.pPushConstantRanges = &push;
            if (!m->Check(f.vkCreatePipelineLayout(d, &pl, nullptr, &layout), "vkCreatePipelineLayout (effects)")) return false;
            auto si = Make<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
            si.codeSize = sizeof kFxVert;
            si.pCode = kFxVert;
            if (!m->Check(f.vkCreateShaderModule(d, &si, nullptr, &vertex), "vkCreateShaderModule (effects)")) return false;
            si.codeSize = m->sceneSamples != VK_SAMPLE_COUNT_1_BIT ? sizeof kFxMsFrag : sizeof kFxFrag;
            si.pCode = m->sceneSamples != VK_SAMPLE_COUNT_1_BIT ? kFxMsFrag : kFxFrag;
            if (!m->Check(f.vkCreateShaderModule(d, &si, nullptr, &fragment), "vkCreateShaderModule (effects)")) return false;
            si.codeSize = sizeof kBloomBrightFrag;
            si.pCode = kBloomBrightFrag;
            if (!m->Check(f.vkCreateShaderModule(d, &si, nullptr, &brightShader), "vkCreateShaderModule (bloom)")) return false;
            si.codeSize = sizeof kBloomBlurFrag;
            si.pCode = kBloomBlurFrag;
            if (!m->Check(f.vkCreateShaderModule(d, &si, nullptr, &blurShader), "vkCreateShaderModule (bloom)")) return false;
            auto sa = Make<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
            sa.magFilter = sa.minFilter = VK_FILTER_NEAREST;
            sa.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            sa.addressModeU = sa.addressModeV = sa.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sa.maxLod = 0.25f;
            if (!m->Check(f.vkCreateSampler(d, &sa, nullptr, &sampler), "vkCreateSampler (effects)")) return false;
            sa.magFilter = sa.minFilter = VK_FILTER_LINEAR;
            if (!m->Check(f.vkCreateSampler(d, &sa, nullptr, &linear), "vkCreateSampler (bloom)")) return false;
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6};
            auto pi = Make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
            pi.maxSets = 4;
            pi.poolSizeCount = 1;
            pi.pPoolSizes = &size;
            if (!m->Check(f.vkCreateDescriptorPool(d, &pi, nullptr, &pool), "vkCreateDescriptorPool (effects)")) return false;
            auto ai = Make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            ai.descriptorPool = pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &setLayout;
            if (!m->Check(f.vkAllocateDescriptorSets(d, &ai, &set), "vkAllocateDescriptorSets (effects)")) return false;
            ai.pSetLayouts = &bloomSetLayout;
            for (VkDescriptorSet* target : {&brightSet, &blurSet[0], &blurSet[1]})
                if (!m->Check(f.vkAllocateDescriptorSets(d, &ai, target), "vkAllocateDescriptorSets (bloom)")) return false;
            // the pipeline: one triangle, no vertex input, no depth, no blending; viewport and scissor set per pass
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0] = Make<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
            stages[1] = stages[0];
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertex;
            stages[0].pName = "main";
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragment;
            stages[1].pName = "main";
            auto vin = Make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
            auto ia = Make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            auto vp = Make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
            vp.viewportCount = vp.scissorCount = 1;
            auto rs = Make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.lineWidth = 1.0f;
            auto ms = Make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState blend{};
            blend.colorWriteMask = 0xf;
            auto cbs = Make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
            cbs.attachmentCount = 1;
            cbs.pAttachments = &blend;
            const VkDynamicState dynamics[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            auto dyn = Make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
            dyn.dynamicStateCount = 2;
            dyn.pDynamicStates = dynamics;
            auto gp = Make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
            gp.stageCount = 2;
            gp.pStages = stages;
            gp.pVertexInputState = &vin;
            gp.pInputAssemblyState = &ia;
            gp.pViewportState = &vp;
            gp.pRasterizationState = &rs;
            gp.pMultisampleState = &ms;
            gp.pColorBlendState = &cbs;
            gp.pDynamicState = &dyn;
            const auto make = [&](VkShaderModule fs, VkPipelineLayout pl, VkRenderPass rp, VkPipeline& out) {
                stages[1].module = fs;
                gp.layout = pl;
                gp.renderPass = rp;
                return m->Check(f.vkCreateGraphicsPipelines(d, m->pipelineCache, 1, &gp, nullptr, &out), "vkCreateGraphicsPipelines (effects)");
            };
            if (!make(brightShader, bloomLayout, bloomPass, brightPipeline) || !make(blurShader, bloomLayout, bloomPass, blurPipeline)) return false;
            if (!make(fragment, layout, pass, pipeline)) return false;
            failed = false;
            return true;
        }
        // The source copy and the framebuffer at the frame target's size (after it was made again); the descriptor set points at
        // them and at the frame's depth.
        bool Targets() {
            if (!stale) return true;
            auto& f = m->f;
            DestroyTargets();
            if (!m->MakeImage(kColorFormat, m->pixelWidth, m->pixelHeight, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT, source))
                return false;
            auto fi = Make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
            fi.renderPass = pass;
            fi.attachmentCount = 1;
            fi.pAttachments = &m->frame.color.view;
            fi.width = m->pixelWidth;
            fi.height = m->pixelHeight;
            fi.layers = 1;
            if (!m->Check(f.vkCreateFramebuffer(m->device, &fi, nullptr, &framebuffer), "vkCreateFramebuffer (effects)")) return false;
            bloomWidth = BloomSize(m->pixelWidth);
            bloomHeight = BloomSize(m->pixelHeight);
            for (int i = 0; i < 2; ++i) {
                if (!m->MakeImage(kBloomFormat, bloomWidth, bloomHeight, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                  VK_IMAGE_ASPECT_COLOR_BIT, bloom[i]))
                    return false;
                auto bfi = Make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
                bfi.renderPass = bloomPass;
                bfi.attachmentCount = 1;
                bfi.pAttachments = &bloom[i].view;
                bfi.width = bloomWidth;
                bfi.height = bloomHeight;
                bfi.layers = 1;
                if (!m->Check(f.vkCreateFramebuffer(m->device, &bfi, nullptr, &bloomFramebuffer[i]), "vkCreateFramebuffer (bloom)")) return false;
            }
            const VkDescriptorImageInfo images[6] = {{linear, source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                     {sampler, m->SceneDepth().view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
                                                     {linear, bloom[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                     {linear, source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                     {linear, bloom[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                     {linear, bloom[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
            const VkDescriptorSet targets[6] = {set, set, set, brightSet, blurSet[0], blurSet[1]};
            const std::uint32_t bindingOf[6] = {0, 1, 2, 0, 0, 0};
            VkWriteDescriptorSet writes[6]{};
            for (std::uint32_t i = 0; i < 6; ++i) {
                writes[i] = Make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                writes[i].dstSet = targets[i];
                writes[i].dstBinding = bindingOf[i];
                writes[i].descriptorCount = 1;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[i].pImageInfo = &images[i];
            }
            f.vkUpdateDescriptorSets(m->device, 6, writes, 0, nullptr);
            VkCommandBuffer cb = m->DrawCmd();
            m->EndPass();
            for (VkImage image : {source.image, bloom[0].image, bloom[1].image})   // readable from the start (bloom off: never written)
                m->Barrier(cb, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            stale = false;
            return true;
        }
        void DestroyTargets() {
            if (framebuffer) m->f.vkDestroyFramebuffer(m->device, framebuffer, nullptr);
            framebuffer = VK_NULL_HANDLE;
            if (source.image) m->DestroyImageNow(source);
            for (int i = 0; i < 2; ++i) {
                if (bloomFramebuffer[i]) m->f.vkDestroyFramebuffer(m->device, bloomFramebuffer[i], nullptr);
                bloomFramebuffer[i] = VK_NULL_HANDLE;
                if (bloom[i].image) m->DestroyImageNow(bloom[i]);
            }
            stale = true;
        }
        void Destroy() {
            DestroyTargets();
            auto& f = m->f;
            const VkDevice d = m->device;
            if (pipeline) f.vkDestroyPipeline(d, pipeline, nullptr);
            if (brightPipeline) f.vkDestroyPipeline(d, brightPipeline, nullptr);
            if (blurPipeline) f.vkDestroyPipeline(d, blurPipeline, nullptr);
            if (brightShader) f.vkDestroyShaderModule(d, brightShader, nullptr);
            if (blurShader) f.vkDestroyShaderModule(d, blurShader, nullptr);
            if (linear) f.vkDestroySampler(d, linear, nullptr);
            if (bloomLayout) f.vkDestroyPipelineLayout(d, bloomLayout, nullptr);
            if (bloomSetLayout) f.vkDestroyDescriptorSetLayout(d, bloomSetLayout, nullptr);
            if (bloomPass) f.vkDestroyRenderPass(d, bloomPass, nullptr);
            brightPipeline = blurPipeline = VK_NULL_HANDLE;
            brightShader = blurShader = VK_NULL_HANDLE;
            linear = VK_NULL_HANDLE;
            bloomLayout = VK_NULL_HANDLE;
            bloomSetLayout = VK_NULL_HANDLE;
            bloomPass = VK_NULL_HANDLE;
            if (pool) f.vkDestroyDescriptorPool(d, pool, nullptr);
            if (sampler) f.vkDestroySampler(d, sampler, nullptr);
            if (vertex) f.vkDestroyShaderModule(d, vertex, nullptr);
            if (fragment) f.vkDestroyShaderModule(d, fragment, nullptr);
            if (layout) f.vkDestroyPipelineLayout(d, layout, nullptr);
            if (setLayout) f.vkDestroyDescriptorSetLayout(d, setLayout, nullptr);
            if (pass) f.vkDestroyRenderPass(d, pass, nullptr);
            pipeline = VK_NULL_HANDLE;
            pool = VK_NULL_HANDLE;
            sampler = VK_NULL_HANDLE;
            vertex = fragment = VK_NULL_HANDLE;
            layout = VK_NULL_HANDLE;
            setLayout = VK_NULL_HANDLE;
            pass = VK_NULL_HANDLE;
        }
        void BeginScene() override { m->BeginScene(); }
        void ApplyToView(int x, int y, int width, int height, const float* projection) override {
            if (m->gone) return;
            m->EndScene();
            const ViewEffectSettings settings = ActiveViewEffectSettings();
            if (width <= 0 || height <= 0 || !m->frame.framebuffer || !settings.Any()) return;
            if (!Objects() || !Targets()) return;
            const VkRect2D rect = m->PixelRect(std::uint32_t(std::max(0, x)), std::uint32_t(std::max(0, y)), std::uint32_t(width), std::uint32_t(height));
            if (rect.extent.width == 0 || rect.extent.height == 0) return;
            auto& f = m->f;
            VkCommandBuffer cb = m->DrawCmd();
            m->EndPass();
            // the view's rectangle -> the source
            m->ToTransfer(cb, m->frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
            m->Barrier(cb, source.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            const VkImageSubresourceLayers whichLayer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            const VkOffset3D at{rect.offset.x, rect.offset.y, 0};
            const VkExtent3D extent{rect.extent.width, rect.extent.height, 1};
            const VkImageCopy region{whichLayer, at, whichLayer, at, extent};
            f.vkCmdCopyImage(cb, m->frame.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            m->ToAttachment(cb, m->frame, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_UNDEFINED);
            m->Barrier(cb, source.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            // the frame's depth, read
            m->Barrier(cb, m->SceneDepth().image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            if (settings.bloom) {   // the frame's bright parts, a quarter of its size, blurred across and down
                const VkViewport quarter{0.0f, 0.0f, float(bloomWidth), float(bloomHeight), 0.0f, 1.0f};
                const VkRect2D all{{0, 0}, {bloomWidth, bloomHeight}};
                const auto run = [&](VkPipeline pipe, VkDescriptorSet from, int to, std::uint32_t fw, std::uint32_t fh, float dx, float dy) {
                    auto bb = Make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
                    bb.renderPass = bloomPass;
                    bb.framebuffer = bloomFramebuffer[to];
                    bb.renderArea = all;
                    f.vkCmdBeginRenderPass(cb, &bb, VK_SUBPASS_CONTENTS_INLINE);
                    f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, bloomLayout, 0, 1, &from, 0, nullptr);
                    f.vkCmdSetViewport(cb, 0, 1, &quarter);
                    f.vkCmdSetScissor(cb, 0, 1, &all);
                    const BloomParams b = MakeBloomParams(fw, fh, bloomWidth, bloomHeight, dx, dy);
                    f.vkCmdPushConstants(cb, bloomLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof b, &b);
                    f.vkCmdDraw(cb, 3, 1, 0, 0);
                    f.vkCmdEndRenderPass(cb);
                };
                run(brightPipeline, brightSet, 0, m->pixelWidth, m->pixelHeight, 0, 0);
                run(blurPipeline, blurSet[0], 1, bloomWidth, bloomHeight, 1, 0);
                run(blurPipeline, blurSet[1], 0, bloomWidth, bloomHeight, 0, 1);
            }
            auto rb = Make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
            rb.renderPass = pass;
            rb.framebuffer = framebuffer;
            rb.renderArea = {{0, 0}, {m->pixelWidth, m->pixelHeight}};
            f.vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
            f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
            const VkViewport whole{0.0f, 0.0f, float(m->pixelWidth), float(m->pixelHeight), 0.0f, 1.0f};
            f.vkCmdSetViewport(cb, 0, 1, &whole);
            f.vkCmdSetScissor(cb, 0, 1, &rect);
            const ViewEffectParams p = MakeViewEffectParams(settings, m->pixelWidth, m->pixelHeight, projection,
                                                            float(m->pixelWidth) / float(m->width));
            f.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
            f.vkCmdDraw(cb, 3, 1, 0, 0);
            f.vkCmdEndRenderPass(cb);
            m->Barrier(cb, m->SceneDepth().image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
            // the game's draws after this set their own state again: the main pass's viewport, and nothing counted as bound
            m->bound = Bound{};
            const VkViewport main{0.0f, float(m->pixelHeight), float(m->pixelWidth), -float(m->pixelHeight), 0.0f, 1.0f};
            f.vkCmdSetViewport(cb, 0, 1, &main);
            ++m->draws;
        }
    } fx{this};

    // ---- set-up ----
    bool CreateInstance(const VulkanHost& host, std::string& why) {
        if (!vkapi::LoadGlobal(f, host.getInstanceProcAddr)) { why = "no Vulkan loader"; return false; }
        std::uint32_t version = VK_API_VERSION_1_0;
        if (f.vkEnumerateInstanceVersion) f.vkEnumerateInstanceVersion(&version);
        if (version < VK_API_VERSION_1_1) { why = "the Vulkan loader is older than 1.1"; return false; }
        std::vector<const char*> extensions;
        for (const std::string& e : host.instanceExtensions) extensions.push_back(e.c_str());
        std::vector<const char*> layers;
        const bool validate = std::getenv("SC4_VKVALIDATE") && std::getenv("SC4_VKVALIDATE")[0] == '1';
        if (validate) {
            std::uint32_t n = 0;
            f.vkEnumerateInstanceLayerProperties(&n, nullptr);
            std::vector<VkLayerProperties> all(n);
            f.vkEnumerateInstanceLayerProperties(&n, all.data());
            for (const VkLayerProperties& l : all)
                if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) layers.push_back("VK_LAYER_KHRONOS_validation");
            if (layers.empty()) std::fprintf(stderr, "cVKGDriver: SC4_VKVALIDATE: the validation layer is not installed\n");
            else extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        auto app = Make<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName = "Open City Builder";
        app.pEngineName = "Open City Builder";
        app.apiVersion = VK_API_VERSION_1_1;
        auto ci = Make<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = std::uint32_t(extensions.size());
        ci.ppEnabledExtensionNames = extensions.data();
        ci.enabledLayerCount = std::uint32_t(layers.size());
        ci.ppEnabledLayerNames = layers.data();
        const VkResult r = f.vkCreateInstance(&ci, nullptr, &instance);
        if (r != VK_SUCCESS) { why = std::string("vkCreateInstance: ") + ResultName(r); return false; }
        vkapi::LoadInstance(f, instance);
        if (!layers.empty() && f.vkCreateDebugUtilsMessengerEXT) {
            auto mi = Make<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
            mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            mi.pfnUserCallback = OnValidation;
            mi.pUserData = &validationErrors;
            f.vkCreateDebugUtilsMessengerEXT(instance, &mi, nullptr, &messenger);
        }
        return true;
    }

    bool FormatHas(VkFormat fmt, VkFormatFeatureFlags want) const {
        VkFormatProperties p{};
        f.vkGetPhysicalDeviceFormatProperties(physical, fmt, &p);
        return (p.optimalTilingFeatures & want) == want;
    }

    // The device: Vulkan 1.1, a graphics queue that can present to the window, BC textures, the frame target's formats.
    // SC4_VKDEVICE=<text>: the first device whose name contains it (a test bed: "llvmpipe" for Mesa's lavapipe).
    bool PickDevice(std::string& why) {
        std::uint32_t n = 0;
        f.vkEnumeratePhysicalDevices(instance, &n, nullptr);
        std::vector<VkPhysicalDevice> all(n);
        if (n) f.vkEnumeratePhysicalDevices(instance, &n, all.data());
        const char* wanted = std::getenv("SC4_VKDEVICE");
        int bestRank = -1;
        std::string reasons;
        for (VkPhysicalDevice candidate : all) {
            VkPhysicalDeviceProperties p{};
            f.vkGetPhysicalDeviceProperties(candidate, &p);
            const auto skip = [&](const char* reason) { reasons += std::string(reasons.empty() ? "" : "; ") + p.deviceName + ": " + reason; };
            if (wanted && *wanted && !std::strstr(p.deviceName, wanted)) { skip("not SC4_VKDEVICE"); continue; }
            if (p.apiVersion < VK_API_VERSION_1_1) { skip("Vulkan 1.0 only"); continue; }
            VkPhysicalDeviceFeatures features{};
            f.vkGetPhysicalDeviceFeatures(candidate, &features);
            if (!features.textureCompressionBC) { skip("no BC (DXT) textures"); continue; }
            std::uint32_t en = 0;
            f.vkEnumerateDeviceExtensionProperties(candidate, nullptr, &en, nullptr);
            std::vector<VkExtensionProperties> ext(en);
            f.vkEnumerateDeviceExtensionProperties(candidate, nullptr, &en, ext.data());
            const bool swapchainExt = std::any_of(ext.begin(), ext.end(), [](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0; });
            if (surface && !swapchainExt) { skip("cannot present"); continue; }
            std::uint32_t fn = 0;
            f.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &fn, nullptr);
            std::vector<VkQueueFamilyProperties> families(fn);
            f.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &fn, families.data());
            std::uint32_t found = ~0u;
            for (std::uint32_t i = 0; i < fn && found == ~0u; ++i) {
                VkBool32 present = VK_TRUE;
                if (surface) f.vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &present);
                if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) found = i;
            }
            if (found == ~0u) { skip("no graphics queue for this window"); continue; }
            physical = candidate;   // for FormatHas
            const VkFormatFeatureFlags colorNeed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                                   VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                                   VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            const VkFormatFeatureFlags depthNeed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            VkFormat depth = FormatHas(VK_FORMAT_D32_SFLOAT, depthNeed) ? VK_FORMAT_D32_SFLOAT
                             : FormatHas(VK_FORMAT_X8_D24_UNORM_PACK32, depthNeed) ? VK_FORMAT_X8_D24_UNORM_PACK32 : VK_FORMAT_UNDEFINED;
            physical = VK_NULL_HANDLE;
            VkFormatProperties cp{};
            f.vkGetPhysicalDeviceFormatProperties(candidate, kColorFormat, &cp);
            if ((cp.optimalTilingFeatures & colorNeed) != colorNeed) { skip("no BGRA8 frame target"); continue; }
            if (depth == VK_FORMAT_UNDEFINED) { skip("no depth format to copy"); continue; }
            const int rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
                             : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 2 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1;
            if (rank > bestRank) {
                bestRank = rank;
                physical = candidate;
                properties = p;
                family = found;
                depthFormat = depth;
            }
        }
        // the loop leaves `physical` null after a rejected candidate; the best one is restored from `properties`
        if (bestRank < 0) {
            why = all.empty() ? "no Vulkan device" : "no Vulkan device can run the game (" + reasons + ")";
            return false;
        }
        for (VkPhysicalDevice candidate : all) {
            VkPhysicalDeviceProperties p{};
            f.vkGetPhysicalDeviceProperties(candidate, &p);
            if (p.deviceID == properties.deviceID && p.vendorID == properties.vendorID && std::strcmp(p.deviceName, properties.deviceName) == 0) { physical = candidate; break; }
        }
        f.vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        return true;
    }

    bool CreateDevice(std::string& why) {
        const float priority = 1.0f;
        auto qi = Make<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        qi.queueFamilyIndex = family;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        VkPhysicalDeviceFeatures features{};
        features.textureCompressionBC = VK_TRUE;
        VkPhysicalDeviceFeatures offered{};
        f.vkGetPhysicalDeviceFeatures(physical, &offered);
        features.geometryShader = geometryShaders = offered.geometryShader;
        const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        auto di = Make<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        di.pEnabledFeatures = &features;
        di.enabledExtensionCount = surface ? 1u : 0u;
        di.ppEnabledExtensionNames = extensions;
        const VkResult r = f.vkCreateDevice(physical, &di, nullptr, &device);
        if (r != VK_SUCCESS) { why = std::string("vkCreateDevice: ") + ResultName(r); return false; }
        vkapi::LoadDevice(f, device);
        f.vkGetDeviceQueue(device, family, 0, &queue);
        heap.Init(&f, device);
        stateAlign = std::max<VkDeviceSize>(16, properties.limits.minUniformBufferOffsetAlignment);
        return true;
    }

    // The most samples per pixel up to `wanted` that the device offers for the frame's color and depth and for reading the depth.
    bool samplesRefused = false;   // the frame target could not be made with more than one sample (no memory): one from then on
    VkSampleCountFlagBits UsableSamples(int wanted) const {
        const VkPhysicalDeviceLimits& l = properties.limits;
        const VkSampleCountFlags have = samplesRefused ? 1u : l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts & l.sampledImageDepthSampleCounts;
        for (int n : {8, 4, 2})
            if (n <= wanted && (have & std::uint32_t(n))) return VkSampleCountFlagBits(n);
        return VK_SAMPLE_COUNT_1_BIT;
    }

    bool CreateFramePass(Target& t) {
        // the frame target's pass: both attachments kept (the frame persists between frames, as OpenGL's framebuffer object)
        VkAttachmentDescription att[2]{};
        att[0].format = kColorFormat;
        att[1].format = depthFormat;
        for (int i = 0; i < 2; ++i) {
            att[i].samples = t.samples;
            att[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
        att[0].initialLayout = att[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att[1].initialLayout = att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        const VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;
        sub.pDepthStencilAttachment = &depthRef;
        // one pass after another on the same attachments, and the copies around them, in order
        const VkPipelineStageFlags attachStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        const VkAccessFlags attachAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkSubpassDependency deps[2]{};
        deps[0] = {VK_SUBPASS_EXTERNAL, 0, attachStages | VK_PIPELINE_STAGE_TRANSFER_BIT, attachStages,
                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, attachAccess, 0};
        deps[1] = {0, VK_SUBPASS_EXTERNAL, attachStages, attachStages | VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   attachAccess | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0};
        auto rp = Make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        rp.attachmentCount = 2;
        rp.pAttachments = att;
        rp.subpassCount = 1;
        rp.pSubpasses = &sub;
        rp.dependencyCount = 2;
        rp.pDependencies = deps;
        return Check(f.vkCreateRenderPass(device, &rp, nullptr, &t.pass), "vkCreateRenderPass");
    }

    bool CreateObjects() {

        VkDescriptorSetLayoutBinding stateBinding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
                                                  VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        auto li = Make<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        li.bindingCount = 1;
        li.pBindings = &stateBinding;
        if (!Check(f.vkCreateDescriptorSetLayout(device, &li, nullptr, &stateLayout), "vkCreateDescriptorSetLayout")) return false;
        VkDescriptorSetLayoutBinding textureBinding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        li.pBindings = &textureBinding;
        if (!Check(f.vkCreateDescriptorSetLayout(device, &li, nullptr, &textureLayout), "vkCreateDescriptorSetLayout")) return false;
        const VkDescriptorSetLayout sets[3] = {stateLayout, textureLayout, textureLayout};
        const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
        auto pl = Make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        pl.setLayoutCount = 3;
        pl.pSetLayouts = sets;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &push;
        if (!Check(f.vkCreatePipelineLayout(device, &pl, nullptr, &pipelineLayout), "vkCreatePipelineLayout")) return false;

        auto si = Make<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        si.codeSize = sizeof kGdVert;
        si.pCode = kGdVert;
        if (!Check(f.vkCreateShaderModule(device, &si, nullptr, &vertexShader), "vkCreateShaderModule")) return false;
        si.codeSize = sizeof kGdFrag;
        si.pCode = kGdFrag;
        if (!Check(f.vkCreateShaderModule(device, &si, nullptr, &fragmentShader), "vkCreateShaderModule")) return false;
        si.codeSize = sizeof kGdMsFrag;
        si.pCode = kGdMsFrag;
        if (!Check(f.vkCreateShaderModule(device, &si, nullptr, &multisampleShader), "vkCreateShaderModule (anti-aliasing)")) return false;
        if (geometryShaders) {
            si.codeSize = sizeof kGdBoundsGeom;
            si.pCode = kGdBoundsGeom;
            if (!Check(f.vkCreateShaderModule(device, &si, nullptr, &boundsShader), "vkCreateShaderModule (picture bounds)")) return false;
            si.codeSize = sizeof kGdMsBoundsFrag;
            si.pCode = kGdMsBoundsFrag;
            if (!Check(f.vkCreateShaderModule(device, &si, nullptr, &boundedShader), "vkCreateShaderModule (anti-aliasing in bounds)")) return false;
        }
        auto ci = Make<VkPipelineCacheCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO);
        f.vkCreatePipelineCache(device, &ci, nullptr, &pipelineCache);

        const VkDescriptorPoolSize stateSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 256};
        auto pi = Make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pi.maxSets = 256;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &stateSize;
        if (!Check(f.vkCreateDescriptorPool(device, &pi, nullptr, &statePool), "vkCreateDescriptorPool")) return false;

        std::uint8_t* mapped = nullptr;
        if (!MakeBuffer(16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, false, constants, constantsMemory, mapped)) return false;
        const std::uint8_t values[16] = {0xff, 0xff, 0xff, 0xff};   // RGBA white at 0, two zero floats at 4 and 12
        std::memcpy(mapped, values, sizeof values);

        for (Frame& fr : frames) {
            auto cp = Make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
            cp.queueFamilyIndex = family;
            if (!Check(f.vkCreateCommandPool(device, &cp, nullptr, &fr.pool), "vkCreateCommandPool")) return false;
            auto ai = Make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
            ai.commandPool = fr.pool;
            ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ai.commandBufferCount = 1;
            f.vkAllocateCommandBuffers(device, &ai, &fr.upload);
            f.vkAllocateCommandBuffers(device, &ai, &fr.draw);
            auto fi = Make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
            f.vkCreateFence(device, &fi, nullptr, &fr.fence);
            auto sem = Make<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
            f.vkCreateSemaphore(device, &sem, nullptr, &fr.acquired);
        }
        // the white texture an inactive stage samples
        white.format = kFmtARGB8888;
        white.width = white.height = 1;
        if (!MakeTexture(white)) return false;
        const std::uint32_t w = 0xffffffff;
        return Upload(white, 0, 0, 0, 1, 1, reinterpret_cast<const std::uint8_t*>(&w), 4);
    }

    // ---- swapchain ----
    void DestroySwapchain() {
        for (VkSemaphore s : rendered) f.vkDestroySemaphore(device, s, nullptr);
        rendered.clear();
        swapImages.clear();
        if (swapchain) f.vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
    }
    bool MakeSwapchain(int windowWidth, int windowHeight) {
        FinishAll();
        VkSurfaceCapabilitiesKHR caps{};
        if (f.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps) != VK_SUCCESS) return false;
        VkExtent2D extent = caps.currentExtent;
        if (extent.width == 0xffffffffu)
            extent = {std::clamp(std::uint32_t(std::max(1, windowWidth)), caps.minImageExtent.width, caps.maxImageExtent.width),
                      std::clamp(std::uint32_t(std::max(1, windowHeight)), caps.minImageExtent.height, caps.maxImageExtent.height)};
        if (extent.width == 0 || extent.height == 0) return false;   // minimized
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
            std::fprintf(stderr, "cVKGDriver: the window's surface cannot be copied to\n");
            return false;
        }
        if (swapFormat == VK_FORMAT_UNDEFINED) {
            std::uint32_t n = 0;
            f.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, nullptr);
            std::vector<VkSurfaceFormatKHR> formats(n);
            f.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, formats.data());
            for (VkFormat want : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32})
                for (const VkSurfaceFormatKHR& sf : formats)
                    if (swapFormat == VK_FORMAT_UNDEFINED && sf.format == want && sf.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) swapFormat = want;
            if (swapFormat == VK_FORMAT_UNDEFINED && !formats.empty()) {
                swapFormat = formats[0].format;
                std::fprintf(stderr, "cVKGDriver: no UNORM surface format; using format %d (colors may look brighter)\n", int(swapFormat));
            }
        }
        std::uint32_t modeCount = 0;
        f.vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &modeCount, nullptr);
        std::vector<VkPresentModeKHR> modes(modeCount);
        f.vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &modeCount, modes.data());
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;   // always there: vsync, as SDL_GL_SetSwapInterval(1)
        if (!vsync)
            for (VkPresentModeKHR m : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
                if (mode == VK_PRESENT_MODE_FIFO_KHR && std::find(modes.begin(), modes.end(), m) != modes.end()) mode = m;
        std::uint32_t count = std::max(caps.minImageCount + 1, 3u);
        if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
        auto ci = Make<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
        ci.surface = surface;
        ci.minImageCount = count;
        ci.imageFormat = swapFormat;
        ci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        ci.imageExtent = extent;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
        // the window is opaque whatever alpha the frame holds (cGLGDriver clears the window's alpha to 1 for the same reason)
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                              VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
            if (caps.supportedCompositeAlpha & a) { ci.compositeAlpha = a; break; }
        ci.presentMode = mode;
        ci.clipped = VK_TRUE;
        ci.oldSwapchain = swapchain;
        VkSwapchainKHR made = VK_NULL_HANDLE;
        const VkResult r = f.vkCreateSwapchainKHR(device, &ci, nullptr, &made);
        DestroySwapchain();
        if (r != VK_SUCCESS) { Check(r, "vkCreateSwapchainKHR"); return false; }
        swapchain = made;
        swapExtent = extent;
        std::uint32_t n = 0;
        f.vkGetSwapchainImagesKHR(device, swapchain, &n, nullptr);
        swapImages.resize(n);
        f.vkGetSwapchainImagesKHR(device, swapchain, &n, swapImages.data());
        rendered.resize(n);
        for (VkSemaphore& s : rendered) {
            auto sem = Make<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
            f.vkCreateSemaphore(device, &sem, nullptr, &s);
        }
        swapStale = false;
        return true;
    }

    void DestroyAll() {
        if (!device) return;
        f.vkDeviceWaitIdle(device);
        for (Frame& fr : frames) {
            fr.submitted = false;
            for (auto& d : fr.deletes) d();
            fr.deletes.clear();
            for (Chunk& c : fr.chunks) {
                f.vkDestroyBuffer(device, c.buffer, nullptr);
                f.vkFreeMemory(device, c.memory, nullptr);
                StreamMB() -= long(c.size >> 20);
            }
            fr.chunks.clear();
            if (fr.pool) f.vkDestroyCommandPool(device, fr.pool, nullptr);
            if (fr.fence) f.vkDestroyFence(device, fr.fence, nullptr);
            if (fr.acquired) f.vkDestroySemaphore(device, fr.acquired, nullptr);
            fr = Frame{};
        }
        DestroySwapchain();
        for (auto& kv : textures) DestroyImageNow(kv.second.image);
        textures.clear();
        DestroyImageNow(white.image);
        if (store.color.image) DestroyImageNow(store.color);
        if (store.depth.image) DestroyImageNow(store.depth);
        for (Target* t : {&scene, &frame}) {
            if (t->framebuffer) f.vkDestroyFramebuffer(device, t->framebuffer, nullptr);
            if (t->color.image) DestroyImageNow(t->color);
            if (t->depth.image) DestroyImageNow(t->depth);
            if (t->pass) f.vkDestroyRenderPass(device, t->pass, nullptr);
            *t = Target{};
        }
        fx.Destroy();
        for (auto& kv : pipelines) f.vkDestroyPipeline(device, kv.second, nullptr);
        pipelines.clear();
        for (auto& kv : samplers) f.vkDestroySampler(device, kv.second, nullptr);
        samplers.clear();
        for (VkDescriptorPool p : texturePools) f.vkDestroyDescriptorPool(device, p, nullptr);
        texturePools.clear();
        if (statePool) f.vkDestroyDescriptorPool(device, statePool, nullptr);
        if (constants) f.vkDestroyBuffer(device, constants, nullptr);
        if (constantsMemory) f.vkFreeMemory(device, constantsMemory, nullptr);
        if (pipelineCache) f.vkDestroyPipelineCache(device, pipelineCache, nullptr);
        if (vertexShader) f.vkDestroyShaderModule(device, vertexShader, nullptr);
        if (fragmentShader) f.vkDestroyShaderModule(device, fragmentShader, nullptr);
        if (multisampleShader) f.vkDestroyShaderModule(device, multisampleShader, nullptr);
        if (boundsShader) f.vkDestroyShaderModule(device, boundsShader, nullptr);
        if (boundedShader) f.vkDestroyShaderModule(device, boundedShader, nullptr);
        if (pipelineLayout) f.vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (stateLayout) f.vkDestroyDescriptorSetLayout(device, stateLayout, nullptr);
        if (textureLayout) f.vkDestroyDescriptorSetLayout(device, textureLayout, nullptr);
        heap.Destroy();
        f.vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
    }
    void DestroyInstance() {
        if (!instance) return;
        if (surface) f.vkDestroySurfaceKHR(instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
        if (messenger) f.vkDestroyDebugUtilsMessengerEXT(instance, messenger, nullptr);
        messenger = VK_NULL_HANDLE;
        f.vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
    }
};

// =====================================================================================================================

cVKGDriver::cVKGDriver() : impl_(new Impl) { impl_->currentMode.id = -1; }
cVKGDriver::~cVKGDriver() { DetachContext(); }

std::unique_ptr<cVKGDriver> cVKGDriver::Create(const VulkanHost& host, std::uint32_t width, std::uint32_t height, std::uint32_t pixelWidth,
                                               std::uint32_t pixelHeight, IModeSource* modes, std::string& why) {
    std::unique_ptr<cVKGDriver> d(new cVKGDriver);
    Impl& m = *d->impl_;
    m.vsync = host.vsync;
    if (!m.CreateInstance(host, why)) { m.DestroyInstance(); return nullptr; }
    if (host.createSurface) m.surface = host.createSurface(m.instance);
    if (!m.PickDevice(why) || !m.CreateDevice(why)) { m.DestroyAll(); m.DestroyInstance(); return nullptr; }
    m.width = width;
    m.height = height;
    m.pixelWidth = pixelWidth ? pixelWidth : width;
    m.pixelHeight = pixelHeight ? pixelHeight : height;
    m.vw = width;
    m.vh = height;
    m.sceneSamples = m.UsableSamples(CurrentAntiAliasing());
    if (!m.CreateObjects()) { why = "a Vulkan object could not be made"; m.DestroyAll(); m.DestroyInstance(); return nullptr; }
    m.MakeFrame();
    if (!m.frame.framebuffer) { why = "the frame target could not be made"; m.DestroyAll(); m.DestroyInstance(); return nullptr; }
    m.table.Init();
    // the mode the window already is (cGLGDriver::Create: the hardware driver, windowed, texture combine supported)
    m.currentMode = sGDMode{};
    m.currentMode.id = 0;
    m.currentMode.width = width;
    m.currentMode.height = height;
    m.currentMode.bitsPerPixel = 32;
    m.currentMode.flags[0] = 1u << 16;
    m.currentMode.reserved30 = SoftwareRendering() ? 0 : 1;
    reinterpret_cast<std::uint8_t*>(&m.currentMode)[0x29] = 1;
    if (modes) m.modeList = std::make_unique<cVideoModeList>(modes);
    return d;
}

RendererFacts cVKGDriver::Facts() const {
    const Impl& m = *impl_;
    RendererFacts f;
    f.api = "Vulkan";
    f.antiAliasing = m.UsableSamples(4) != VK_SAMPLE_COUNT_1_BIT;
    const std::uint32_t v = m.properties.apiVersion;
    f.apiVersion = std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." + std::to_string(VK_API_VERSION_PATCH(v));
    switch (m.properties.vendorID) {   // the vendor strings OpenGL drivers give, which the rules were written against
    case 0x1002: f.vendor = "AMD"; break;
    case 0x10de: f.vendor = "NVIDIA Corporation"; break;
    case 0x8086: f.vendor = "Intel"; break;
    default: f.vendor = m.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "Mesa" : "Vulkan"; break;
    }
    f.driverVersion = std::to_string(m.properties.driverVersion);
    f.card = m.properties.deviceName;
    f.textureStages = int(std::min<std::uint32_t>(m.properties.limits.maxPerStageDescriptorSampledImages, 32));
    f.dxt = true;   // a device without BC textures is not taken
    VkDeviceSize best = 0;
    for (std::uint32_t i = 0; i < m.memory.memoryHeapCount; ++i)
        if (m.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) best = std::max(best, m.memory.memoryHeaps[i].size);
    if (m.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && m.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
        f.videoMemoryMB = float(best >> 20);
    return f;
}

std::uint32_t cVKGDriver::ValidationErrors() const { return impl_->validationErrors.load(); }
IBackingStore* cVKGDriver::BackingStore() { return &impl_->store; }
IViewEffects* cVKGDriver::ViewEffects() { return &impl_->fx; }
int cVKGDriver::Samples() const { return int(impl_->sceneSamples); }
// The scene target, its pipelines, the backing store and the effects' shader (it reads the scene's depth) hold the sample count.
bool cVKGDriver::ApplyAntiAliasing() {
    Impl& m = *impl_;
    if (m.gone) return false;
    const VkSampleCountFlagBits wanted = m.UsableSamples(CurrentAntiAliasing());
    if (wanted == m.sceneSamples) return false;
    m.FinishAll();
    m.store.Destroy();
    m.FinishAll();   // the store's images go now
    for (auto it = m.pipelines.begin(); it != m.pipelines.end();) {
        if (it->first.samples <= 1) { ++it; continue; }
        m.f.vkDestroyPipeline(m.device, it->second, nullptr);
        it = m.pipelines.erase(it);
    }
    m.bound = Impl::Bound{};
    m.fx.Destroy();
    m.fx.failed = false;
    m.sceneSamples = wanted;
    m.MakeScene();
    if (m.store.wantedW) m.store.CreatePixels(m.store.wantedW, m.store.wantedH);   // also one that could not be made before
    return true;
}
std::uint32_t cVKGDriver::PixelWidth() const { return impl_->pixelWidth; }
std::uint32_t cVKGDriver::PixelHeight() const { return impl_->pixelHeight; }
std::uint32_t cVKGDriver::DrawCalls() const { return impl_->draws; }
std::uint32_t cVKGDriver::PipelineCount() const { return static_cast<std::uint32_t>(impl_->pipelines.size()); }

void cVKGDriver::DetachContext() {
    Impl& m = *impl_;
    if (m.gone) return;
    m.DestroyAll();
    m.DestroyInstance();
    m.gone = true;
}

// ---- state (as cGLGDriver) ----
void cVKGDriver::ColorMask(bool enable) { cGDriverBase::ColorMask(enable); }
void cVKGDriver::DepthFunc(eGDTestFunc f) { cGDriverBase::DepthFunc(f); }
void cVKGDriver::DepthMask(bool e) { cGDriverBase::DepthMask(e); }
void cVKGDriver::BlendFunc(eGDBlend s, eGDBlend d) { cGDriverBase::BlendFunc(s, d); }
void cVKGDriver::AlphaFunc(eGDTestFunc f, float ref) { cGDriverBase::AlphaFunc(f, ref); }
void cVKGDriver::Enable(eGDDriverState s) {
    cGDriverBase::Enable(s);
    if (s == state::Texturing) MarkStage(true);
}
void cVKGDriver::Disable(eGDDriverState s) {
    cGDriverBase::Disable(s);
    if (s == state::Texturing) MarkStage(false);
}
void cVKGDriver::MarkStage(bool enabled) {
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    r.textureEnabled = enabled ? 1 : 0;
    r.dirty = 1;
    m.anyStageDirty = true;
}
void cVKGDriver::TexStageCoord(eGDTexCoordSource source) {
    const std::uint32_t index = ((source & 8) << 28) | (source >> 4);
    if (impl_->stageCount > mirror_.currentStage && mirror_.currentStage < 2) impl_->recorder.SetStageCameraSpaceCoords(mirror_.currentStage, index == 1);
}
void cVKGDriver::TexStageMatrix(const float* m, std::uint32_t, std::uint32_t, eGDTexMatFlags) {
    const std::uint32_t stage = mirror_.currentStage;
    if (stage >= 2) return;
    impl_->recorder.SetStageTransform(stage, m);
}
void cVKGDriver::ColorMultiplier(float r, float g, float b) { impl_->colorMulRgba[0] = r; impl_->colorMulRgba[1] = g; impl_->colorMulRgba[2] = b; impl_->recorder.SetColorMultiplier(impl_->colorMulRgba); }
void cVKGDriver::AlphaMultiplier(float a) { impl_->colorMulRgba[3] = a; impl_->recorder.SetColorMultiplier(impl_->colorMulRgba); }
void cVKGDriver::TexStage(std::uint32_t stage) {
    if (stage < impl_->stageCount) cGDriverBase::TexStage(stage);
    else impl_->error = 2;
}
void cVKGDriver::GenTextures(int count, std::uint32_t* ids) {
    for (int i = 0; i < count; ++i) ids[i] = impl_->table.NewTexture();
}
void cVKGDriver::DeleteTextures(int count, const std::uint32_t* ids) {
    for (int i = 0; i < count; ++i) {
        if (ids[i] == 0) continue;
        impl_->table.FreeTexture(ids[i]);
        // the next new texture gets this id again: a stage that still has it must not take that one for already set
        for (auto& r : impl_->records) {
            if (r.textureId != ids[i]) continue;
            r.textureId = 0;
            r.textureHasAlpha = 0;
            r.dirty = 1;
            impl_->anyStageDirty = true;
        }
    }
}
bool cVKGDriver::IsTexture(std::uint32_t id) { return impl_->table.IsValid(id); }
void cVKGDriver::BindTexture(eGDTextureTarget target, std::uint32_t id) {
    Impl& m = *impl_;
    if (target != 0) {
        m.error = 1;
        return;
    }
    m.bindMode = true;
    TextureParams p;
    if (!m.table.GetTextureParams(id, p)) m.table.GetTextureParams(0, p);
    auto& r = m.records[mirror_.currentStage & 1];
    m.anyStageDirty = true;
    r.dirty = 1;
    r.appliedEnvMode = 0xffffffffu;
    r.magFilter = p.magFilter;
    r.minFilter = p.minFilter;
    r.wrapS = p.wrapS;
    r.wrapT = p.wrapT;
    r.textureId = id;
    r.textureHasAlpha = m.table.HasAlpha(id) ? 1 : 0;
}
void cVKGDriver::SetTexture(std::uint32_t id, std::uint32_t stage) {
    Impl& m = *impl_;
    auto& r = m.records[stage & 1];
    if (r.textureId == id) return;
    m.bindMode = false;
    m.anyStageDirty = true;
    r.dirty = 1;
    r.appliedEnvMode = 0xffffffffu;
    r.textureId = id;
    r.textureHasAlpha = m.table.HasAlpha(id) ? 1 : 0;
}
std::uint32_t cVKGDriver::GetTexture(std::uint32_t stage) const { return impl_->records[stage & 1].textureId; }
void cVKGDriver::TexParameter(eGDTextureTarget, eGDTextureParamType param, eGDTextureParam value) {
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    if (m.bindMode && !m.table.SetTextureParam(r.textureId, param, value)) {
        m.error = 1;
        return;
    }
    std::uint32_t* field = nullptr;
    switch (param) {
    case 0: field = &r.magFilter; break;
    case 1: field = &r.minFilter; break;
    case 2: field = &r.wrapS; break;
    case 3: field = &r.wrapT; break;
    default: break;
    }
    if (field) {
        if (*field == value) return;
        *field = value;
    }
    m.anyStageDirty = true;
    r.dirty = 1;
}
void cVKGDriver::TexEnv(eGDTextureEnvTarget target, eGDTextureEnvParamType param, eGDTextureEnvModeParam mode) {
    cGDriverBase::TexEnv(target, param, mode);
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    m.anyStageDirty = true;
    r.dirty = 1;
    r.envMode = mode;
}
void cVKGDriver::TexEnv(eGDTextureEnvTarget, eGDTextureEnvParamType, const float* values) { impl_->recorder.SetTextureFactor(values); }
void cVKGDriver::SetCombiner(const cGDCombiner& combiner, std::uint32_t stageIndex) {
    Impl& m = *impl_;
    auto& stage = m.records[stageIndex & 1];
    stage.envMode = 4;
    stage.dirty = 1;
    stage.appliedEnvMode = 0xffffffffu;
    m.anyStageDirty = true;
    const auto* raw = reinterpret_cast<const std::uint8_t*>(&combiner);
    if (raw[0] == 0xff) return;
    static constexpr std::uint32_t kColorOperand[4] = {2, 3, 4, 5}, kAlphaOperand[4] = {4, 5, 4, 5};
    stage.rgbCombine = raw[0];
    stage.alphaCombine = raw[4];
    for (int i = 0; i < 3; ++i) {
        stage.rgbSource[i] = raw[1 + i] & 0xf;
        stage.alphaSource[i] = raw[5 + i] & 0xf;
        stage.rgbOperand[i] = kColorOperand[(raw[1 + i] >> 4) & 3];
        stage.alphaOperand[i] = kAlphaOperand[(raw[5 + i] >> 4) & 3];
    }
    stage.rgbScale = raw[8];
    stage.alphaScale = raw[9];
}
std::uint32_t cVKGDriver::CreateTexture(eGDInternalTextureFormat format, std::uint32_t width, std::uint32_t height, std::uint32_t mips, eGDTextureHintFlags hint) {
    Impl& m = *impl_;
    const std::uint32_t id = m.table.NewTexture();
    if (!m.table.CreateTexture(id, hint, format, width, height, mips)) m.error = 3;
    return id;
}
void cVKGDriver::LoadTextureLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                                  eGDTextureFormat format, eGDType type, std::uint32_t rowLength, const void* pixels) {
    Impl& m = *impl_;
    if (!m.table.LoadTextureLevel(id, level, x, y, w, h, format, type, rowLength, pixels)) m.error = 3;
}
void cVKGDriver::ClearColor(float r, float g, float b, float a) { cGDriverBase::ClearColor(r, g, b, a); }
void cVKGDriver::Flush() {}
int cVKGDriver::GetError() { int e = impl_->error; impl_->error = 0; return e; }
int cVKGDriver::VertexFormatStride(eGDVertexFormat f) const { return nRZSimGL::StandardVFStride(f); }
void cVKGDriver::MatrixMode(eGDMatrixTarget t) { impl_->matrixTarget = t; }
void cVKGDriver::LoadMatrix(const float* m) {
    Impl& s = *impl_;
    if (s.matrixTarget == 0) s.recorder.SetTransform(dx7::kTransformView, m);
    else if (s.matrixTarget == 1) s.recorder.SetTransform(dx7::kTransformProjection, m);
}
void cVKGDriver::LoadIdentity() {
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    LoadMatrix(identity);
}
void cVKGDriver::SetViewport() {
    Impl& s = *impl_;
    s.vx = s.vy = 0;
    s.vw = s.width;
    s.vh = s.height;
    s.scissor = false;
}
void cVKGDriver::SetViewport(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    Impl& s = *impl_;
    s.vx = x; s.vy = y; s.vw = w; s.vh = h;
    s.scissor = true;
}
void cVKGDriver::GetViewport(std::uint32_t out[4]) {
    const Impl& s = *impl_;
    out[0] = s.vx; out[1] = s.vy; out[2] = s.vx + s.vw; out[3] = s.vy + s.vh;
}

// ---- clear: inside the frame's pass, limited by an active scissor, as cGLGDriver's glClear ----
void cVKGDriver::Clear(std::uint32_t mask) {
    Impl& s = *impl_;
    const bool doColor = (mask & kClearColor) != 0, doDepth = (mask & kClearDepth) != 0;
    if ((!doColor && !doDepth) || s.gone) return;
    const VkRect2D rect = s.ScissorRect();
    if (rect.extent.width == 0 || rect.extent.height == 0) return;
    s.EnsurePass();
    const std::uint32_t argb = mirror_.clearColor;
    VkClearAttachment att[2]{};
    std::uint32_t n = 0;
    if (doColor) {
        att[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        att[n].colorAttachment = 0;
        att[n].clearValue.color = {{float(argb >> 16 & 0xff) / 255.0f, float(argb >> 8 & 0xff) / 255.0f, float(argb & 0xff) / 255.0f, float(argb >> 24) / 255.0f}};
        ++n;
    }
    if (doDepth) {
        att[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        att[n].clearValue.depthStencil = {std::clamp(mirror_.clearDepth, 0.0f, 1.0f), 0};
        ++n;
    }
    const VkClearRect cr{rect, 0, 1};
    s.f.vkCmdClearAttachments(s.frames[s.slot].draw, n, att, 1, &cr);
    ++s.draws;
}

// ---- drawing (as cGLGDriver) ----
void cVKGDriver::InterleavedArrays(eGDVertexFormat format, int stride, const void* data) {
    Impl& s = *impl_;
    s.format = format;
    const int natural = nRZSimGL::StandardVFStride(format);
    s.stride = stride == 0 ? natural : stride;
    s.base = static_cast<const std::uint8_t*>(data);
}

void cVKGDriver::DrawArrays(eGDPrimType mode, int first, int count) {
    Impl& s = *impl_;
    if (count < 1 || mode > 7 || !s.base) return;
    if ((s.format != vf::V3F_C4UB && s.format != vf::V3F_T2F && s.format != vf::V3F_C4UB_T2F && s.format != vf::V3F_C4UB_2T2F)) {
        { char note[64]; std::snprintf(note, sizeof note, "DrawArrays(vertex format %#x)", unsigned(s.format)); Unsupported(note); }
        return;
    }
    std::vector<std::uint16_t>& indices = s.scratchIndices;
    indices.clear();
    VkPrimitiveTopology type = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    switch (mode) {
    case prim::Points: type = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case prim::Lines: type = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case prim::LineStrip: type = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case prim::Triangles: break;
    case prim::TriangleStrip: type = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case prim::TriangleFan:
        indices.resize(static_cast<std::size_t>(count - 2) * 3);
        nSGLDX7::GenerateIndexedTriListForTriangleFan(static_cast<int>(indices.size()), indices.data());
        break;
    case prim::Quads:
        indices.resize(static_cast<std::size_t>(count >> 1) * 3);
        nSGLDX7::GenerateIndexedTriListForQuads(count, indices.data());
        break;
    case prim::QuadStrip:
        indices.resize(static_cast<std::size_t>(count - 2) * 3);
        nSGLDX7::GenerateIndexedTriListForQuadStrip(count, indices.data());
        break;
    }
    Encode(type, s.base + std::size_t(first) * s.stride, count, indices.empty() ? nullptr : indices.data(), static_cast<int>(indices.size()));
}

void cVKGDriver::DrawElements(eGDPrimType mode, int count, eGDType indexType, const void* indices) {
    Impl& s = *impl_;
    if (count < 1 || mode > 7 || !s.base) return;
    if ((s.format != vf::V3F_C4UB && s.format != vf::V3F_T2F && s.format != vf::V3F_C4UB_T2F && s.format != vf::V3F_C4UB_2T2F)) {
        { char note[64]; std::snprintf(note, sizeof note, "DrawElements(vertex format %#x)", unsigned(s.format)); Unsupported(note); }
        return;
    }
    if (mode != prim::Triangles || (indexType != 1 && indexType != 3 && indexType != 5)) {
        Unsupported("DrawElements(mode/index type)");
        return;
    }
    std::vector<std::uint32_t>& idx = s.scratchWide;
    idx.resize(static_cast<std::size_t>(count));
    std::uint32_t lo = 0xffffffff, hi = 0;
    for (int i = 0; i < count; ++i) {
        std::uint32_t v = indexType == 1 ? static_cast<const std::uint8_t*>(indices)[i]
                          : indexType == 3 ? static_cast<const std::uint16_t*>(indices)[i]
                                           : static_cast<const std::uint32_t*>(indices)[i];
        idx[static_cast<std::size_t>(i)] = v;
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    const int vertexCount = static_cast<int>(hi - lo + 1);
    std::vector<std::uint16_t>& rebased = s.scratchIndices;
    rebased.resize(idx.size());
    for (std::size_t i = 0; i < idx.size(); ++i) rebased[i] = static_cast<std::uint16_t>(idx[i] - lo);
    Encode(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, s.base + std::size_t(lo) * s.stride, vertexCount, rebased.data(), count);
}

void cVKGDriver::Encode(VkPrimitiveTopology topology, const std::uint8_t* vertices, int vertexCount, const std::uint16_t* indices, int indexCount) {
    Impl& s = *impl_;
    if (s.gone) return;
    s.BoundStream();
    s.ApplyDirtyStages();
    PipelineKey key{};
    key.alphaTest = mirror_.alphaTest;
    key.alphaFunc = static_cast<std::uint8_t>(mirror_.alphaFunc);
    Texture* stageTexture[2] = {&s.white, &s.white};
    for (int st = 0; st < 2; ++st) {
        const StageCfg& c = s.cfg[st];
        if (!c.Active() || !s.table.HasTexture(c.texture)) continue;
        auto it = s.textures.find(c.texture);
        if (it == s.textures.end()) continue;
        key.on[st] = true;
        stageTexture[st] = &it->second;
        const std::uint8_t ops[6] = {std::uint8_t(c.colorOp), std::uint8_t(c.colorArg1), std::uint8_t(c.colorArg2),
                                     std::uint8_t(c.alphaOp), std::uint8_t(c.alphaArg1), std::uint8_t(c.alphaArg2)};
        std::memcpy(key.ops[st], ops, 6);
    }
    if (const std::uint32_t only = DebugOnlyTexture(); only && (!key.on[0] || s.cfg[0].texture != only)) return;
    key.blend = mirror_.blend;
    if (mirror_.blend) {
        key.blendSrc = std::uint8_t(mirror_.blendSrc);
        key.blendDst = std::uint8_t(mirror_.blendDst);
    }
    bool test = mirror_.depthTest, write = mirror_.depthWrite;
    if (Debug().noDepth) test = write = false;
    if (!test) write = false;
    key.depthTest = test;
    key.depthWrite = write;
    key.depthFunc = test ? std::uint8_t(mirror_.depthFunc & 7) : 0;
    key.cull = mirror_.cull && !Debug().noCull;
    key.topology = std::uint8_t(topology);
    key.layout = s.format == vf::V3F_T2F ? 0 : 1;
    key.stride = std::uint32_t(s.stride);
    key.samples = std::uint8_t(s.At().samples);
    key.mark = MarkOf(mirror_, key.on[0], key.ops[0]);
    key.layer = LayerOf(mirror_);
    const VkPipeline pipeline = s.Pipeline(key);
    if (!pipeline) return;

    // the stream: shader state (when it changed), vertices, indices
    dx7::MetalRenderState dc = s.recorder.Snapshot();
    dc.stride = static_cast<std::uint32_t>(s.stride);
    dc.alphaRef = AlphaRefByte(mirror_.alphaRef);
    if (Debug().red) dc.texMode |= 0x100u;
    dc.texMode |= Debug().mode;
    std::size_t vertexChunk = 0, indexChunk = 0;
    VkDeviceSize vertexAt = 0, indexAt = 0;
    std::uint8_t* at = nullptr;
    const VkDeviceSize vertexBytes = VkDeviceSize(vertexCount) * VkDeviceSize(s.stride);
    if (!s.Stream(vertexBytes, 4, vertexChunk, vertexAt, at)) { Unsupported("draw without stream memory"); return; }
    std::memcpy(at, vertices, std::size_t(vertexBytes));
    if (indices) {
        if (!s.Stream(VkDeviceSize(indexCount) * 2, 4, indexChunk, indexAt, at)) { Unsupported("draw without stream memory"); return; }
        std::memcpy(at, indices, std::size_t(indexCount) * 2);
    }
    Frame& fr = s.frames[s.slot];
    VkCommandBuffer cb = s.DrawCmd();
    s.EnsurePass();
    Impl::Bound& b = s.bound;
    if (!b.stateValid || std::memcmp(&dc, &b.state, sizeof dc) != 0) {
        std::size_t stateChunk = 0;
        VkDeviceSize stateAt = 0;
        if (!s.Stream(sizeof dc, s.stateAlign, stateChunk, stateAt, at)) { Unsupported("draw without stream memory"); return; }
        std::memcpy(at, &dc, sizeof dc);
        const std::uint32_t offset = std::uint32_t(stateAt);
        const VkDescriptorSet set = fr.chunks[stateChunk].stateSet;
        s.f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipelineLayout, 0, 1, &set, 1, &offset);
        b.stateSet = set;
        b.stateOffset = offset;
        b.state = dc;
        b.stateValid = true;
    }
    if (b.pipeline != pipeline) {
        s.f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        b.pipeline = pipeline;
    }
    float viewport[4];
    s.ViewportTransform(viewport);
    if (!b.viewportSet || std::memcmp(viewport, b.viewport, sizeof viewport) != 0) {
        s.f.vkCmdPushConstants(cb, s.pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof viewport, viewport);
        std::memcpy(b.viewport, viewport, sizeof viewport);
        b.viewportSet = true;
    }
    const VkRect2D rect = s.ScissorRect();
    if (std::memcmp(&rect, &b.scissor, sizeof rect) != 0) {
        s.f.vkCmdSetScissor(cb, 0, 1, &rect);
        b.scissor = rect;
    }
    static const StageCfg kDefaultStage;
    for (int st = 0; st < 2; ++st) {
        Texture& t = *stageTexture[st];
        const VkDescriptorSet set = s.TextureSet(t, !key.on[st] ? kDefaultStage : ReadsBlended(mirror_, st, key.samples) ? s.cfg[st].Blended() : s.cfg[st]);
        if (!set) { Unsupported("draw without a texture descriptor"); return; }
        t.lastDrawn = s.segment;
        if (b.textureSet[st] != set) {
            s.f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipelineLayout, std::uint32_t(1 + st), 1, &set, 0, nullptr);
            b.textureSet[st] = set;
        }
    }
    s.f.vkCmdBindVertexBuffers(cb, 0, 1, &fr.chunks[vertexChunk].buffer, &vertexAt);
    if (indices) {
        s.f.vkCmdBindIndexBuffer(cb, fr.chunks[indexChunk].buffer, indexAt, VK_INDEX_TYPE_UINT16);
        s.f.vkCmdDrawIndexed(cb, std::uint32_t(indexCount), 1, 0, 0, 0);
    } else {
        s.f.vkCmdDraw(cb, std::uint32_t(vertexCount), 1, 0, 0);
    }
    ++s.draws;
}

// ---- presentation ----
void cVKGDriver::PresentFrame(int x, int y, int width, int height, int windowWidth, int windowHeight) {
    Impl& s = *impl_;
    if (s.gone) return;
    std::uint32_t image = ~0u;
    if (s.surface) {
        const bool resized = s.swapchain && (std::uint32_t(windowWidth) != s.swapExtent.width || std::uint32_t(windowHeight) != s.swapExtent.height);
        if (!s.swapchain || s.swapStale || resized) s.MakeSwapchain(windowWidth, windowHeight);
        if (s.swapchain) {
            const VkResult r = s.f.vkAcquireNextImageKHR(s.device, s.swapchain, ~0ull, s.frames[s.slot].acquired, VK_NULL_HANDLE, &image);
            if (r == VK_ERROR_OUT_OF_DATE_KHR) { s.swapStale = true; image = ~0u; }
            else if (r == VK_SUBOPTIMAL_KHR) s.swapStale = true;
            else if (r != VK_SUCCESS) { s.Check(r, "vkAcquireNextImageKHR"); image = ~0u; }
        }
    }
    if (image == ~0u) {   // nothing to show on (a hidden window, a minimized one): the frame is only finished
        s.Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        s.NextFrame();
        return;
    }
    VkCommandBuffer cb = s.DrawCmd();
    s.EndPass();
    const VkImage target = s.swapImages[image];
    s.Barrier(cb, target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    s.f.vkCmdClearColorImage(cb, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
    auto mb = Make<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    s.f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkImage picture = s.FrameSource(cb);
    // the rectangle inside the swapchain image (the frame's part that falls outside is cut proportionally)
    const int ew = int(s.swapExtent.width), eh = int(s.swapExtent.height);
    const int dx0 = std::clamp(x, 0, ew), dy0 = std::clamp(y, 0, eh), dx1 = std::clamp(x + width, 0, ew), dy1 = std::clamp(y + height, 0, eh);
    if (dx1 > dx0 && dy1 > dy0 && width > 0 && height > 0) {
        const double sx = double(s.pixelWidth) / width, sy = double(s.pixelHeight) / height;
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[0] = {int(std::lround((dx0 - x) * sx)), int(std::lround((dy0 - y) * sy)), 0};
        blit.srcOffsets[1] = {int(std::lround((dx1 - x) * sx)), int(std::lround((dy1 - y) * sy)), 1};
        blit.dstOffsets[0] = {dx0, dy0, 0};
        blit.dstOffsets[1] = {dx1, dy1, 1};
        const bool exact = width == int(s.pixelWidth) && height == int(s.pixelHeight);
        s.f.vkCmdBlitImage(cb, picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                           exact ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }
    s.FrameSourceDone(cb);
    s.Barrier(cb, target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
    s.Submit(s.frames[s.slot].acquired, s.rendered[image]);
    auto pi = Make<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &s.rendered[image];
    pi.swapchainCount = 1;
    pi.pSwapchains = &s.swapchain;
    pi.pImageIndices = &image;
    const VkResult r = s.f.vkQueuePresentKHR(s.queue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) s.swapStale = true;
    else if (r != VK_SUCCESS) s.Check(r, "vkQueuePresentKHR");
    s.NextFrame();
}

bool cVKGDriver::ReadBack(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) {
    Impl& s = *impl_;
    if (s.gone) return false;
    const VkDeviceSize bytes = VkDeviceSize(s.pixelWidth) * s.pixelHeight * 4;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::uint8_t* mapped = nullptr;
    if (!s.MakeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, buffer, memory, mapped)) return false;
    VkCommandBuffer cb = s.DrawCmd();
    s.EndPass();
    const VkImage picture = s.FrameSource(cb);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {s.pixelWidth, s.pixelHeight, 1};
    s.f.vkCmdCopyImageToBuffer(cb, picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    auto hb = Make<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = buffer;
    hb.size = VK_WHOLE_SIZE;
    s.f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hb, 0, nullptr);
    s.FrameSourceDone(cb);
    s.FinishAll();
    const VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
    s.f.vkInvalidateMappedMemoryRanges(s.device, 1, &mr);
    bgra.assign(mapped, mapped + bytes);   // the frame target is top-down and B, G, R, A already
    for (std::size_t i = 3; i < bgra.size(); i += 4) bgra[i] = 0xff;   // the frame's alpha is not part of the picture (DrawMark)
    width = s.pixelWidth;
    height = s.pixelHeight;
    s.f.vkDestroyBuffer(s.device, buffer, nullptr);
    s.f.vkFreeMemory(s.device, memory, nullptr);
    return true;
}

// ---- video modes (as cGLGDriver) ----
int cVKGDriver::CountVideoModes() { return impl_->modeList ? impl_->modeList->CountVideoModes() : 0; }
bool cVKGDriver::GetVideoModeInfo(std::uint32_t index, sGDMode& mode) {
    if (!impl_->modeList || !impl_->modeList->GetVideoModeInfo(index, mode)) {
        impl_->error = 2;
        return false;
    }
    return true;
}
bool cVKGDriver::GetVideoModeInfo(sGDMode& mode) {
    mode = impl_->currentMode;
    return true;
}
bool cVKGDriver::SetVideoMode(int mode, void*, bool, bool) {
    Impl& m = *impl_;
    if (mode == -1) {
        m.currentMode.id = -1;
        return true;
    }
    sGDMode info{};
    if (!m.modeList || mode < 0 || !m.modeList->GetVideoModeInfo(static_cast<std::uint32_t>(mode), info)) {
        m.error = 2;
        return false;
    }
    m.currentMode = info;
    if (info.width != m.width || info.height != m.height) {
        m.pixelWidth = std::uint32_t(std::lround(double(m.pixelWidth) * info.width / m.width));
        m.pixelHeight = std::uint32_t(std::lround(double(m.pixelHeight) * info.height / m.height));
        m.width = info.width;
        m.height = info.height;
        if (!m.gone) m.MakeFrame();
        m.vx = m.vy = 0;
        m.vw = m.width;
        m.vh = m.height;
        m.scissor = false;
    }
    return true;
}

}  // namespace gd
