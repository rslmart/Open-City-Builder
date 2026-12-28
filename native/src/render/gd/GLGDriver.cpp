#include "render/gd/GLGDriver.h"

#include <epoxy/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "render/GDIndexOps.h"
#include "render/SimGL.h"
#include "render/TextureStageData.h"
#include "render/gd/TextureTable.h"
#include "platform/LiveCount.h"
#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "render/dx7/dx7_to_metal_bridge.h"

// The thread check (OCB_THREADCHECK): every driver entry point runs on the main thread, except the texture table's, which the
// simulation thread reaches from its tick and which queue their GL work for the main thread (platform/CityLock.h).
#define GL_ON_MAIN() platform::AssertMainThread(__func__)

namespace gd {

namespace {

// DX7Emulator.metal's gd_vs / gd_fs in GLSL. The state block is dx7::MetalRenderState (std140 lays it out byte for byte:
// five mat4, five vec4, eight uint). Specialisation is by #defines in place of Metal's function constants. The game's
// projection matrices are OpenGL style already (clip z in [-w, w]), so unlike the Metal shader there is no z remap.
const char* const kStateBlock = R"(
layout(std140) uniform RenderState {
    mat4 world, view, projection, texMat0, texMat1;
    vec4 textureFactor, colorMul, ambient, lightDirection, lightDiffuse;
    uint stride, alphaRef, texMode, flags, alphaFunc, fvf, pad0, pad1;
} c;
)";

const char* const kVertexShader = R"(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec2 aUv0;
layout(location = 3) in vec2 aUv1;
out vec4 vColor;
out vec2 vUv0, vUv1;
// The game's viewport as an exact transform inside the full frame (x, y scale; x, y offset, applied in clip space).
uniform vec4 uViewport;
void main() {
    vec4 eye = c.view * (c.world * vec4(aPos, 1.0));
    gl_Position = c.projection * eye;
    gl_Position.xy = gl_Position.xy * uViewport.xy + uViewport.zw * gl_Position.w;
    vColor = aColor * c.colorMul;
    vUv0 = c.stride >= 24u || c.stride == 20u ? aUv0 : vec2(0.0);
    vUv1 = c.stride >= 32u ? aUv1 : vUv0;
    if ((c.texMode & 4u) != 0u) vUv0 = (c.texMat0 * vec4(eye.xyz, 1.0)).xy;
    else if ((c.texMode & 1u) != 0u) vUv0 = (c.texMat0 * vec4(vUv0, 0.0, 1.0)).xy;
    if ((c.texMode & 8u) != 0u) vUv1 = (c.texMat1 * vec4(eye.xyz, 1.0)).xy;
    else if ((c.texMode & 2u) != 0u) vUv1 = (c.texMat1 * vec4(vUv1, 0.0, 1.0)).xy;
}
)";

const char* const kFragmentShader = R"(
in vec4 vColor;
in vec2 vUv0, vUv1;
out vec4 fragColor;
uniform sampler2D t0, t1;
vec4 stageArg(int a, vec4 diffuse, vec4 current, vec4 tex, vec4 tf) {
    int base = a & 0xf;
    vec4 v = base == 0 ? diffuse : (base == 1 ? current : (base == 2 ? tex : tf));
    if ((a & 0x10) != 0) v = 1.0 - v;
    if ((a & 0x20) != 0) v = vec4(v.a);
    return v;
}
vec4 stageOp(int op, vec4 a1, vec4 a2, vec4 current, vec4 diffuse, vec4 tex, vec4 tf) {
    vec4 r;
    switch (op) {
    case 2: r = a1; break;
    case 3: r = a2; break;
    case 4: r = a1 * a2; break;
    case 5: r = a1 * a2 * 2.0; break;
    case 6: r = a1 * a2 * 4.0; break;
    case 7: r = a1 + a2; break;
    case 8: r = a1 + a2 - 0.5; break;
    case 9: r = (a1 + a2 - 0.5) * 2.0; break;
    case 12: r = a1 * diffuse.a + a2 * (1.0 - diffuse.a); break;
    case 13: r = a1 * tex.a + a2 * (1.0 - tex.a); break;
    case 14: r = a1 * tf.a + a2 * (1.0 - tf.a); break;
    case 16: r = a1 * current.a + a2 * (1.0 - current.a); break;
    case 24: r = vec4(4.0 * dot(a1.rgb - 0.5, a2.rgb - 0.5)); break;
    default: r = current; break;
    }
    return clamp(r, 0.0, 1.0);
}
vec4 runStage(int cop, int ca1, int ca2, int aop, int aa1, int aa2, vec4 diffuse, vec4 current, vec4 tex, vec4 tf) {
    vec4 o = current;
    if (cop > 1) o.rgb = stageOp(cop, stageArg(ca1, diffuse, current, tex, tf), stageArg(ca2, diffuse, current, tex, tf), current, diffuse, tex, tf).rgb;
    if (cop > 1 && aop > 1) o.a = stageOp(aop, stageArg(aa1, diffuse, current, tex, tf), stageArg(aa2, diffuse, current, tex, tf), current, diffuse, tex, tf).a;
    return o;
}
void main() {
    vec4 diffuse = vColor;
    vec4 color = diffuse;
#if STAGE0
    color = runStage(S0_COP, S0_CA1, S0_CA2, S0_AOP, S0_AA1, S0_AA2, diffuse, color, texture(t0, vUv0), c.textureFactor);
#endif
#if STAGE1
    color = runStage(S1_COP, S1_CA1, S1_CA2, S1_AOP, S1_AA1, S1_AA2, diffuse, color, texture(t1, vUv1), c.textureFactor);
#endif
#if ALPHA_TEST
    uint a = uint(round(color.a * 255.0));
    bool pass;
    switch (ALPHA_FUNC) {
    case 0: pass = false; break;
    case 1: pass = a <  c.alphaRef; break;
    case 2: pass = a == c.alphaRef; break;
    case 3: pass = a <= c.alphaRef; break;
    case 4: pass = a >  c.alphaRef; break;
    case 5: pass = a != c.alphaRef; break;
    case 6: pass = a >= c.alphaRef; break;
    default: pass = true; break;
    }
    if (!pass) discard;
#endif
    if ((c.texMode & 0x100u) != 0u) { fragColor = vec4(1.0, 0.0, 0.0, 1.0); return; }   // debug: geometry in red
    if ((c.texMode & 0x200u) != 0u) { fragColor = vec4(vColor.rgb, 1.0); return; }        // debug: the vertex colour only
    if ((c.texMode & 0x400u) != 0u) { fragColor = vec4(texture(t0, vUv0).rgb, 1.0); return; }   // debug: the first texture only
    if ((c.texMode & 0x800u) != 0u) { fragColor = vec4(fract(vUv0), 0.0, 1.0); return; }  // debug: the first coordinate set
    fragColor = color;
}
)";

GLenum Factor(eGDBlend b) {
    static const GLenum table[11] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                     GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE};
    return b < 11 ? table[b] : GL_ONE;
}
GLenum Compare(eGDTestFunc f) {
    static const GLenum table[8] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    return table[f & 7];
}

// One texture stage as the D3D texture-stage states describe it (cTextureStageData::Apply* emit these).
struct StageCfg {
    std::uint32_t texture = 0;
    int colorOp = 1, colorArg1 = 2, colorArg2 = 1, alphaOp = 1, alphaArg1 = 2, alphaArg2 = 1;   // the shim's start-up values
    int magFilter = 1, minFilter = 1, mipFilter = 1, addressU = 1, addressV = 1;
    bool Active() const { return colorOp > 1; }
};

struct ProgramKey {
    bool alphaTest;
    std::uint8_t alphaFunc;
    bool on[2];
    std::uint8_t ops[2][6];   // colour op, args, alpha op, args
    bool operator<(const ProgramKey& o) const { return std::memcmp(this, &o, sizeof *this) < 0; }
};

GLuint Compile(GLenum type, const std::string& source) {
    const GLuint s = glCreateShader(type);
    const char* text = source.c_str();
    glShaderSource(s, 1, &text, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        std::fprintf(stderr, "cGLGDriver shader error: %s\n", log);
    }
    return s;
}

struct Texture {
    GLuint name = 0;
    std::uint32_t format = 0, levels = 1;
    long kb = 0;   // all levels, for the `live` row's gltex_kb
};

// The game's textures alive in GL and their size, on the scenario verb `live` row (gltex, gltex_kb): with the software
// renderer a texture lives in the heap, so these tell GL storage the game still holds from the driver's own growth.
std::atomic<long>& LiveTextures() { static std::atomic<long>& n = platform::LiveCount("gltex"); return n; }
std::atomic<long>& LiveTextureKB() { static std::atomic<long>& n = platform::LiveCount("gltex_kb"); return n; }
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

// The debug switches, read once (a getenv per draw cost more than the draw at ~18,000 draws a frame).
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

