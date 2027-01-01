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
#include <vector>

#include "render/GDIndexOps.h"
#include "render/SimGL.h"
#include "render/TextureStageData.h"
#include "render/gd/TextureTable.h"
#include "platform/LiveCount.h"
#include "render/dx7/dx7_to_metal_bridge.h"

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
#ifdef PICTURE_BOUNDS
// with anti-aliasing, for cutouts: the first coordinates of the triangle's three corners, the same at each of them (TrianglesWithCorners),
// and from them the part of the texture that the triangle shows. The Vulkan driver does this in a geometry shader (picture_bounds.glsl);
// some OpenGL drivers (Apple's) take far too long over every draw that has one.
layout(location = 4) in vec2 aCorner0;
layout(location = 5) in vec2 aCorner1;
layout(location = 6) in vec2 aCorner2;
flat out vec4 vBounds;
vec2 corner(vec2 uv) { return (c.texMode & 1u) != 0u ? (c.texMat0 * vec4(uv, 0.0, 1.0)).xy : uv; }
#endif
void main() {
#ifdef PICTURE_BOUNDS
    vec2 c0 = corner(aCorner0), c1 = corner(aCorner1), c2 = corner(aCorner2);
    vBounds = vec4(min(min(c0, c1), c2), max(max(c0, c1), c2));
#endif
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
// The two stages over their textures' texels.
vec4 shade(vec4 diffuse, vec4 texel0, vec4 texel1) {
    vec4 color = diffuse;
#if STAGE0
    color = runStage(S0_COP, S0_CA1, S0_CA2, S0_AOP, S0_AA1, S0_AA2, diffuse, color, texel0, c.textureFactor);
#endif
#if STAGE1
    color = runStage(S1_COP, S1_CA1, S1_CA2, S1_AOP, S1_AA1, S1_AA2, diffuse, color, texel1, c.textureFactor);
#endif
    return color;
}
bool alphaPasses(float alpha) {
    uint a = uint(round(alpha * 255.0));
    switch (ALPHA_FUNC) {
    case 0: return false;
    case 1: return a <  c.alphaRef;
    case 2: return a == c.alphaRef;
    case 3: return a <= c.alphaRef;
    case 4: return a >  c.alphaRef;
    case 5: return a != c.alphaRef;
    case 6: return a >= c.alphaRef;
    default: return true;
    }
}
)";
// with anti-aliasing: multisampled() (render/shaders/multisample.glsl) goes between the two halves
const char* const kMultisampleBody =
#include "multisample_glsl.inc"
    ;
const char* const kFragmentMain = R"(
void main() {
#if STAGE0
    vec4 texel0 = texture(t0, vUv0);
#else
    vec4 texel0 = vec4(0.0);
#endif
#if STAGE1
    vec4 texel1 = texture(t1, vUv1);
#else
    vec4 texel1 = vec4(0.0);
#endif
    vec4 color = shade(vColor, texel0, texel1);
#if SAMPLES > 1
    if (!multisampled(color)) discard;
#elif ALPHA_TEST
    if (!alphaPasses(color.a)) discard;
#endif
    if ((c.texMode & 0x100u) != 0u) { fragColor = vec4(1.0, 0.0, 0.0, 1.0); return; }   // debug: geometry in red
    if ((c.texMode & 0x200u) != 0u) { fragColor = vec4(vColor.rgb, 1.0); return; }        // debug: the vertex colour only
    if ((c.texMode & 0x400u) != 0u) { fragColor = vec4(texture(t0, vUv0).rgb, 1.0); return; }   // debug: the first texture only
    if ((c.texMode & 0x800u) != 0u) { fragColor = vec4(fract(vUv0), 0.0, 1.0); return; }  // debug: the first coordinate set
    fragColor = vec4(color.rgb, MARK == 0 ? color.a : MARK == 1 ? 0.0 : MARK == 3 ? 176.0 / 255.0 : 1.0);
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
    StageCfg Blended() const { StageCfg c = *this; c.magFilter = c.minFilter = 2; return c; }
};

struct ProgramKey {
    bool alphaTest;
    std::uint8_t alphaFunc;
    bool on[2];
    std::uint8_t ops[2][6];   // colour op, args, alpha op, args
    std::uint8_t mark;        // DrawMark
    std::uint8_t samples;     // per pixel of the target drawn into
    bool bounds;              // an anti-aliased cutout made of triangles: blends only inside each triangle's part of the texture
    bool operator<(const ProgramKey& o) const { return std::memcmp(this, &o, sizeof *this) < 0; }
};