// A stream buffer the draws append to: the game hands every draw its vertices (and the shader its state) from client memory,
// as Direct3D 7's DrawPrimitive did. With ARB_buffer_storage it is one persistently mapped ring in four quarters, each guarded
// by a fence placed when the writer leaves it and waited on when it comes round again. Without it (Apple's OpenGL 4.1), each
// append maps only its own range unsynchronized and the buffer is orphaned when it wraps: between two orphanings the appends
// never overlap, so no queued draw reads a range being written. glBufferSubData into a buffer that queued draws still read
// makes some drivers (Apple's) flush and wait on every call; it stays as the fallback when the map fails.
class StreamRing {
public:
    void Create(GLenum target, std::size_t size) {
        target_ = target;
        size_ = size;
        glGenBuffers(1, &name_);
        glBindBuffer(target_, name_);
        if (epoxy_has_gl_extension("GL_ARB_buffer_storage") && !std::getenv("SC4_GDNOSTORAGE")) {
            const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            glBufferStorage(target_, GLsizeiptr(size_), nullptr, flags);
            mapped_ = static_cast<std::uint8_t*>(glMapBufferRange(target_, 0, GLsizeiptr(size_), flags));
            if (!mapped_) {   // immutable storage cannot be orphaned or written by glBufferSubData: start again with a plain buffer
                glDeleteBuffers(1, &name_);
                glGenBuffers(1, &name_);
                glBindBuffer(target_, name_);
            }
        }
        if (!mapped_) glBufferData(target_, GLsizeiptr(size_), nullptr, GL_STREAM_DRAW);
        if (std::getenv("SC4_DEBUG")) std::printf("gl: stream ring %#x: %s\n", unsigned(target_), mapped_ ? "persistent map" : "range maps");
    }
    GLuint Name() const { return name_; }
    // Copies `bytes` to an offset that is a multiple of `align` and returns the offset; the buffer must be bound to its target
    // when the fallback path is in use. Returns SIZE_MAX when the data cannot fit in a quarter of the ring.
    std::size_t Append(const void* data, std::size_t bytes, std::size_t align) {
        const std::size_t quarter = size_ / 4;
        if (bytes > quarter || bytes == 0) return SIZE_MAX;
        std::size_t at = (pos_ + align - 1) / align * align;
        if (at + bytes > size_) {
            if (mapped_) Enter(0, true);
            else glBufferData(target_, GLsizeiptr(size_), nullptr, GL_STREAM_DRAW);
            at = 0;
        } else if (mapped_ && (at + bytes - 1) / quarter != segment_) {
            Enter((at + bytes - 1) / quarter, false);
        }
        if (mapped_) std::memcpy(mapped_ + at, data, bytes);
        else if (!WriteUnsynchronized(at, data, bytes)) glBufferSubData(target_, GLintptr(at), GLsizeiptr(bytes), data);
        pos_ = at + bytes;
        return at;
    }

private:
    bool WriteUnsynchronized(std::size_t at, const void* data, std::size_t bytes) {
        const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT;
        void* range = glMapBufferRange(target_, GLintptr(at), GLsizeiptr(bytes), flags);
        if (!range) return false;
        std::memcpy(range, data, bytes);
        return glUnmapBuffer(target_) == GL_TRUE;   // false: the store was lost, so the caller writes the range again
    }

    // The writer leaves the quarters before `next` (fencing the one it was in) and waits for `next` to be free.
    void Enter(std::size_t next, bool wrapped) {
        if (fences_[segment_]) glDeleteSync(fences_[segment_]);
        fences_[segment_] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        for (std::size_t s = wrapped ? 0 : segment_ + 1; s <= next; ++s) {
            if (s == segment_ || !fences_[s]) continue;
            glClientWaitSync(fences_[s], GL_SYNC_FLUSH_COMMANDS_BIT, ~GLuint64(0));
            glDeleteSync(fences_[s]);
            fences_[s] = nullptr;
        }
        segment_ = next;
    }

    GLenum target_ = GL_ARRAY_BUFFER;
    GLuint name_ = 0;
    std::size_t size_ = 0, pos_ = 0, segment_ = 0;
    std::uint8_t* mapped_ = nullptr;
    GLsync fences_[4] = {};
};

}  // namespace

struct cGLGDriver::Impl {
    std::uint32_t width = 0, height = 0;             // the game's (logical) resolution
    std::uint32_t pixelWidth = 0, pixelHeight = 0;   // the frame target
    // logical -> frame target pixels (x edges by the width ratio, y by the height ratio; rounded so adjacent rectangles meet)
    int PX(std::uint32_t x) const { return int(std::lround(double(x) * pixelWidth / width)); }
    int PY(std::uint32_t y) const { return int(std::lround(double(y) * pixelHeight / height)); }
    GLuint frameFbo = 0, frameColor = 0, frameDepth = 0;
    GLuint plainFbo = 0, sampled[2] = {};   // BeginFourSamples .. EndFourSamples: the frame's own, and what frameFbo then has: colour, depth
    GLuint vao = 0;
    StreamRing vertexRing, indexRing, stateRing;
    GLint stateAlign = 256;   // GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT
    GLuint whiteTexture = 0;

    // What the draws last set, so a draw only sends the state that changed. Anything else that touches GL state (textures,
    // targets, clears, the backing store, presentation) calls Dirty() and the next draw sets everything again.
    struct Shadow {
        bool valid = false;
        GLuint program = 0, framebuffer = 0;
        bool blend = false, depthTest = false, depthWrite = false, cull = false, scissor = false;
        GLenum blendSrc = 0, blendDst = 0, depthFunc = 0;
        int scissorRect[4] = {};
        eGDVertexFormat format = 0;
        int stride = 0;
        GLuint texture[2] = {}, sampler[2] = {};
        std::size_t stateOffset = SIZE_MAX;
        dx7::MetalRenderState state{};
    } shadow;
    void Dirty() { shadow.valid = false; }
    bool contextGone = false;   // DetachContext: no GL calls from here on
    struct ProgramInfo { GLint viewportUniform = -1; float viewport[4] = {}; bool viewportSet = false; };
    std::map<GLuint, ProgramInfo> programInfo;
    ProgramKey lastKey{};
    GLuint lastProgram = 0;
    ProgramInfo* lastInfo = nullptr;
    std::vector<std::uint16_t> scratchIndices;   // generated / rebased indices, reused draw to draw
    std::vector<std::uint32_t> scratchWide;

    float colorMulRgba[4] = {1, 1, 1, 1};
    dx7::StateRecorder recorder;   // transforms, texture factor, colour multiplier, texture matrices / coordinate sources

    // viewport / scissor in the game's GL-style coordinates (origin bottom-left)
    std::uint32_t vx = 0, vy = 0, vw = 0, vh = 0;
    bool scissor = false;

    eGDMatrixTarget matrixTarget = 0;

    // interleaved arrays
    eGDVertexFormat format = 0;
    int stride = 0;
    const std::uint8_t* base = nullptr;
    int error = 0;

    std::map<ProgramKey, GLuint> programs;
    std::unordered_map<std::uint64_t, GLuint> samplers;
    std::uint32_t draws = 0;

    // ---- textures and stages ----
    struct Backend final : ITextureBackend {
        Impl* m;
        explicit Backend(Impl* impl) : m(impl) {}
        bool CreateSurface(std::uint32_t texId, std::uint32_t format, std::uint32_t w, std::uint32_t h, std::uint32_t mips) override {
            if (m->contextGone) return false;
            GLenum internal = GL_RGBA8;
            if (format == kFmtDXT1) internal = GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
            else if (format == kFmtDXT3) internal = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
            else if (format == kFmtDXT5) internal = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
            std::uint32_t maxLevels = 1;
            for (std::uint32_t d = std::max(w, h); d > 1; d >>= 1) ++maxLevels;
            const std::uint32_t levels = std::max<std::uint32_t>(1, std::min(mips, maxLevels));
            DestroySurface(texId);
            Texture t;
            t.format = format;
            t.levels = levels;
            m->Dirty();
            glGenTextures(1, &t.name);
            glBindTexture(GL_TEXTURE_2D, t.name);
            glTexStorage2D(GL_TEXTURE_2D, GLsizei(levels), internal, GLsizei(w), GLsizei(h));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, GLint(levels - 1));
            if (glGetError() != GL_NO_ERROR) { glDeleteTextures(1, &t.name); return false; }
            t.kb = TextureKB(format, w, h, levels);
            ++LiveTextures();
            LiveTextureKB() += t.kb;
            OCB_LIVE_TRACK("gltex", reinterpret_cast<const void*>(std::uintptr_t(texId) + 1));   // SC4_LIVESITES=gltex
            m->textures[texId] = t;
            return true;
        }
        void DestroySurface(std::uint32_t texId) override {
            auto it = m->textures.find(texId);
            if (it == m->textures.end()) return;
            m->Dirty();
            if (!m->contextGone) glDeleteTextures(1, &it->second.name);
            --LiveTextures();
            LiveTextureKB() -= it->second.kb;
            OCB_LIVE_UNTRACK("gltex", reinterpret_cast<const void*>(std::uintptr_t(texId) + 1));
            m->textures.erase(it);
        }
        bool UploadLevel(std::uint32_t texId, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h, const std::uint8_t* data, bool compressed) override {
            auto it = m->textures.find(texId);
            if (m->contextGone || it == m->textures.end() || level >= it->second.levels) return false;
            m->Dirty();
            glBindTexture(GL_TEXTURE_2D, it->second.name);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            if (compressed) {
                const std::uint32_t f = it->second.format;
                const GLenum internal = f == kFmtDXT1 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                                        : f == kFmtDXT3 ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
                const GLsizei bytes = GLsizei(((w + 3) / 4) * ((h + 3) / 4) * (f == kFmtDXT1 ? 8 : 16));
                glCompressedTexSubImage2D(GL_TEXTURE_2D, GLint(level), GLint(x), GLint(y), GLsizei(w), GLsizei(h), internal, bytes, data);
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, GLint(level), GLint(x), GLint(y), GLsizei(w), GLsizei(h), GL_BGRA, GL_UNSIGNED_BYTE, data);
            }
            return true;
        }
    } backend{this};
    cTextureTable table{&backend};
    cTextureQueue texQueue{table};   // the table's mutations: at once on the main thread, queued from the simulation thread
    std::unique_ptr<cVideoModeList> modeList;

    // ---- backing store: persistent colour + depth copies of the frame (IBackingStore: top-left origin) ----
    struct Store final : IBackingStore {
        Impl* m;
        GLuint fbo = 0, color = 0, depth = 0;
        struct Second { GLuint fbo = 0, color = 0, depth = 0; } seconds[kSeconds];   // all are of one size
        std::uint32_t w = 0, h = 0;
        explicit Store(Impl* impl) : m(impl) {}
        bool Create(std::uint32_t width, std::uint32_t height) override {
            if (width == 0 || height == 0) return false;
            Destroy();
            w = std::uint32_t(m->PX(width));   // the store holds pixels; its rectangles arrive logical
            h = std::uint32_t(m->PY(height));
            m->MakeTarget(w, h, fbo, color, depth);
            return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        bool CanMakeSecond() const override { return Exists() && !m->contextGone; }
        bool MakeSecond(int number, bool copies) override {
            if (!CanMakeSecond()) return false;
            Second& second = seconds[number];
            if (!second.fbo) {
                m->MakeTarget(w, h, second.fbo, second.color, second.depth);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {}   // no texture made after this is taken for the one that failed
                    return DropSecond(number), false;
                }
                glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
            }
            if (!copies) return true;
            m->Dirty();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, second.fbo);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(0, 0, GLint(w), GLint(h), 0, 0, GLint(w), GLint(h), GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
            return true;
        }
        void ExchangeSecond(int number) override {
            std::swap(fbo, seconds[number].fbo);
            std::swap(color, seconds[number].color);
            std::swap(depth, seconds[number].depth);
        }
        void DropSecond(int number) override {
            Second& second = seconds[number];
            if (second.fbo && !m->contextGone) {
                m->Dirty();
                glDeleteFramebuffers(1, &second.fbo);
                glDeleteTextures(1, &second.color);
                glDeleteTextures(1, &second.depth);
                glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
            }
            second = {};
        }
        void Destroy() override {
            for (int i = 0; i < kSeconds; ++i) DropSecond(i);
            m->Dirty();
            if (m->contextGone) {
                fbo = color = depth = 0;
                w = h = 0;
                return;
            }
            if (fbo) glDeleteFramebuffers(1, &fbo);
            if (color) glDeleteTextures(1, &color);
            if (depth) glDeleteTextures(1, &depth);
            fbo = color = depth = 0;
            w = h = 0;
            glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
        }
        bool Exists() const override { return fbo != 0; }
        void Copy(bool toStore, int sx, int sy, int cw, int ch, int dx, int dy) {
            if (!Exists() || cw <= 0 || ch <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0) return;
            // logical rectangles -> pixels
            const int x0 = m->PX(std::uint32_t(sx)), y0 = m->PY(std::uint32_t(sy));
            const int x1 = m->PX(std::uint32_t(dx)), y1 = m->PY(std::uint32_t(dy));
            cw = m->PX(std::uint32_t(sx + cw)) - x0;
            ch = m->PY(std::uint32_t(sy + ch)) - y0;
            sx = x0; sy = y0; dx = x1; dy = y1;
            const int srcH = int(toStore ? m->pixelHeight : h), dstH = int(toStore ? h : m->pixelHeight);
            const int srcW = int(toStore ? m->pixelWidth : w), dstW = int(toStore ? w : m->pixelWidth);
            cw = std::min(cw, std::min(srcW - sx, dstW - dx));
            ch = std::min(ch, std::min(srcH - sy, dstH - dy));
            static const bool debug = std::getenv("SC4_BSDEBUG") != nullptr;   // the backing store copies
            if (debug) std::fprintf(stderr, "bs: %s src %d,%d dst %d,%d size %dx%d store %ux%u frame %ux%u fbo %u/%u\n", toStore ? "save" : "restore", sx, sy, dx, dy, cw, ch, w, h, m->pixelWidth, m->pixelHeight, unsigned(m->frameFbo), unsigned(fbo));
            if (cw <= 0 || ch <= 0) return;
            // top-left rectangles -> GL's bottom-left rows
            const int gsy = srcH - sy - ch, gdy = dstH - dy - ch;
            m->Dirty();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, toStore ? m->frameFbo : fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, toStore ? fbo : m->frameFbo);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(sx, gsy, sx + cw, gsy + ch, dx, gdy, dx + cw, gdy + ch, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
        }
        bool MovesByFramePixels() const override { return true; }
        void RestoreMovedByFramePixels(int moveX, int moveY) override {
            if (!Exists()) return;
            const int cw = std::min(int(w), int(m->pixelWidth)) - std::abs(moveX);
            const int ch = std::min(int(h), int(m->pixelHeight)) - std::abs(moveY);
            if (cw <= 0 || ch <= 0) return;
            const int sx = std::max(0, -moveX), sy = std::max(0, -moveY), dx = std::max(0, moveX), dy = std::max(0, moveY);
            const int gsy = int(h) - sy - ch, gdy = int(m->pixelHeight) - dy - ch;   // top-left rows -> GL's bottom-left rows
            m->Dirty();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m->frameFbo);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(sx, gsy, sx + cw, gsy + ch, dx, gdy, dx + cw, gdy + ch, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
        }
        void SaveFromFrame(int sx, int sy, int cw, int ch, int dx, int dy) override { Copy(true, sx, sy, cw, ch, dx, dy); }
        void RestoreToFrame(int sx, int sy, int cw, int ch, int dx, int dy) override { Copy(false, sx, sy, cw, ch, dx, dy); }
    } store{this};
    // ---- the built-in visual effects' pass (ViewEffects.h): a copy of the view as its source, drawn back into the frame's colour
    // only (no depth attachment), so the pass samples the frame's depth texture and writes nothing it reads ----
    struct Effects final : IViewEffects {
        Impl* m;
        GLuint program = 0, vao = 0, source = 0, sourceFbo = 0, outFbo = 0, sampler = 0;
        GLint params[4] = {-1, -1, -1, -1};
        // bloom: the bright pass and the blur (bloom.glsl), two quarter-size half-float targets, a linear sampler
        GLuint brightProgram = 0, blurProgram = 0, bloom[2] = {}, bloomFbo[2] = {}, linear = 0;
        GLint brightParams[2] = {-1, -1}, blurParams[2] = {-1, -1};
        std::uint32_t w = 0, h = 0;
        GLuint target = 0;   // the frame colour texture outFbo writes to
        bool failed = false;
        explicit Effects(Impl* impl) : m(impl) {}
        bool Ready() {
            if (failed) return false;
            if (!program) {
                static const char* const kVertex = "#version 330 core\nvoid main() {\n"
                    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
                    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n}\n";
                static const char* const kBody =
#include "view_effects_glsl.inc"
                    ;
                static const char* const kBloom =
#include "bloom_glsl.inc"
                    ;
                const auto link = [&](const std::string& fragment) -> GLuint {
                    const GLuint vs = Compile(GL_VERTEX_SHADER, kVertex), fs = Compile(GL_FRAGMENT_SHADER, fragment);
                    const GLuint p = glCreateProgram();
                    glAttachShader(p, vs);
                    glAttachShader(p, fs);
                    glLinkProgram(p);
                    glDeleteShader(vs);
                    glDeleteShader(fs);
                    GLint ok = 0;
                    glGetProgramiv(p, GL_LINK_STATUS, &ok);
                    if (!ok) {
                        char log[2048];
                        glGetProgramInfoLog(p, sizeof log, nullptr, log);
                        std::fprintf(stderr, "cGLGDriver effects program error: %s\n", log);
                        glDeleteProgram(p);
                        return 0;
                    }
                    return p;
                };
                program = link(std::string("#version 330 core\nuniform sampler2D uScene;\nuniform sampler2D uDepth;\nuniform sampler2D uBloom;\n"
                                           "uniform vec4 P0, P1, P2, P3;\nout vec4 fragColor;\n#define ROWS_UP 1.0\n") + kBody);
                const std::string bloomHeader = "#version 330 core\nuniform sampler2D uSource;\nuniform vec4 B0, B1;\nout vec4 fragColor;\n";
                brightProgram = link(bloomHeader + "#define BLOOM_BRIGHT 1\n" + kBloom);
                blurProgram = link(bloomHeader + "#define BLOOM_BLUR 1\n" + kBloom);
                if (!program || !brightProgram || !blurProgram) {
                    failed = true;
                    return false;
                }
                glUseProgram(program);
                glUniform1i(glGetUniformLocation(program, "uScene"), 0);
                glUniform1i(glGetUniformLocation(program, "uDepth"), 1);
                glUniform1i(glGetUniformLocation(program, "uBloom"), 2);
                static const char* const kNames[4] = {"P0", "P1", "P2", "P3"};
                for (int i = 0; i < 4; ++i) params[i] = glGetUniformLocation(program, kNames[i]);
                for (GLuint p : {brightProgram, blurProgram}) {
                    glUseProgram(p);
                    glUniform1i(glGetUniformLocation(p, "uSource"), 0);
                }
                brightParams[0] = glGetUniformLocation(brightProgram, "B0");
                brightParams[1] = glGetUniformLocation(brightProgram, "B1");
                blurParams[0] = glGetUniformLocation(blurProgram, "B0");
                blurParams[1] = glGetUniformLocation(blurProgram, "B1");
                glGenSamplers(1, &linear);
                glSamplerParameteri(linear, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glSamplerParameteri(linear, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glSamplerParameteri(linear, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glSamplerParameteri(linear, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glGenVertexArrays(1, &vao);
                glGenSamplers(1, &sampler);
                glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            if (w != m->pixelWidth || h != m->pixelHeight || target != m->frameColor) {
                if (source) glDeleteTextures(1, &source);
                if (sourceFbo) glDeleteFramebuffers(1, &sourceFbo);
                if (outFbo) glDeleteFramebuffers(1, &outFbo);
                w = m->pixelWidth;
                h = m->pixelHeight;
                target = m->frameColor;
                glGenTextures(1, &source);
                glBindTexture(GL_TEXTURE_2D, source);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(w), GLsizei(h));
                glGenFramebuffers(1, &sourceFbo);
                glBindFramebuffer(GL_FRAMEBUFFER, sourceFbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
                glGenFramebuffers(1, &outFbo);
                glBindFramebuffer(GL_FRAMEBUFFER, outFbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) failed = true;
                for (int i = 0; i < 2; ++i) {
                    if (bloom[i]) glDeleteTextures(1, &bloom[i]);
                    if (bloomFbo[i]) glDeleteFramebuffers(1, &bloomFbo[i]);
                    glGenTextures(1, &bloom[i]);
                    glBindTexture(GL_TEXTURE_2D, bloom[i]);
                    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, GLsizei(BloomSize(w)), GLsizei(BloomSize(h)));
                    glGenFramebuffers(1, &bloomFbo[i]);
                    glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo[i]);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloom[i], 0);
                    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) failed = true;
                }
                glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
            }
            return !failed;
        }
        void ApplyToView(int x, int y, int width, int height, const float* projection) override {
            if (m->contextGone || width <= 0 || height <= 0) return;
            m->Dirty();
            if (!Ready()) return;
            int x0 = std::clamp(m->PX(std::uint32_t(std::max(0, x))), 0, int(w)), y0 = std::clamp(m->PY(std::uint32_t(std::max(0, y))), 0, int(h));
            int x1 = std::clamp(m->PX(std::uint32_t(std::max(0, x + width))), x0, int(w)), y1 = std::clamp(m->PY(std::uint32_t(std::max(0, y + height))), y0, int(h));
            if (x1 <= x0 || y1 <= y0) return;
            glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m->frameFbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sourceFbo);
            glBlitFramebuffer(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glBindVertexArray(vao);
            const ViewEffectSettings settings = CurrentViewEffectSettings();
            if (settings.bloom) {   // the frame's bright parts, a quarter of its size, blurred across and down
                const std::uint32_t bw = BloomSize(w), bh = BloomSize(h);
                glViewport(0, 0, GLsizei(bw), GLsizei(bh));
                glActiveTexture(GL_TEXTURE0);
                const auto pass = [&](GLuint prog, const GLint* where, GLuint from, GLuint to, std::uint32_t fw, std::uint32_t fh, float dx, float dy) {
                    glBindFramebuffer(GL_FRAMEBUFFER, to);
                    glUseProgram(prog);
                    const BloomParams b = MakeBloomParams(fw, fh, bw, bh, dx, dy);
                    glUniform4fv(where[0], 1, b.b0);
                    glUniform4fv(where[1], 1, b.b1);
                    glBindTexture(GL_TEXTURE_2D, from);
                    glBindSampler(0, linear);
                    glDrawArrays(GL_TRIANGLES, 0, 3);
                };
                pass(brightProgram, brightParams, source, bloomFbo[0], w, h, 0, 0);
                pass(blurProgram, blurParams, bloom[0], bloomFbo[1], bw, bh, 1, 0);
                pass(blurProgram, blurParams, bloom[1], bloomFbo[0], bw, bh, 0, 1);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, outFbo);
            glViewport(0, 0, GLsizei(w), GLsizei(h));
            glEnable(GL_SCISSOR_TEST);
            glScissor(x0, y0, x1 - x0, y1 - y0);
            glUseProgram(program);
            const ViewEffectParams p = MakeViewEffectParams(settings, w, h, projection, float(w) / float(m->width));
            glUniform4fv(params[0], 1, p.p0);
            glUniform4fv(params[1], 1, p.p1);
            glUniform4fv(params[2], 1, p.p2);
            glUniform4fv(params[3], 1, p.p3);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, source);
            glBindSampler(0, sampler);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, m->frameDepth);
            glBindSampler(1, sampler);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, bloom[0]);
            glBindSampler(2, linear);
            glActiveTexture(GL_TEXTURE0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindSampler(2, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, m->frameFbo);
            m->Dirty();   // the next draw sets everything again (programs, textures, samplers, the vertex array)
            ++m->draws;
        }
    } effects{this};
    sGDMode currentMode{};
    std::unordered_map<std::uint32_t, Texture> textures;
    nSGLDX7::cTextureStageData records[2];
    std::uint64_t freedSeen[2] = {};   // by stage, at its last SetTexture: the textures deleted so far
    StageCfg cfg[2];
    bool anyStageDirty = false, bindMode = false;
    std::uint32_t stageCount = 2;

    // Applies a stage record's D3D texture-stage states to the stage configuration.
    struct StageHost final : nSGLDX7::ITextureStageHost {
        Impl* m;
        explicit StageHost(Impl* impl) : m(impl) {}
        bool IsTextureUsable(std::uint32_t id) override { return m->texQueue.HasTexture(id); }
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

    // A colour (RGBA8) + depth (32-bit float) target; leaves its framebuffer bound.
    void MakeTarget(std::uint32_t w, std::uint32_t h, GLuint& fbo, GLuint& color, GLuint& depth) {
        Dirty();
        glGenTextures(1, &color);
        glBindTexture(GL_TEXTURE_2D, color);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(w), GLsizei(h));
        glGenTextures(1, &depth);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, GLsizei(w), GLsizei(h));
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    }
    void MakeFrame() {
        if (frameFbo) {
            glDeleteFramebuffers(1, &frameFbo);
            glDeleteTextures(1, &frameColor);
            glDeleteTextures(1, &frameDepth);
        }
        MakeTarget(pixelWidth, pixelHeight, frameFbo, frameColor, frameDepth);
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearColor(0, 0, 0, 0);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    GLuint Program(const ProgramKey& k) {
        auto it = programs.find(k);
        if (it != programs.end()) return it->second;
        std::string defines = "#version 330 core\n";
        char line[96];
        std::snprintf(line, sizeof line, "#define ALPHA_TEST %d\n#define ALPHA_FUNC %d\n", int(k.alphaTest), int(k.alphaFunc));
        defines += line;
        static const char* const kNames[6] = {"COP", "CA1", "CA2", "AOP", "AA1", "AA2"};
        for (int st = 0; st < 2; ++st) {
            std::snprintf(line, sizeof line, "#define STAGE%d %d\n", st, int(k.on[st]));
            defines += line;
            for (int i = 0; i < 6; ++i) {
                std::snprintf(line, sizeof line, "#define S%d_%s %d\n", st, kNames[i], int(k.ops[st][i]));
                defines += line;
            }
        }
        const GLuint vs = Compile(GL_VERTEX_SHADER, defines + kStateBlock + kVertexShader);
        const GLuint fs = Compile(GL_FRAGMENT_SHADER, defines + kStateBlock + kFragmentShader);
        const GLuint p = glCreateProgram();
        glAttachShader(p, vs);
        glAttachShader(p, fs);
        glLinkProgram(p);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048];
            glGetProgramInfoLog(p, sizeof log, nullptr, log);
            std::fprintf(stderr, "cGLGDriver program error: %s\n", log);
        }
        glUniformBlockBinding(p, glGetUniformBlockIndex(p, "RenderState"), 0);
        glUseProgram(p);
        glUniform1i(glGetUniformLocation(p, "t0"), 0);
        glUniform1i(glGetUniformLocation(p, "t1"), 1);
        programInfo[p].viewportUniform = glGetUniformLocation(p, "uViewport");
        programs[k] = p;
        Dirty();   // glUseProgram above
        return p;
    }
    GLuint Sampler(const StageCfg& c) {
        const std::uint64_t key = std::uint64_t(c.magFilter) | std::uint64_t(c.minFilter) << 4 | std::uint64_t(c.mipFilter) << 8 |
                                  std::uint64_t(c.addressU) << 12 | std::uint64_t(c.addressV) << 16;
        auto it = samplers.find(key);
        if (it != samplers.end()) return it->second;
        GLuint s = 0;
        glGenSamplers(1, &s);
        const bool linMin = c.minFilter == 2;
        GLenum minFilter = linMin ? GL_LINEAR : GL_NEAREST;
        if (c.mipFilter == 3) minFilter = linMin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
        else if (c.mipFilter == 2) minFilter = linMin ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
        glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, c.magFilter == 2 ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, GLint(minFilter));
        glSamplerParameteri(s, GL_TEXTURE_WRAP_S, c.addressU == 3 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
        glSamplerParameteri(s, GL_TEXTURE_WRAP_T, c.addressV == 3 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
        samplers[key] = s;
        return s;
    }
    GLuint DefaultSampler() {
        static const StageCfg defaults;
        if (!defaultSampler) defaultSampler = Sampler(defaults);
        return defaultSampler;
    }
    GLuint defaultSampler = 0;

    // The frame target, program, blend, depth, cull, viewport and scissor a draw needs, sending only what differs from the shadow.
    void SyncState(const StateMirror& m, GLuint program) {
        Shadow& h = shadow;
        if (!h.valid) {
            // the state nothing else changes: set once per invalidation
            glBindVertexArray(vao);
            glBindBuffer(GL_ARRAY_BUFFER, vertexRing.Name());
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexRing.Name());
            glBindBuffer(GL_UNIFORM_BUFFER, stateRing.Name());
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glCullFace(GL_BACK);
            glFrontFace(GL_CCW);   // Enable(CullFace) = D3DCULL_CW -> GL FrontFace(CCW) + cull back
            // The GL viewport is always the whole frame: the game's viewport is an exact (fractional) transform in the vertex
            // shader (ViewportTransform), so every draw shares one logical -> pixel mapping. Rounding each viewport's origin
            // to whole pixels shifted draws with different viewports by up to half a pixel, and at a fractional UI scale
            // adjacent region-map tiles left one-pixel black columns between them.
            glViewport(0, 0, GLsizei(pixelWidth), GLsizei(pixelHeight));
            glActiveTexture(GL_TEXTURE0);
            h = Shadow{};
            h.framebuffer = ~0u;
            h.program = ~0u;
            h.blendSrc = h.blendDst = h.depthFunc = ~0u;
            h.texture[0] = h.texture[1] = h.sampler[0] = h.sampler[1] = ~0u;
            h.format = ~0u;
            h.stride = -1;
            const auto set = [](GLenum cap, bool on) { if (on) glEnable(cap); else glDisable(cap); };
            set(GL_BLEND, h.blend);
            set(GL_DEPTH_TEST, h.depthTest);
            glDepthMask(h.depthWrite ? GL_TRUE : GL_FALSE);
            set(GL_CULL_FACE, h.cull);
            set(GL_SCISSOR_TEST, h.scissor);
            h.valid = true;
        }
        if (h.framebuffer != frameFbo) { glBindFramebuffer(GL_FRAMEBUFFER, frameFbo); h.framebuffer = frameFbo; }
        if (h.program != program) { glUseProgram(program); h.program = program; }
        if (m.blend != h.blend) { if (m.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND); h.blend = m.blend; }
        if (m.blend) {
            const GLenum src = Factor(m.blendSrc), dst = Factor(m.blendDst);
            if (src != h.blendSrc || dst != h.blendDst) { glBlendFunc(src, dst); h.blendSrc = src; h.blendDst = dst; }
        }
        // depth is only written while the depth test is on; GL skips depth writes too with the test off, so keep it on with ALWAYS
        bool test = m.depthTest, write = m.depthWrite;
        if (Debug().noDepth) test = write = false;
        if (!test) write = false;
        if (test != h.depthTest) { if (test) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); h.depthTest = test; }
        if (test) {
            const GLenum func = Compare(m.depthFunc);
            if (func != h.depthFunc) { glDepthFunc(func); h.depthFunc = func; }
        }
        if (write != h.depthWrite) { glDepthMask(write ? GL_TRUE : GL_FALSE); h.depthWrite = write; }
        const bool cull = m.cull && !Debug().noCull;
        if (cull != h.cull) { if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE); h.cull = cull; }
        if (scissor != h.scissor) { if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST); h.scissor = scissor; }
        if (scissor) {
            const int x0 = PX(vx), y0 = PY(vy), x1 = PX(vx + vw), y1 = PY(vy + vh);
            const int rect[4] = {x0, y0, x1 - x0, y1 - y0};
            if (std::memcmp(rect, h.scissorRect, sizeof rect) != 0) {
                glScissor(rect[0], rect[1], rect[2], rect[3]);
                std::memcpy(h.scissorRect, rect, sizeof rect);
            }
        }
    }
    // NDC of the game's viewport (vx, vy bottom-left, vw x vh logical) -> NDC of the whole frame: scale x, y and offset x, y.
    void ViewportTransform(float out[4]) const {
        out[0] = float(vw) / float(width);
        out[1] = float(vh) / float(height);
        out[2] = float(2.0 * vx + vw) / float(width) - 1.0f;
        out[3] = float(2.0 * vy + vh) / float(height) - 1.0f;
    }
};