// The draw's triangles one after the other, each with three vertices of its own that carry the first texture coordinates of all three
// corners behind them (the vertex shader's aCorner0..2). uvOffset: of those coordinates in a vertex, -1 without any (the shader uses 0, 0).
constexpr int kCornerBytes = 3 * 2 * sizeof(float);
int TrianglesWithCorners(GLenum primitive, const std::uint8_t* vertices, int stride, int uvOffset, const std::uint16_t* indices, int count,
                         std::vector<std::uint8_t>& out) {
    const int triangles = count < 3 ? 0 : primitive == GL_TRIANGLES ? count / 3 : count - 2;
    const std::size_t bytes = std::size_t(stride), whole = bytes + kCornerBytes;
    out.resize(std::size_t(triangles) * 3 * whole);
    std::uint8_t* to = out.data();
    for (int t = 0; t < triangles; ++t) {
        int at[3] = {t * 3, t * 3 + 1, t * 3 + 2};
        if (primitive == GL_TRIANGLE_FAN) { at[0] = 0; at[1] = t + 1; at[2] = t + 2; }
        else if (primitive == GL_TRIANGLE_STRIP) { at[0] = t + (t & 1); at[1] = t + 1 - (t & 1); at[2] = t + 2; }   // every other one turned, so all face the same way
        const std::uint8_t* corner[3];
        std::uint8_t uv[kCornerBytes] = {};
        for (int i = 0; i < 3; ++i) {
            corner[i] = vertices + bytes * std::size_t(indices ? indices[at[i]] : at[i]);
            if (uvOffset >= 0) std::memcpy(uv + i * 8, corner[i] + uvOffset, 8);
        }
        for (int i = 0; i < 3; ++i, to += whole) {
            std::memcpy(to, corner[i], bytes);
            std::memcpy(to + bytes, uv, kCornerBytes);
        }
    }
    return triangles * 3;
}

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
    // when the fallback path is in use. Returns SIZE_MAX when the data cannot fit in a quarter of the ring; where the ring stays
    // mapped, that counts the room its alignment may cost at the start of a quarter.
    std::size_t Append(const void* data, std::size_t bytes, std::size_t align) {
        const std::size_t quarter = size_ / 4;
        if (bytes + (mapped_ ? align : 0) > quarter || bytes == 0) return SIZE_MAX;
        std::size_t at = (pos_ + align - 1) / align * align;
        // Enter's fence is set before the draw that reads this is issued, so it would not guard the part left behind: a draw never lies across two quarters.
        if (mapped_ && at / quarter != (at + bytes - 1) / quarter) at = ((at / quarter + 1) * quarter + align - 1) / align * align;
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

namespace {
// The most samples per pixel the context can give the frame target (1: none; the shaders need OpenGL 4.0).
int DeviceSamples() {
    if (epoxy_gl_version() < 40) return 1;
    GLint color = 1, depth = 1;
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &color);
    glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &depth);
    return std::min(color, depth);
}
}  // namespace

struct cGLGDriver::Impl {
    std::uint32_t width = 0, height = 0;             // the game's (logical) resolution
    std::uint32_t pixelWidth = 0, pixelHeight = 0;   // the frame target
    // logical -> frame target pixels (x edges by the width ratio, y by the height ratio; rounded so adjacent rectangles meet)
    int PX(std::uint32_t x) const { return int(std::lround(double(x) * pixelWidth / width)); }
    int PY(std::uint32_t y) const { return int(std::lround(double(y) * pixelHeight / height)); }
    // What the game draws into: a color and a depth texture with `samples` samples per pixel.
    struct Target {
        GLuint fbo = 0, color = 0, depth = 0;
        int samples = 1;
    };
    // `frame` is the picture that is shown and read back, one sample per pixel. With anti-aliasing the city view is drawn into
    // `scene` (BeginScene), which holds more, and copied into the frame when it is done (EndScene), before the windows are drawn:
    // they are flat pictures whose edges may lie inside a pixel, and with several samples such an edge would show as a thin line.
    // The backing store keeps parts of the scene, so it has the scene's samples.
    Target frame, scene;
    bool inScene = false;
    Target& At() { return inScene ? scene : frame; }
    int maxSamples = 1;
    int sceneSamples = 1;   // what a new scene and store are made with; the driver may give more than was asked for
    int asked = 1;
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
        std::uint8_t layer = 0;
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
    std::vector<std::uint8_t> scratchVertices;   // an anti-aliased cutout's triangles (TrianglesWithCorners)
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
    std::unique_ptr<cVideoModeList> modeList;