// ---------------------------------------------------------------------------------------------------------------------

cGLGDriver::cGLGDriver() : impl_(new Impl) { impl_->currentMode.id = -1; }
cGLGDriver::~cGLGDriver() = default;   // GL objects go with the context

std::uint32_t cGLGDriver::PixelWidth() const { GL_ON_MAIN(); return impl_->pixelWidth; }
std::uint32_t cGLGDriver::PixelHeight() const { GL_ON_MAIN(); return impl_->pixelHeight; }

std::unique_ptr<cGLGDriver> cGLGDriver::Create(std::uint32_t width, std::uint32_t height, std::uint32_t pixelWidth,
                                               std::uint32_t pixelHeight, IModeSource* modes) { GL_ON_MAIN();
    if (epoxy_gl_version() < 33) {
        std::fprintf(stderr, "cGLGDriver: OpenGL 3.3 is required (the context offers %d.%d)\n", epoxy_gl_version() / 10, epoxy_gl_version() % 10);
        return nullptr;
    }
    if (!epoxy_has_gl_extension("GL_EXT_texture_compression_s3tc"))
        std::fprintf(stderr, "cGLGDriver: warning: no S3TC texture compression; compressed textures will not show\n");
    std::unique_ptr<cGLGDriver> d(new cGLGDriver);
    Impl& m = *d->impl_;
    m.width = width;
    m.height = height;
    m.pixelWidth = pixelWidth ? pixelWidth : width;
    m.pixelHeight = pixelHeight ? pixelHeight : height;
    m.vw = width;
    m.vh = height;
    m.MakeFrame();
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::fprintf(stderr, "cGLGDriver: the frame target is incomplete\n");
        return nullptr;
    }
    glGenVertexArrays(1, &m.vao);
    glBindVertexArray(m.vao);
    m.vertexRing.Create(GL_ARRAY_BUFFER, 64u << 20);
    m.indexRing.Create(GL_ELEMENT_ARRAY_BUFFER, 16u << 20);   // bound to the VAO, which stays bound
    m.stateRing.Create(GL_UNIFORM_BUFFER, 16u << 20);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &m.stateAlign);
    if (m.stateAlign < 1) m.stateAlign = 256;
    glGenTextures(1, &m.whiteTexture);
    glBindTexture(GL_TEXTURE_2D, m.whiteTexture);
    const std::uint32_t white = 0xffffffff;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_BGRA, GL_UNSIGNED_BYTE, &white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    platform::AssertCityOwner("cGLGDriver::Create");
    m.table.Init();
    // The mode the window already is: this is always the "hardware driver" (the application reads byte 0 of +0x30 as
    // "accelerated" and would otherwise fall back to the software one); +0x2e, the 2-D blit capability, stays 0.
    m.currentMode = sGDMode{};
    m.currentMode.id = 0;
    m.currentMode.width = width;
    m.currentMode.height = height;
    m.currentMode.bitsPerPixel = 32;
    m.currentMode.flags[0] = 1u << 16;   // byte 2 = 1 for every entry; byte 0 (full screen) = 0: windowed
    m.currentMode.reserved30 = SoftwareRendering() ? 0 : 1;   // +0x30: 0 = a software driver (the Graphic Options' Software)
    // +0x29: texture combine supported. The GOG Windows build's OpenGL driver sets it from GL_EXT_texture_env_combine
    // (0x0087e500), present on every card this build runs on; this driver's stages take combiner records (SetCombiner).
    // The draw context copies it (SC4DrawContext::Init) and the terrain selection tints its textures only with it.
    reinterpret_cast<std::uint8_t*>(&m.currentMode)[0x29] = 1;
    if (modes) m.modeList = std::make_unique<cVideoModeList>(modes);
    return d;
}

IBackingStore* cGLGDriver::BackingStore() { GL_ON_MAIN(); return &impl_->store; }
IViewEffects* cGLGDriver::ViewEffects() { GL_ON_MAIN(); return &impl_->effects; }

std::uint32_t cGLGDriver::DrawCalls() const { GL_ON_MAIN(); return impl_->draws; }
void cGLGDriver::DetachContext() { GL_ON_MAIN(); impl_->contextGone = true; }
std::uint32_t cGLGDriver::PipelineCount() const { GL_ON_MAIN(); return static_cast<std::uint32_t>(impl_->programs.size()); }

// ---- state ----
void cGLGDriver::ColorMask(bool enable) { GL_ON_MAIN(); cGDriverBase::ColorMask(enable); }   // the shipped driver only flushes here
void cGLGDriver::DepthFunc(eGDTestFunc f) { GL_ON_MAIN(); cGDriverBase::DepthFunc(f); }
void cGLGDriver::DepthMask(bool e) { GL_ON_MAIN(); cGDriverBase::DepthMask(e); }
void cGLGDriver::BlendFunc(eGDBlend s, eGDBlend d) { GL_ON_MAIN(); cGDriverBase::BlendFunc(s, d); }
void cGLGDriver::AlphaFunc(eGDTestFunc f, float ref) { GL_ON_MAIN(); cGDriverBase::AlphaFunc(f, ref); }
void cGLGDriver::Enable(eGDDriverState s) { GL_ON_MAIN();
    cGDriverBase::Enable(s);
    if (s == state::Texturing) MarkStage(true);
}
void cGLGDriver::Disable(eGDDriverState s) { GL_ON_MAIN();
    cGDriverBase::Disable(s);
    if (s == state::Texturing) MarkStage(false);
}