    // ---- backing store: persistent colour + depth copies of the frame (IBackingStore: top-left origin) ----
    struct Store final : IBackingStore {
        Impl* m;
        GLuint fbo = 0, color = 0, depth = 0;
        std::uint32_t w = 0, h = 0;
        std::uint32_t wantedW = 0, wantedH = 0;   // the size last asked for, kept when there was no memory for it
        explicit Store(Impl* impl) : m(impl) {}
        bool Create(std::uint32_t width, std::uint32_t height) override {
            if (width == 0 || height == 0) return false;
            return CreatePixels(std::uint32_t(m->PX(width)), std::uint32_t(m->PY(height)));   // the store holds pixels; its rectangles arrive logical
        }
        bool CreatePixels(std::uint32_t width, std::uint32_t height) {
            Destroy();
            wantedW = width;
            wantedH = height;
            Target t{0, 0, 0, m->sceneSamples};
            m->MakeTarget(width, height, t);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {   // no memory for it: there is no store
                m->DeleteTarget(t);
                for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}   // or the next new texture would be taken for a failed one
                glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
                return false;
            }
            fbo = t.fbo;
            color = t.color;
            depth = t.depth;
            w = width;
            h = height;
            return true;
        }
        void Destroy() override {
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
            glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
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
            if (debug) std::fprintf(stderr, "bs: %s src %d,%d dst %d,%d size %dx%d store %ux%u frame %ux%u fbo %u/%u\n", toStore ? "save" : "restore", sx, sy, dx, dy, cw, ch, w, h, m->pixelWidth, m->pixelHeight, unsigned(m->At().fbo), unsigned(fbo));
            if (cw <= 0 || ch <= 0 || !m->StoreMatches()) return;
            // top-left rectangles -> GL's bottom-left rows
            const int gsy = srcH - sy - ch, gdy = dstH - dy - ch;
            m->Dirty();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, toStore ? m->At().fbo : fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, toStore ? fbo : m->At().fbo);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(sx, gsy, sx + cw, gsy + ch, dx, gdy, dx + cw, gdy + ch, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
        }
        bool MovesByFramePixels() const override { return true; }
        void RestoreMovedByFramePixels(int moveX, int moveY) override {
            if (!Exists()) return;
            const int cw = std::min(int(w), int(m->pixelWidth)) - std::abs(moveX);
            const int ch = std::min(int(h), int(m->pixelHeight)) - std::abs(moveY);
            if (cw <= 0 || ch <= 0 || !m->StoreMatches()) return;
            const int sx = std::max(0, -moveX), sy = std::max(0, -moveY), dx = std::max(0, moveX), dy = std::max(0, moveY);
            const int gsy = int(h) - sy - ch, gdy = int(m->pixelHeight) - dy - ch;   // top-left rows -> GL's bottom-left rows
            m->Dirty();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m->At().fbo);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(sx, gsy, sx + cw, gsy + ch, dx, gdy, dx + cw, gdy + ch, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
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
                program = link(std::string("#version 330 core\nuniform sampler2D uScene;\nuniform sampler2D uBloom;\n") +
                               (m->sceneSamples > 1 ? "uniform sampler2DMS uDepth;\n#define DEPTH_MULTISAMPLE 1\n" : "uniform sampler2D uDepth;\n") +
                               std::string("uniform vec4 P0, P1, P2, P3;\nout vec4 fragColor;\n#define ROWS_UP 1.0\n") + kBody);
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
            if (w != m->pixelWidth || h != m->pixelHeight || target != m->frame.color) {
                if (source) glDeleteTextures(1, &source);
                if (sourceFbo) glDeleteFramebuffers(1, &sourceFbo);
                if (outFbo) glDeleteFramebuffers(1, &outFbo);
                w = m->pixelWidth;
                h = m->pixelHeight;
                target = m->frame.color;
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
                glBindFramebuffer(GL_FRAMEBUFFER, m->frame.fbo);
            }
            return !failed;
        }
        // The sample count changed: the program reads the depth another way, and the targets follow the new frame.
        void Reset() {
            for (GLuint* p : {&program, &brightProgram, &blurProgram}) { if (*p) glDeleteProgram(*p); *p = 0; }
            for (GLuint* s : {&linear, &sampler}) { if (*s) glDeleteSamplers(1, s); *s = 0; }
            if (vao) glDeleteVertexArrays(1, &vao);
            vao = 0;
            w = h = 0;
            failed = false;
        }
        void BeginScene() override { m->BeginScene(); }
        void ApplyToView(int x, int y, int width, int height, const float* projection) override {
            if (m->contextGone) return;
            m->EndScene();
            const ViewEffectSettings settings = ActiveViewEffectSettings();
            if (width <= 0 || height <= 0 || !settings.Any()) return;
            m->Dirty();
            if (!Ready()) return;
            int x0 = std::clamp(m->PX(std::uint32_t(std::max(0, x))), 0, int(w)), y0 = std::clamp(m->PY(std::uint32_t(std::max(0, y))), 0, int(h));
            int x1 = std::clamp(m->PX(std::uint32_t(std::max(0, x + width))), x0, int(w)), y1 = std::clamp(m->PY(std::uint32_t(std::max(0, y + height))), y0, int(h));
            if (x1 <= x0 || y1 <= y0) return;
            glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m->frame.fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sourceFbo);
            glBlitFramebuffer(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glBindVertexArray(vao);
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
            glBindSampler(0, linear);   // the smoothing reads between pixels
            glActiveTexture(GL_TEXTURE1);
            if (m->scene.fbo) glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, m->scene.depth);
            else glBindTexture(GL_TEXTURE_2D, m->frame.depth);
            glBindSampler(1, sampler);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, bloom[0]);
            glBindSampler(2, linear);
            glActiveTexture(GL_TEXTURE0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindSampler(2, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, m->frame.fbo);
            m->Dirty();   // the next draw sets everything again (programs, textures, samplers, the vertex array)
            ++m->draws;
        }
    } effects{this};
    sGDMode currentMode{};
    std::unordered_map<std::uint32_t, Texture> textures;
    nSGLDX7::cTextureStageData records[2];
    StageCfg cfg[2];
    bool anyStageDirty = false, bindMode = false;
    std::uint32_t stageCount = 2;

    // Applies a stage record's D3D texture-stage states to the stage configuration.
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

    // A colour (RGBA8) + depth (32-bit float) target; leaves its framebuffer bound.
    void MakeTarget(std::uint32_t w, std::uint32_t h, Target& t) {
        Dirty();
        GLuint &fbo = t.fbo, &color = t.color, &depth = t.depth;
        int& samples = t.samples;
        if (samples > 1) {
            glGenTextures(1, &color);
            glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, color);
            glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, samples, GL_RGBA8, GLsizei(w), GLsizei(h), GL_TRUE);
            // a driver may give more samples than asked for, and the shaders have to fill every one
            GLint given = samples;
            glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_TEXTURE_SAMPLES, &given);
            if (given > samples && given <= 8) samples = given;
            glGenTextures(1, &depth);
            glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, depth);
            glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, samples, GL_DEPTH_COMPONENT32F, GLsizei(w), GLsizei(h), GL_TRUE);
            glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, color, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D_MULTISAMPLE, depth, 0);
            return;
        }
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
    void DeleteTarget(Target& t) {
        if (t.fbo) {
            glDeleteFramebuffers(1, &t.fbo);
            glDeleteTextures(1, &t.color);
            glDeleteTextures(1, &t.depth);
        }
        t = Target{};
    }
    void ClearTarget() {   // the framebuffer bound: color 0, depth 1
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearColor(0, 0, 0, 0);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    void MakeFrame() {
        MakeScene();
        DeleteTarget(frame);
        MakeTarget(pixelWidth, pixelHeight, frame);
        ClearTarget();
    }
    // The scene target for sceneSamples (none for one sample). One that cannot be made leaves the anti-aliasing off.
    void MakeScene() {
        inScene = false;
        DeleteTarget(scene);
        if (sceneSamples <= 1) return;
        scene.samples = sceneSamples;
        MakeTarget(pixelWidth, pixelHeight, scene);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            DeleteTarget(scene);
            sceneSamples = 1;
            effects.Reset();   // its program reads a depth with the scene's samples
            return;
        }
        sceneSamples = scene.samples;
        ClearTarget();
    }
    void BeginScene() {
        if (contextGone || !scene.fbo || inScene) return;
        inScene = true;
        Dirty();
    }
    // The finished scene into the frame: the mean of each pixel's samples.
    void EndScene() {
        if (!inScene) return;
        inScene = false;
        Dirty();
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, scene.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frame.fbo);
        const GLint w = GLint(pixelWidth), h = GLint(pixelHeight);
        glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, frame.fbo);
    }
    // The store copies from and to the scene; between scenes there is nothing in it that a copy could use.
    bool StoreMatches() const { return inScene || !scene.fbo; }

    // The most samples per pixel up to `wanted`. The shaders need OpenGL 4.0 (the coverage of a pixel read and written).
    int UsableSamples(int wanted) const {
        for (int n : {8, 4, 2}) if (n <= wanted && n <= maxSamples) return n;
        return 1;
    }

    GLuint Program(const ProgramKey& k) {
        auto it = programs.find(k);
        if (it != programs.end()) return it->second;
        const int samples = k.samples;
        std::string defines = samples > 1 ? "#version 400 core\n" : "#version 330 core\n";
        char line[96];
        std::snprintf(line, sizeof line, "#define SAMPLES %d\n#define MARK %d\n#define CUTOUT %d\n", samples, int(k.mark), int(k.mark == kDrawCutout));
        defines += line;
        if (samples > 1) {   // where this driver puts the samples, from the pixel's center
            glBindFramebuffer(GL_FRAMEBUFFER, scene.fbo);
            defines += "#define SAMPLE_OFFSETS ";
            for (int i = 0; i < samples; ++i) {
                GLfloat at[2] = {0.5f, 0.5f};
                glGetMultisamplefv(GL_SAMPLE_POSITION, GLuint(i), at);
                std::snprintf(line, sizeof line, "%svec2(%.6f, %.6f)", i ? ", " : "", double(at[0]) - 0.5, double(at[1]) - 0.5);
                defines += line;
            }
            defines += "\n";
        }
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
        if (k.bounds) defines += "#define PICTURE_BOUNDS 1\n";
        const std::string boundsIn = k.bounds ? "flat in vec4 vBounds;\n" : "";
        const GLuint vs = Compile(GL_VERTEX_SHADER, defines + kStateBlock + kVertexShader);
        const GLuint fs = Compile(GL_FRAGMENT_SHADER, defines + boundsIn + kStateBlock + kFragmentShader + (samples > 1 ? kMultisampleBody : "") + kFragmentMain);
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
        if (h.framebuffer != At().fbo) { glBindFramebuffer(GL_FRAMEBUFFER, At().fbo); h.framebuffer = At().fbo; }
        if (h.program != program) { glUseProgram(program); h.program = program; }
        if (m.blend != h.blend) { if (m.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND); h.blend = m.blend; }
        if (m.blend) {
            const GLenum src = Factor(m.blendSrc), dst = Factor(m.blendDst);
            const LayerKind layer = LayerOf(m);
            if (src != h.blendSrc || dst != h.blendDst || layer != h.layer) {
                const bool scales = layer != kLayerNone && layer != kLayerStreet;
                if (scales) glBlendColor(0.0f, 0.0f, 0.0f, LayerMark(layer));
                glBlendFuncSeparate(src, dst, layer == kLayerStreet ? GL_ONE : GL_ZERO, scales ? GL_CONSTANT_ALPHA : GL_ONE);   // the frame's alpha: DrawMark
                h.blendSrc = src; h.blendDst = dst; h.layer = layer;
            }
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

std::uint32_t cGLGDriver::PixelWidth() const { return impl_->pixelWidth; }
std::uint32_t cGLGDriver::PixelHeight() const { return impl_->pixelHeight; }

std::unique_ptr<cGLGDriver> cGLGDriver::Create(std::uint32_t width, std::uint32_t height, std::uint32_t pixelWidth,
                                               std::uint32_t pixelHeight, IModeSource* modes) {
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
    m.maxSamples = DeviceSamples();
    m.sceneSamples = m.asked = m.UsableSamples(CurrentAntiAliasing());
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

IBackingStore* cGLGDriver::BackingStore() { return &impl_->store; }
IViewEffects* cGLGDriver::ViewEffects() { return &impl_->effects; }
int cGLGDriver::Samples() const { return impl_->sceneSamples; }
// The scene target, the backing store and the effects' program (it reads the scene's depth) depend on the sample count.
bool cGLGDriver::ApplyAntiAliasing() {
    Impl& m = *impl_;
    if (m.contextGone) return false;
    const int wanted = m.UsableSamples(CurrentAntiAliasing());
    if (wanted == m.asked) return false;
    if (m.store.Exists()) m.store.Destroy();
    m.Dirty();
    for (auto it = m.programs.begin(); it != m.programs.end();) {   // the scene's programs hold its sample positions
        if (it->first.samples <= 1) { ++it; continue; }
        m.programInfo.erase(it->second);
        glDeleteProgram(it->second);
        it = m.programs.erase(it);
    }
    m.lastProgram = 0;
    m.lastInfo = nullptr;
    m.effects.Reset();
    m.sceneSamples = m.asked = wanted;
    m.MakeScene();
    if (m.store.wantedW) m.store.CreatePixels(m.store.wantedW, m.store.wantedH);   // also one that could not be made before
    glBindFramebuffer(GL_FRAMEBUFFER, m.frame.fbo);
    return true;
}

std::uint32_t cGLGDriver::DrawCalls() const { return impl_->draws; }
void cGLGDriver::DetachContext() { impl_->contextGone = true; }
std::uint32_t cGLGDriver::PipelineCount() const { return static_cast<std::uint32_t>(impl_->programs.size()); }

// ---- state ----
void cGLGDriver::ColorMask(bool enable) { cGDriverBase::ColorMask(enable); }   // the shipped driver only flushes here
void cGLGDriver::DepthFunc(eGDTestFunc f) { cGDriverBase::DepthFunc(f); }
void cGLGDriver::DepthMask(bool e) { cGDriverBase::DepthMask(e); }
void cGLGDriver::BlendFunc(eGDBlend s, eGDBlend d) { cGDriverBase::BlendFunc(s, d); }
void cGLGDriver::AlphaFunc(eGDTestFunc f, float ref) { cGDriverBase::AlphaFunc(f, ref); }
void cGLGDriver::Enable(eGDDriverState s) {
    cGDriverBase::Enable(s);
    if (s == state::Texturing) MarkStage(true);
}
void cGLGDriver::Disable(eGDDriverState s) {
    cGDriverBase::Disable(s);
    if (s == state::Texturing) MarkStage(false);
}

// ---- textures (nSGLDX7::cGDriver slots; the stage records are the shipped cTextureStageData) ----
void cGLGDriver::MarkStage(bool enabled) {
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    r.textureEnabled = enabled ? 1 : 0;
    r.dirty = 1;
    m.anyStageDirty = true;
}

void cGLGDriver::TexStageCoord(eGDTexCoordSource source) {
    // SGLDX7Driver: the table index is ((source & 8) << 28) | (source >> 4): 0 = the vertex's own coordinate set, 1 = camera-space position
    const std::uint32_t index = ((source & 8) << 28) | (source >> 4);
    if (impl_->stageCount > mirror_.currentStage && mirror_.currentStage < 2) impl_->recorder.SetStageCameraSpaceCoords(mirror_.currentStage, index == 1);
}

void cGLGDriver::TexStageMatrix(const float* m, std::uint32_t, std::uint32_t, eGDTexMatFlags) {
    const std::uint32_t stage = mirror_.currentStage;
    if (stage >= 2) return;
    impl_->recorder.SetStageTransform(stage, m);
}

void cGLGDriver::ColorMultiplier(float r, float g, float b) { impl_->colorMulRgba[0] = r; impl_->colorMulRgba[1] = g; impl_->colorMulRgba[2] = b; impl_->recorder.SetColorMultiplier(impl_->colorMulRgba); }
void cGLGDriver::AlphaMultiplier(float a) { impl_->colorMulRgba[3] = a; impl_->recorder.SetColorMultiplier(impl_->colorMulRgba); }

void cGLGDriver::TexStage(std::uint32_t stage) {
    if (stage < impl_->stageCount) cGDriverBase::TexStage(stage);
    else impl_->error = 2;
}

void cGLGDriver::GenTextures(int count, std::uint32_t* ids) {
    for (int i = 0; i < count; ++i) ids[i] = impl_->table.NewTexture();
}
void cGLGDriver::DeleteTextures(int count, const std::uint32_t* ids) {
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
bool cGLGDriver::IsTexture(std::uint32_t id) { return impl_->table.IsValid(id); }

void cGLGDriver::BindTexture(eGDTextureTarget target, std::uint32_t id) {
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

void cGLGDriver::SetTexture(std::uint32_t id, std::uint32_t stage) {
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
std::uint32_t cGLGDriver::GetTexture(std::uint32_t stage) const { return impl_->records[stage & 1].textureId; }

void cGLGDriver::TexParameter(eGDTextureTarget, eGDTextureParamType param, eGDTextureParam value) {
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

void cGLGDriver::TexEnv(eGDTextureEnvTarget target, eGDTextureEnvParamType param, eGDTextureEnvModeParam mode) {
    cGDriverBase::TexEnv(target, param, mode);   // keeps the mirror the render-state assertion checks
    Impl& m = *impl_;
    auto& r = m.records[mirror_.currentStage & 1];
    m.anyStageDirty = true;
    r.dirty = 1;
    r.envMode = mode;
}

// The texture environment colour: the texture factor the stage operations read as their TFACTOR argument
// (cGDriver::TexEnv(float*) sets D3DRS_TEXTUREFACTOR from it).
void cGLGDriver::TexEnv(eGDTextureEnvTarget, eGDTextureEnvParamType, const float* values) {
    impl_->recorder.SetTextureFactor(values);
}

// cGDriver::SetCombiner (the DX7 driver's decoding): the stage switches to the combiner environment (mode 4) and takes
// the record's colour / alpha operations, sources, operands and scales.
void cGLGDriver::SetCombiner(const cGDCombiner& combiner, std::uint32_t stageIndex) {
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
    const std::uint32_t id = m.table.NewTexture();
    if (!m.table.CreateTexture(id, hint, format, width, height, mips)) m.error = 3;
    return id;
}

void cGLGDriver::LoadTextureLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                                  eGDTextureFormat format, eGDType type, std::uint32_t rowLength, const void* pixels) {
    Impl& m = *impl_;
    if (!m.table.LoadTextureLevel(id, level, x, y, w, h, format, type, rowLength, pixels)) m.error = 3;
}
void cGLGDriver::ClearColor(float r, float g, float b, float a) { cGDriverBase::ClearColor(r, g, b, a); }
void cGLGDriver::Flush() {}   // draws are issued immediately; nothing is queued
int cGLGDriver::GetError() { int e = impl_->error; impl_->error = 0; return e; }

int cGLGDriver::VertexFormatStride(eGDVertexFormat f) const { return nRZSimGL::StandardVFStride(f); }

void cGLGDriver::MatrixMode(eGDMatrixTarget t) { impl_->matrixTarget = t; }
void cGLGDriver::LoadMatrix(const float* m) {
    Impl& s = *impl_;
    if (s.matrixTarget == 0) s.recorder.SetTransform(dx7::kTransformView, m);
    else if (s.matrixTarget == 1) s.recorder.SetTransform(dx7::kTransformProjection, m);   // other targets are ignored by the shipped driver
}
void cGLGDriver::LoadIdentity() {
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    LoadMatrix(identity);
}

void cGLGDriver::SetViewport() {
    Impl& s = *impl_;
    s.vx = s.vy = 0;
    s.vw = s.width;
    s.vh = s.height;
    s.scissor = false;
}
void cGLGDriver::SetViewport(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    Impl& s = *impl_;
    s.vx = x; s.vy = y; s.vw = w; s.vh = h;
    s.scissor = true;
}
void cGLGDriver::GetViewport(std::uint32_t out[4]) {
    const Impl& s = *impl_;
    out[0] = s.vx; out[1] = s.vy; out[2] = s.vx + s.vw; out[3] = s.vy + s.vh;   // (x, y, x+w, y+h)
}

// ---- clear ----
// The shipped driver clears with D3D Clear(): colour from ClearColor (quantised to 8 bits), depth from ClearDepth. The
// shim implements it with glClear, so an active scissor (SetViewport(x,y,w,h)) limits it; colour/depth write masks and the
// depth test do not matter.
void cGLGDriver::Clear(std::uint32_t mask) {
    Impl& s = *impl_;
    const bool doColor = (mask & kClearColor) != 0, doDepth = (mask & kClearDepth) != 0;
    if ((!doColor && !doDepth) || s.contextGone) return;
    const std::uint32_t argb = mirror_.clearColor;
    s.Dirty();
    glBindFramebuffer(GL_FRAMEBUFFER, s.At().fbo);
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
void cGLGDriver::InterleavedArrays(eGDVertexFormat format, int stride, const void* data) {
    Impl& s = *impl_;
    s.format = format;
    const int natural = nRZSimGL::StandardVFStride(format);
    s.stride = stride == 0 ? natural : stride;
    s.base = static_cast<const std::uint8_t*>(data);
}

void cGLGDriver::DrawArrays(eGDPrimType mode, int first, int count) {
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

void cGLGDriver::DrawElements(eGDPrimType mode, int count, eGDType indexType, const void* indices) {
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
void cGLGDriver::Encode(unsigned primitive, const std::uint8_t* vertices, int vertexCount, const std::uint16_t* indices, int indexCount) {
    Impl& s = *impl_;
    if (s.contextGone) return;
    s.ApplyDirtyStages();
    ProgramKey key{};
    key.alphaTest = mirror_.alphaTest;
    key.alphaFunc = static_cast<std::uint8_t>(mirror_.alphaFunc);
    GLuint stageTexture[2] = {s.whiteTexture, s.whiteTexture};
    for (int st = 0; st < 2; ++st) {
        const StageCfg& c = s.cfg[st];
        if (!c.Active() || !s.table.HasTexture(c.texture)) continue;
        auto it = s.textures.find(c.texture);
        if (it == s.textures.end()) continue;
        key.on[st] = true;
        stageTexture[st] = it->second.name;
        const std::uint8_t ops[6] = {std::uint8_t(c.colorOp), std::uint8_t(c.colorArg1), std::uint8_t(c.colorArg2),
                                     std::uint8_t(c.alphaOp), std::uint8_t(c.alphaArg1), std::uint8_t(c.alphaArg2)};
        std::memcpy(key.ops[st], ops, 6);
    }
    key.samples = std::uint8_t(s.At().samples);
    key.mark = MarkOf(mirror_, key.on[0], key.ops[0]);
    dx7::MetalRenderState dc = s.recorder.Snapshot();
    // (4: coordinates made from the position, a picture of its own and not a part of one)
    key.bounds = key.mark == kDrawCutout && key.samples > 1 && primitive >= GL_TRIANGLES && primitive <= GL_TRIANGLE_FAN && !(dc.texMode & 4u);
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

    int stride = s.stride;
    if (key.bounds) {
        vertexCount = TrianglesWithCorners(primitive, vertices, s.stride, s.stride >= 24 ? 16 : s.stride == 20 ? 12 : -1, indices,
                                           indices ? indexCount : vertexCount, s.scratchVertices);
        if (vertexCount == 0) return;
        vertices = s.scratchVertices.data();
        indices = nullptr;
        primitive = GL_TRIANGLES;
        stride += kCornerBytes;
    }
    const std::size_t vertexAt = s.vertexRing.Append(vertices, std::size_t(vertexCount) * std::size_t(stride), std::size_t(stride));
    if (vertexAt == SIZE_MAX) { Unsupported("draw larger than a quarter of the vertex ring"); return; }
    const GLint firstVertex = GLint(vertexAt / std::size_t(stride));

    // V3F, C4UB, then one or two T2F sets (the Metal shader reads the same bytes by stride). V3F_T2F has no colour: the
    // vertices are white, as Direct3D lights a vertex without a diffuse component, and its T2F follows the position. The
    // pointers are relative to the ring's start; each draw starts at its own first vertex.
    if (h.format != s.format || h.stride != stride) {
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(0));
        if (s.format == vf::V3F_T2F) {
            glDisableVertexAttribArray(1);
            glVertexAttrib4f(1, 1, 1, 1, 1);
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(12));
            glDisableVertexAttribArray(3);
            glVertexAttrib2f(3, 0, 0);
        } else {
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<const void*>(12));
            if (s.stride >= 24) { glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(16)); }
            else { glDisableVertexAttribArray(2); glVertexAttrib2f(2, 0, 0); }
            if (s.stride >= 32) { glEnableVertexAttribArray(3); glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(24)); }
            else { glDisableVertexAttribArray(3); glVertexAttrib2f(3, 0, 0); }
        }
        for (GLuint i = 0; i < 3; ++i) {
            if (!key.bounds) { glDisableVertexAttribArray(4 + i); continue; }
            glEnableVertexAttribArray(4 + i);
            glVertexAttribPointer(4 + i, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t(s.stride) + i * 8));
        }
        h.format = s.format;
        h.stride = stride;
    }

    for (int st = 0; st < 2; ++st) {
        const GLuint sampler = !key.on[st] ? s.DefaultSampler() : s.Sampler(ReadsBlended(mirror_, st, key.samples) ? s.cfg[st].Blended() : s.cfg[st]);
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
void cGLGDriver::PresentFrame(int x, int y, int width, int height, int, int windowHeight) {
    Impl& s = *impl_;
    s.Dirty();
    const GLuint picture = s.frame.fbo;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, picture);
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

void cGLGDriver::FrameSwapped() {
    impl_->Dirty();
    glBindFramebuffer(GL_FRAMEBUFFER, impl_->frame.fbo);
}

RendererFacts cGLGDriver::ContextFacts() {
    const auto text = [](GLenum name) { const GLubyte* t = glGetString(name); return std::string(t ? reinterpret_cast<const char*>(t) : ""); };
    RendererFacts f;
    f.api = "OpenGL";
    f.antiAliasing = DeviceSamples() >= 4;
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

bool cGLGDriver::ReadBack(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) {
    Impl& s = *impl_;
    s.Dirty();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.frame.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const std::size_t rowBytes = std::size_t(s.pixelWidth) * 4;
    std::vector<std::uint8_t> bottomUp(rowBytes * s.pixelHeight);
    glReadPixels(0, 0, GLsizei(s.pixelWidth), GLsizei(s.pixelHeight), GL_BGRA, GL_UNSIGNED_BYTE, bottomUp.data());
    glBindFramebuffer(GL_FRAMEBUFFER, s.At().fbo);
    width = s.pixelWidth;
    height = s.pixelHeight;
    bgra.resize(bottomUp.size());
    for (std::uint32_t y = 0; y < s.pixelHeight; ++y)
        std::memcpy(&bgra[y * rowBytes], &bottomUp[(s.pixelHeight - 1 - y) * rowBytes], rowBytes);
    for (std::size_t i = 3; i < bgra.size(); i += 4) bgra[i] = 0xff;   // the frame's alpha is not part of the picture (DrawMark)
    return glGetError() == GL_NO_ERROR;
}

// ---- video modes (list contents and order: VideoModes.h) ----
int cGLGDriver::CountVideoModes() { return impl_->modeList ? impl_->modeList->CountVideoModes() : 0; }

bool cGLGDriver::GetVideoModeInfo(std::uint32_t index, sGDMode& mode) {
    if (!impl_->modeList || !impl_->modeList->GetVideoModeInfo(index, mode)) {
        impl_->error = 2;
        return false;
    }
    return true;
}

bool cGLGDriver::GetVideoModeInfo(sGDMode& mode) {
    mode = impl_->currentMode;
    return true;
}

// Selects a mode: the frame target takes the mode's size. -1 releases the current mode.
bool cGLGDriver::SetVideoMode(int mode, void*, bool, bool) {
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