// ---- textures (nSGLDX7::cGDriver slots; the stage records are the shipped cTextureStageData) ----
void cGLGDriver::MarkStage(bool enabled) { GL_ON_MAIN();
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    r.textureEnabled = enabled ? 1 : 0;
    r.dirty = 1;
    m.anyStageDirty = true;
}

void cGLGDriver::TexStageCoord(eGDTexCoordSource source) { GL_ON_MAIN();
    // SGLDX7Driver: the table index is ((source & 8) << 28) | (source >> 4): 0 = the vertex's own coordinate set, 1 = camera-space position
    const std::uint32_t index = ((source & 8) << 28) | (source >> 4);
    if (impl_->stageCount > mirror_.currentStage && mirror_.currentStage < 2) impl_->recorder.SetStageCameraSpaceCoords(mirror_.currentStage, index == 1);
}

void cGLGDriver::TexStageMatrix(const float* m, std::uint32_t, std::uint32_t, eGDTexMatFlags) { GL_ON_MAIN();
    const std::uint32_t stage = mirror_.currentStage;
    if (stage >= 2) return;
    impl_->recorder.SetStageTransform(stage, m);
}

void cGLGDriver::ColorMultiplier(float r, float g, float b) { GL_ON_MAIN(); impl_->colorMulRgba[0] = r; impl_->colorMulRgba[1] = g; impl_->colorMulRgba[2] = b; impl_->recorder.SetColorMultiplier(impl_->colorMulRgba); }
void cGLGDriver::AlphaMultiplier(float a) { GL_ON_MAIN(); impl_->colorMulRgba[3] = a; impl_->recorder.SetColorMultiplier(impl_->colorMulRgba); }

void cGLGDriver::TexStage(std::uint32_t stage) { GL_ON_MAIN();
    if (stage < impl_->stageCount) cGDriverBase::TexStage(stage);
    else impl_->error = 2;
}

// The texture table's entry points: off the main thread (the simulation thread's tick) the handle is taken at once and the GL
// work queued for the main thread (RunUploads, each time it takes the city lock: before, and what is left after).
// On the main thread they run at once,
// and only while it owns the city: thread-check builds abort otherwise, in each cTextureQueue call that changes the table
// (GenTextures, DeleteTextures, CreateTexture, LoadTextureLevel, TexParameter) and here for Create (the table's Init). RunUploads
// needs no city: the queue holds copies.
namespace {
bool QueueTextureWork() { return !platform::OnMainThread(); }
}  // namespace
void cGLGDriver::GenTextures(int count, std::uint32_t* ids) {
    for (int i = 0; i < count; ++i) ids[i] = impl_->texQueue.NewTexture();
}
void cGLGDriver::DeleteTextures(int count, const std::uint32_t* ids) {
    const bool queue = QueueTextureWork();
    for (int i = 0; i < count; ++i)
        if (ids[i] != 0) impl_->texQueue.FreeTexture(ids[i], queue);
}
bool cGLGDriver::IsTexture(std::uint32_t id) { return impl_->texQueue.IsValid(id); }
void cGLGDriver::RunUploads() { GL_ON_MAIN();
    if (impl_->texQueue.Run()) impl_->error = 3;
}

void cGLGDriver::BindTexture(eGDTextureTarget target, std::uint32_t id) { GL_ON_MAIN();
    Impl& m = *impl_;
    if (target != 0) {
        m.error = 1;
        return;
    }
    m.bindMode = true;
    TextureParams p;
    m.texQueue.Params(id, p);
    auto& r = m.records[mirror_.currentStage & 1];
    m.anyStageDirty = true;
    r.dirty = 1;
    r.appliedEnvMode = 0xffffffffu;
    r.magFilter = p.magFilter;
    r.minFilter = p.minFilter;
    r.wrapS = p.wrapS;
    r.wrapT = p.wrapT;
    r.textureId = id;
    r.textureHasAlpha = m.texQueue.HasAlpha(id) ? 1 : 0;
}

void cGLGDriver::SetTexture(std::uint32_t id, std::uint32_t stage) { GL_ON_MAIN();
    Impl& m = *impl_;
    auto& r = m.records[stage & 1];
    // port: a deleted texture's number may be another texture by now
    if (std::exchange(m.freedSeen[stage & 1], m.texQueue.Freed()) == m.texQueue.Freed() && r.textureId == id) return;
    m.bindMode = false;
    m.anyStageDirty = true;
    r.dirty = 1;
    r.appliedEnvMode = 0xffffffffu;
    r.textureId = id;
    r.textureHasAlpha = m.texQueue.HasAlpha(id) ? 1 : 0;
}
std::uint32_t cGLGDriver::GetTexture(std::uint32_t stage) const { GL_ON_MAIN(); return impl_->records[stage & 1].textureId; }

void cGLGDriver::TexParameter(eGDTextureTarget, eGDTextureParamType param, eGDTextureParam value) { GL_ON_MAIN();
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    if (m.bindMode && !m.texQueue.SetParam(r.textureId, param, value)) {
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

void cGLGDriver::TexEnv(eGDTextureEnvTarget target, eGDTextureEnvParamType param, eGDTextureEnvModeParam mode) { GL_ON_MAIN();
    cGDriverBase::TexEnv(target, param, mode);   // keeps the mirror the render-state assertion checks
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    m.anyStageDirty = true;
    r.dirty = 1;
    r.envMode = mode;
}

// The texture environment colour: the texture factor the stage operations read as their TFACTOR argument
// (cGDriver::TexEnv(float*) sets D3DRS_TEXTUREFACTOR from it).
void cGLGDriver::TexEnv(eGDTextureEnvTarget, eGDTextureEnvParamType, const float* values) { GL_ON_MAIN();
    impl_->recorder.SetTextureFactor(values);
}

// cGDriver::SetCombiner (the DX7 driver's decoding): the stage switches to the combiner environment (mode 4) and takes
// the record's colour / alpha operations, sources, operands and scales.
void cGLGDriver::SetCombiner(const cGDCombiner& combiner, std::uint32_t stageIndex) { GL_ON_MAIN();
    Impl& m = *impl_;
    auto& stage = m.records[stageIndex & 1];
    stage.envMode = 4;
    stage.dirty = 1;
    stage.appliedEnvMode = 0xffffffffu;
    m.anyStageDirty = true;
    const auto* raw = reinterpret_cast<const std::uint8_t*>(&combiner);
    if (raw[0] == 0xff) return;
    // the two operand tables of SetCombiner (0x100a26770 / 0x100a26780, nSGLDX7::lookup in the DX7 driver)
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

std::uint32_t cGLGDriver::CreateTexture(eGDInternalTextureFormat format, std::uint32_t width, std::uint32_t height, std::uint32_t mips, eGDTextureHintFlags hint) {
    Impl& m = *impl_;
    const bool queue = QueueTextureWork();
    const std::uint32_t id = m.texQueue.NewTexture();
    if (!m.texQueue.CreateTexture(id, hint, format, width, height, mips, queue)) m.error = 3;
    return id;
}

void cGLGDriver::LoadTextureLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                                  eGDTextureFormat format, eGDType type, std::uint32_t rowLength, const void* pixels) {
    Impl& m = *impl_;
    if (!m.texQueue.LoadTextureLevel(id, level, x, y, w, h, format, type, rowLength, pixels, QueueTextureWork()))
        m.error = 3;
}
void cGLGDriver::ClearColor(float r, float g, float b, float a) { GL_ON_MAIN(); cGDriverBase::ClearColor(r, g, b, a); }
void cGLGDriver::Flush() { GL_ON_MAIN();}   // draws are issued immediately; nothing is queued
int cGLGDriver::GetError() { GL_ON_MAIN(); int e = impl_->error; impl_->error = 0; return e; }

int cGLGDriver::VertexFormatStride(eGDVertexFormat f) const { return nRZSimGL::StandardVFStride(f); }

void cGLGDriver::MatrixMode(eGDMatrixTarget t) { GL_ON_MAIN(); impl_->matrixTarget = t; }
void cGLGDriver::LoadMatrix(const float* m) { GL_ON_MAIN();
    Impl& s = *impl_;
    if (s.matrixTarget == 0) s.recorder.SetTransform(dx7::kTransformView, m);
    else if (s.matrixTarget == 1) s.recorder.SetTransform(dx7::kTransformProjection, m);   // other targets are ignored by the shipped driver
}
void cGLGDriver::LoadIdentity() { GL_ON_MAIN();
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    LoadMatrix(identity);
}

void cGLGDriver::SetViewport() { GL_ON_MAIN();
    Impl& s = *impl_;
    s.vx = s.vy = 0;
    s.vw = s.width;
    s.vh = s.height;
    s.scissor = false;
}
void cGLGDriver::SetViewport(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) { GL_ON_MAIN();
    Impl& s = *impl_;
    s.vx = x; s.vy = y; s.vw = w; s.vh = h;
    s.scissor = true;
}
void cGLGDriver::GetViewport(std::uint32_t out[4]) { GL_ON_MAIN();
    const Impl& s = *impl_;
    out[0] = s.vx; out[1] = s.vy; out[2] = s.vx + s.vw; out[3] = s.vy + s.vh;   // (x, y, x+w, y+h)
}

// ---- clear ----
// The shipped driver clears with D3D Clear(): colour from ClearColor (quantised to 8 bits), depth from ClearDepth. The
// shim implements it with glClear, so an active scissor (SetViewport(x,y,w,h)) limits it; colour/depth write masks and the
// depth test do not matter.
void cGLGDriver::Clear(std::uint32_t mask) { GL_ON_MAIN();
    Impl& s = *impl_;
    const bool doColor = (mask & kClearColor) != 0, doDepth = (mask & kClearDepth) != 0;
    if ((!doColor && !doDepth) || s.contextGone) return;
    const std::uint32_t argb = mirror_.clearColor;
    s.Dirty();
    glBindFramebuffer(GL_FRAMEBUFFER, s.frameFbo);
    if (s.scissor) {
        const int x0 = s.PX(s.vx), y0 = s.PY(s.vy);
        glEnable(GL_SCISSOR_TEST);
        glScissor(x0, y0, s.PX(s.vx + s.vw) - x0, s.PY(s.vy + s.vh) - y0);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(float(argb >> 16 & 0xff) / 255.0f, float(argb >> 8 & 0xff) / 255.0f, float(argb & 0xff) / 255.0f, float(argb >> 24) / 255.0f);
    glClearDepth(mirror_.clearDepth);
    glClear((doColor ? GL_COLOR_BUFFER_BIT : 0) | (doDepth ? GL_DEPTH_BUFFER_BIT : 0));
    ++s.draws;
}

// ---- drawing ----
void cGLGDriver::InterleavedArrays(eGDVertexFormat format, int stride, const void* data) { GL_ON_MAIN();
    Impl& s = *impl_;
    s.format = format;
    const int natural = nRZSimGL::StandardVFStride(format);
    s.stride = stride == 0 ? natural : stride;
    s.base = static_cast<const std::uint8_t*>(data);
}

void cGLGDriver::DrawArrays(eGDPrimType mode, int first, int count) { GL_ON_MAIN();
    Impl& s = *impl_;
    if (count < 1 || mode > 7 || !s.base) return;
    if ((s.format != vf::V3F_C4UB && s.format != vf::V3F_T2F && s.format != vf::V3F_C4UB_T2F && s.format != vf::V3F_C4UB_2T2F)) {
        { char note[64]; std::snprintf(note, sizeof note, "DrawArrays(vertex format %#x)", unsigned(s.format)); Unsupported(note); }
        return;
    }
    std::vector<std::uint16_t>& indices = s.scratchIndices;
    indices.clear();
    GLenum type = GL_TRIANGLES;
    switch (mode) {
    case prim::Points: type = GL_POINTS; break;     // one pixel each, as Direct3D 7 draws them (no point size state)
    case prim::Lines: type = GL_LINES; break;       // one pixel wide, as Direct3D 7 draws them
    case prim::LineStrip: type = GL_LINE_STRIP; break;
    case prim::Triangles: break;
    case prim::TriangleStrip: type = GL_TRIANGLE_STRIP; break;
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

void cGLGDriver::DrawElements(eGDPrimType mode, int count, eGDType indexType, const void* indices) { GL_ON_MAIN();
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
    Encode(GL_TRIANGLES, s.base + std::size_t(lo) * s.stride, vertexCount, rebased.data(), count);
}

// Issues one draw of `vertexCount` vertices (and indices into them) with the mirrored state: the vertices, indices and shader
// state are appended to the stream rings, and only the GL state that changed since the last draw is sent.
void cGLGDriver::Encode(unsigned primitive, const std::uint8_t* vertices, int vertexCount, const std::uint16_t* indices, int indexCount) { GL_ON_MAIN();
    Impl& s = *impl_;
    if (s.contextGone) return;
    s.ApplyDirtyStages();
    ProgramKey key{};
    key.alphaTest = mirror_.alphaTest;
    key.alphaFunc = static_cast<std::uint8_t>(mirror_.alphaFunc);
    GLuint stageTexture[2] = {s.whiteTexture, s.whiteTexture};
    for (int st = 0; st < 2; ++st) {
        const StageCfg& c = s.cfg[st];
        if (!c.Active() || !s.texQueue.HasTexture(c.texture)) continue;
        auto it = s.textures.find(c.texture);
        if (it == s.textures.end()) continue;
        key.on[st] = true;
        stageTexture[st] = it->second.name;
        const std::uint8_t ops[6] = {std::uint8_t(c.colorOp), std::uint8_t(c.colorArg1), std::uint8_t(c.colorArg2),
                                     std::uint8_t(c.alphaOp), std::uint8_t(c.alphaArg1), std::uint8_t(c.alphaArg2)};
        std::memcpy(key.ops[st], ops, 6);
    }
    if (s.lastProgram == 0 || std::memcmp(&key, &s.lastKey, sizeof key) != 0) {
        s.lastProgram = s.Program(key);
        s.lastInfo = &s.programInfo[s.lastProgram];
        s.lastKey = key;
    }
    if (const std::uint32_t only = DebugOnlyTexture(); only && (!key.on[0] || s.cfg[0].texture != only)) return;   // debug: draws of one texture only
    const GLuint program = s.lastProgram;
    s.SyncState(mirror_, program);
    Impl::Shadow& h = s.shadow;

    float viewport[4];
    s.ViewportTransform(viewport);
    Impl::ProgramInfo& info = *s.lastInfo;
    if (!info.viewportSet || std::memcmp(viewport, info.viewport, sizeof viewport) != 0) {
        glUniform4f(info.viewportUniform, viewport[0], viewport[1], viewport[2], viewport[3]);
        std::memcpy(info.viewport, viewport, sizeof viewport);
        info.viewportSet = true;
    }

    dx7::MetalRenderState dc = s.recorder.Snapshot();
    dc.stride = static_cast<std::uint32_t>(s.stride);
    dc.alphaRef = AlphaRefByte(mirror_.alphaRef);
    if (Debug().red) dc.texMode |= 0x100u;
    dc.texMode |= Debug().mode;
    if (h.stateOffset == SIZE_MAX || std::memcmp(&dc, &h.state, sizeof dc) != 0) {
        const std::size_t at = s.stateRing.Append(&dc, sizeof dc, std::size_t(s.stateAlign));
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, s.stateRing.Name(), GLintptr(at), sizeof dc);
        h.stateOffset = at;
        h.state = dc;
    }

    const std::size_t vertexAt = s.vertexRing.Append(vertices, std::size_t(vertexCount) * std::size_t(s.stride), std::size_t(s.stride));
    if (vertexAt == SIZE_MAX) { Unsupported("draw larger than a quarter of the vertex ring"); return; }
    const GLint firstVertex = GLint(vertexAt / std::size_t(s.stride));

    // V3F, C4UB, then one or two T2F sets (the Metal shader reads the same bytes by stride). V3F_T2F has no colour: the
    // vertices are white, as Direct3D lights a vertex without a diffuse component, and its T2F follows the position. The
    // pointers are relative to the ring's start; each draw starts at its own first vertex.
    if (h.format != s.format || h.stride != s.stride) {
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, s.stride, reinterpret_cast<const void*>(0));
        if (s.format == vf::V3F_T2F) {
            glDisableVertexAttribArray(1);
            glVertexAttrib4f(1, 1, 1, 1, 1);
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, s.stride, reinterpret_cast<const void*>(12));
            glDisableVertexAttribArray(3);
            glVertexAttrib2f(3, 0, 0);
        } else {
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, s.stride, reinterpret_cast<const void*>(12));
            if (s.stride >= 24) { glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, s.stride, reinterpret_cast<const void*>(16)); }
            else { glDisableVertexAttribArray(2); glVertexAttrib2f(2, 0, 0); }
            if (s.stride >= 32) { glEnableVertexAttribArray(3); glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, s.stride, reinterpret_cast<const void*>(24)); }
            else { glDisableVertexAttribArray(3); glVertexAttrib2f(3, 0, 0); }
        }
        h.format = s.format;
        h.stride = s.stride;
    }

    for (int st = 0; st < 2; ++st) {
        const GLuint sampler = key.on[st] ? s.Sampler(s.cfg[st]) : s.DefaultSampler();
        if (h.texture[st] != stageTexture[st]) {
            if (st) glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, stageTexture[st]);
            if (st) glActiveTexture(GL_TEXTURE0);
            h.texture[st] = stageTexture[st];
        }
        if (h.sampler[st] != sampler) { glBindSampler(GLuint(st), sampler); h.sampler[st] = sampler; }
    }
    if (indices) {
        const std::size_t indexAt = s.indexRing.Append(indices, std::size_t(indexCount) * 2, 2);
        if (indexAt == SIZE_MAX) { Unsupported("draw larger than a quarter of the index ring"); return; }
        glDrawElementsBaseVertex(primitive, indexCount, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(indexAt), firstVertex);
    } else {
        glDrawArrays(primitive, firstVertex, vertexCount);
    }
    ++s.draws;
}

// ---- presentation ----
void cGLGDriver::PresentFrame(int x, int y, int width, int height, int, int windowHeight) { GL_ON_MAIN();
    Impl& s = *impl_;
    s.Dirty();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.frameFbo);
    const int gy = windowHeight - (y + height);   // top-left rectangle -> GL's bottom-left rows
    const bool exact = width == int(s.pixelWidth) && height == int(s.pixelHeight);
    glBlitFramebuffer(0, 0, GLint(s.pixelWidth), GLint(s.pixelHeight), x, gy, x + width, gy + height, GL_COLOR_BUFFER_BIT,
                      exact ? GL_NEAREST : GL_LINEAR);
    // The frame's alpha is whatever the original's blending left there (mostly 0: it never cared), and the blit carries it into the
    // window. macOS composites the window with that alpha, so the frame showed as black there: the window is made opaque again.
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // The swap must see the window's framebuffer bound: macOS (OpenGL on Metal, macOS 26 and 27) showed a black window when
    // the frame target was still bound at the swap. FrameSwapped binds the frame target again.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void cGLGDriver::FrameSwapped() { GL_ON_MAIN();
    impl_->Dirty();
    glBindFramebuffer(GL_FRAMEBUFFER, impl_->frameFbo);
}

RendererFacts cGLGDriver::ContextFacts() { GL_ON_MAIN();
    const auto text = [](GLenum name) { const GLubyte* t = glGetString(name); return std::string(t ? reinterpret_cast<const char*>(t) : ""); };
    RendererFacts f;
    f.api = "OpenGL";
    f.apiVersion = text(GL_VERSION);
    f.vendor = text(GL_VENDOR);
    f.driverVersion = text(GL_VERSION);
    f.card = text(GL_RENDERER);
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    f.textureStages = units;
    f.dxt = epoxy_has_gl_extension("GL_EXT_texture_compression_s3tc");
    if (epoxy_has_gl_extension("GL_NVX_gpu_memory_info")) {
        GLint kilobytes = 0;
        glGetIntegerv(0x9047 /* GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX */, &kilobytes);
        f.videoMemoryMB = float(kilobytes / 1024);
    } else if (epoxy_has_gl_extension("GL_ATI_meminfo")) {
        GLint free[4] = {};
        glGetIntegerv(0x87FC /* GL_TEXTURE_FREE_MEMORY_ATI */, free);
        f.videoMemoryMB = float(free[0] / 1024);
    }
    return f;
}

bool cGLGDriver::ReadBack(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) { GL_ON_MAIN();
    Impl& s = *impl_;
    s.Dirty();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.plainFbo ? s.plainFbo : s.frameFbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const std::size_t rowBytes = std::size_t(s.pixelWidth) * 4;
    std::vector<std::uint8_t> bottomUp(rowBytes * s.pixelHeight);
    glReadPixels(0, 0, GLsizei(s.pixelWidth), GLsizei(s.pixelHeight), GL_BGRA, GL_UNSIGNED_BYTE, bottomUp.data());
    glBindFramebuffer(GL_FRAMEBUFFER, s.frameFbo);
    width = s.pixelWidth;
    height = s.pixelHeight;
    bgra.resize(bottomUp.size());
    for (std::uint32_t y = 0; y < s.pixelHeight; ++y)
        std::memcpy(&bgra[y * rowBytes], &bottomUp[(s.pixelHeight - 1 - y) * rowBytes], rowBytes);
    return glGetError() == GL_NO_ERROR;
}

// ---- four samples in the frame's place ----
// No other programs are needed: at a minimum of 1.0 every sample has its own colours and texture coordinates, taken where it lies (OpenGL 4.0,
// "Sample Shading"), and the texture level stays, for the derivatives are still those from pixel to pixel.
static void ForgetErrors() {   // (a context that is lost gives them for ever)
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
}
bool cGLGDriver::BeginFourSamples(float (&places)[4][2]) { GL_ON_MAIN();
    Impl& s = *impl_;
    if (s.contextGone || s.plainFbo || (epoxy_gl_version() < 40 && !epoxy_has_gl_extension("GL_ARB_sample_shading"))) return false;
    ForgetErrors();   // what came before is not this target's
    s.Dirty();
    s.plainFbo = std::exchange(s.frameFbo, 0);
    glGenFramebuffers(1, &s.frameFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, s.frameFbo);
    glGenRenderbuffers(2, s.sampled);
    for (int i = 0; i < 2; ++i) {   // in the frame's own formats, as a resolve asks for
        glBindRenderbuffer(GL_RENDERBUFFER, s.sampled[i]);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, i ? GL_DEPTH_COMPONENT32F : GL_RGBA8, GLsizei(s.pixelWidth), GLsizei(s.pixelHeight));
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, i ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, s.sampled[i]);
    }
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    GLint samples = 0;   // a card may give more than were asked for
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) glGetIntegerv(GL_SAMPLES, &samples);
    if (samples == 4) {
        for (GLuint i = 0; i < 4; ++i) glGetMultisamplefv(GL_SAMPLE_POSITION, i, places[i]);
        glEnable(GL_SAMPLE_SHADING);
        glMinSampleShading(1.0f);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glClearColor(0, 0, 0, 0);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (glGetError() == GL_NO_ERROR) return true;
    }
    EndFourSamples();
    return false;
}

bool cGLGDriver::ResolveFourSamples() { GL_ON_MAIN();
    Impl& s = *impl_;
    if (!s.plainFbo) return false;
    s.Dirty();
    const GLint w = GLint(s.pixelWidth), h = GLint(s.pixelHeight);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.frameFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.plainFbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, s.frameFbo);
    if (platform::PerfLogOn()) glFinish();   // the log tells the card's work from the reading, which would wait for it
    return glGetError() == GL_NO_ERROR;
}

void cGLGDriver::EndFourSamples() { GL_ON_MAIN();
    Impl& s = *impl_;
    if (!s.plainFbo) return;
    s.Dirty();
    glDisable(GL_SAMPLE_SHADING);
    glMinSampleShading(0.0f);
    glDeleteFramebuffers(1, &s.frameFbo);
    glDeleteRenderbuffers(2, s.sampled);
    s.frameFbo = std::exchange(s.plainFbo, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, s.frameFbo);
    ForgetErrors();   // nor are its own, too little memory among them, the next texture's
}

// ---- video modes (list contents and order: VideoModes.h) ----
int cGLGDriver::CountVideoModes() { GL_ON_MAIN(); return impl_->modeList ? impl_->modeList->CountVideoModes() : 0; }

bool cGLGDriver::GetVideoModeInfo(std::uint32_t index, sGDMode& mode) { GL_ON_MAIN();
    if (!impl_->modeList || !impl_->modeList->GetVideoModeInfo(index, mode)) {
        impl_->error = 2;
        return false;
    }
    return true;
}

bool cGLGDriver::GetVideoModeInfo(sGDMode& mode) { GL_ON_MAIN();
    mode = impl_->currentMode;
    return true;
}

// Selects a mode: the frame target takes the mode's size. -1 releases the current mode.
bool cGLGDriver::SetVideoMode(int mode, void*, bool, bool) { GL_ON_MAIN();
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
        m.pixelWidth = std::uint32_t(std::lround(double(m.pixelWidth) * info.width / m.width));   // the same scale
        m.pixelHeight = std::uint32_t(std::lround(double(m.pixelHeight) * info.height / m.height));
        m.width = info.width;
        m.height = info.height;
        m.MakeFrame();
        m.vx = m.vy = 0;
        m.vw = m.width;
        m.vh = m.height;
        m.scissor = false;
    }
    return true;
}

}  // namespace gd
