#include "render/gd/GLGDriver.h"

#include <epoxy/gl.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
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
#include "render/gd/CityCards.h"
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

// ---- the static view in the card's memory (CityCards.h) ----
const char* const kCardVertexShader = R"(
layout(location = 0) in vec3 aPlace;
layout(location = 1) in vec4 aUv;
layout(location = 2) in vec4 aColour;
layout(location = 3) in uint aPictures;
uniform usampler2D uTable;   // x + y * 256, layer, width, height
uniform mat4x3 uMoved;
uniform vec3 uDay;
EDGE out vec4 vUv, vColour;
flat out uvec4 vFirst, vOver;
flat out uint vPictures;
void main() {
    gl_Position = vec4(aPlace + uMoved * vec4(aPlace, 1.0), 1.0);
    vUv = aUv;
    vColour = aColour * 2.0;
#if SIGNED
    vColour.rgb *= uDay.r;   // the lot textures' combiner takes no more of the light
#else
    if ((aPictures >> 30 & 1u) == 0u) vColour.rgb *= uDay;
#endif
    vPictures = aPictures;
    vFirst = texelFetch(uTable, ivec2(int(aPictures & 4095u), 0), 0);
    vOver = texelFetch(uTable, ivec2(int(aPictures >> 15 & 4095u), 0), 0);
}
)";
// A picture is read point by point inside its own rectangle: each point that is read is repeated or clamped by itself and on each axis, so nothing of
// a neighbour on the layer is.
const char* const kCardFragmentShader = R"(
EDGE in vec4 vUv, vColour;
flat in uvec4 vFirst, vOver;
flat in uint vPictures;
out vec4 fragColor;
uniform sampler2DArray uLayers;
uniform uint uAlphaReference;
uniform float uMark;   // DrawMark's alpha; below 0: a blended one, whose own it is
int Inside(int at, int size, bool clamped) {
    if (clamped) return clamp(at, 0, size - 1);
    return at < 0 ? at + size : (at >= size ? at - size : at);
}
vec4 Point(uvec4 picture, uint how, ivec2 at) {
    ivec2 inside = ivec2(Inside(at.x, int(picture.z), (how & 1u) != 0u), Inside(at.y, int(picture.w), (how & 2u) != 0u));
    return texelFetch(uLayers, ivec3(ivec2(picture.x & 255u, picture.x >> 8) + inside, picture.y), 0);
}
vec4 Read(uvec4 picture, uint how, vec2 uv) {
    vec2 size = vec2(picture.zw);
    if ((how & 1u) == 0u) uv.x -= floor(uv.x); else uv.x = clamp(uv.x, -1.0, 2.0);
    if ((how & 2u) == 0u) uv.y -= floor(uv.y); else uv.y = clamp(uv.y, -1.0, 2.0);
    if ((how & 4u) == 0u) return Point(picture, how, ivec2(floor(uv * size)));
    vec2 place = uv * size - 0.5, low = floor(place), part = place - low;
    part = floor(part * 256.0 + 0.5) / 256.0;   // the steps an Apple card's own filter goes by
    ivec2 at = ivec2(low);
    return mix(mix(Point(picture, how, at), Point(picture, how, at + ivec2(1, 0)), part.x),
               mix(Point(picture, how, at + ivec2(0, 1)), Point(picture, how, at + ivec2(1, 1)), part.x), part.y);
}
void main() {
    vec4 picture = Read(vFirst, vPictures >> 12 & 7u, vUv.xy);
#if SIGNED
    vec4 color = clamp(vec4(picture.rgb + vColour.rgb - 0.5, picture.a * vColour.a), 0.0, 1.0);
#else
    vec4 color = clamp(picture * vColour, 0.0, 1.0);
#endif
    if ((vPictures >> 15 & 4095u) != 0u) {
        vec4 over = Read(vOver, vPictures >> 27 & 7u, vUv.zw);
        color.rgb = clamp(over.rgb * over.a + color.rgb * (1.0 - over.a), 0.0, 1.0);
    }
#if ALPHA_TEST
    uint a = uint(round(color.a * 255.0));
    if (!(a ALPHA_IS uAlphaReference)) discard;
#endif
    fragColor = vec4(color.rgb, uMark < 0.0 ? color.a : uMark);
}
)";
// The card copies a picture itself, so its points and their alpha are what the draws read, whatever the format.
const char* const kCardCopyVertex = "#version 330 core\nvoid main() { gl_Position = vec4(float((gl_VertexID << 1) & 2) * 2.0 - 1.0, float(gl_VertexID & 2) * 2.0 - 1.0, 0.0, 1.0); }\n";
const char* const kCardCopyFragment = "#version 330 core\nuniform sampler2D uFrom;\nuniform ivec2 uAt;\nout vec4 color;\nvoid main() { color = texelFetch(uFrom, ivec2(gl_FragCoord.xy) - uAt, 0); }\n";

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
    std::uint32_t width = 0, height = 0;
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
    // Port: BeginFourSamples .. EndFourSamples: what stands in the frame's place, and no scene is begun. Its samples are the card's own matter (every one
    // is shaded), so the programs take it for one of a single sample; its colour and depth are renderbuffers.
    Target four;
    Target& At() { return four.fbo ? four : inScene ? scene : frame; }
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

    float colorMulRgba[4] = {1, 1, 1, 1};
    dx7::StateRecorder recorder{true};   // transforms, texture factor, colour multiplier, texture matrices / coordinate sources; main thread only

    // viewport / scissor in the game's GL-style coordinates (origin bottom-left)
    std::uint32_t vx = 0, vy = 0, vw = 0, vh = 0;
    bool scissor = false;

    eGDMatrixTarget matrixTarget = 0;

    // interleaved arrays
    eGDVertexFormat format = 0;
    int stride = 0;
    const std::uint8_t* base = nullptr;
    int error = 0;

    struct Cards;
    std::unique_ptr<Cards> cards;   // CityCards: null until it is asked for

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
            t.width = w;
            t.height = h;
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
            if (m->cards) m->cards->Gone(texId);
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
            if (m->cards && level == 0) m->cards->Changed(texId);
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
        bool CanMakeSecond() const override { return Exists() && !m->contextGone; }
        bool MakeSecond(int number, bool copies) override {
            if (!CanMakeSecond()) return false;
            Second& second = seconds[number];
            if (!second.fbo) {
                Target t{0, 0, 0, m->sceneSamples};   // as the store
                m->MakeTarget(w, h, t);
                second = {t.fbo, t.color, t.depth};
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {}   // no texture made after this is taken for the one that failed
                    return DropSecond(number), false;
                }
                glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
            }
            if (!copies) return true;
            m->Dirty();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, second.fbo);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(0, 0, GLint(w), GLint(h), 0, 0, GLint(w), GLint(h), GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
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
                glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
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
        if (contextGone || !scene.fbo || inScene || four.fbo) return;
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
    void SyncState(const StateMirror& m, LayerKind layer, GLuint program) {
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

    // ---- the static view in the card's memory (CityCards.h) ----
    struct Cards final : ICityCards {
        struct Picture : CardPlace {
            std::uint32_t width = 1, height = 1;
            GLuint from = 0;   // it is to be copied; 0: it is there
        };
        struct Program {
            GLuint name = 0;
            GLint alphaReference = -1, moved = -1, day = -1, mark = -1;
        };
        Impl* m;
        const std::uint64_t serial;
        std::vector<Picture> pictures{1};   // number 0 is none
        std::unordered_map<std::uint32_t, std::uint32_t> numbers;   // by the game's texture
        std::vector<std::uint32_t> todo;    // numbers that are to be copied
        CardLayers places;
        bool full = false;
        std::map<int, Program> programs;
        GLuint copy = 0, vao = 0, corners = 0, indices = 0, layers = 0, table = 0;
        std::uint32_t layerRoom = 0, mostLayers = 0;
        std::size_t cornerRoom = 0, indexBytes = 0;
        std::size_t growths = 0, reread = 0;   // of the corners' store (CardBytes)
        bool limit = false;                    // CardBytes
        GLsync drawn = nullptr;   // passed when the last Draw has been made; null: none reads the indices, unless `unfenced`
        bool unfenced = false;    // drawn, and no fence to be had: the indices may be read at any time until they have a new store
        std::uint32_t clip[4] = {};         // the driver's, while Record has the whole frame
        bool clipped = false;
        CardMove moved;
        float day[3] = {1.0f, 1.0f, 1.0f};

        explicit Cards(Impl* impl) : m(impl), serial(Next()) {}
        static std::uint64_t Next() { static std::uint64_t made = 0; return ++made; }
        std::uint64_t Serial() const override { return serial; }

        void Record(CardTape* tape) override {
            if (tape && !cardTape) {
                const std::uint32_t was[4] = {m->vx, m->vy, m->vw, m->vh};
                std::copy_n(was, 4, clip);
                clipped = std::exchange(m->scissor, false);
                m->vx = m->vy = 0, m->vw = m->width, m->vh = m->height;
            } else if (!tape && cardTape) {
                m->vx = clip[0], m->vy = clip[1], m->vw = clip[2], m->vh = clip[3], m->scissor = clipped;
            }
            cardTape = tape;
        }
        // A call of Encode, written down.
        void Take(CardTape& tape, const StateMirror& mirror, const ProgramKey& key, unsigned primitive, const std::uint8_t* vertices, int vertexCount, const std::uint16_t* list, int listCount) {
            const dx7::MetalRenderState dc = m->recorder.Snapshot();
            std::uint32_t named = 0;
            if (Refused(key, dc, primitive) || !Pictures(key.on[1], named)) return void(++tape.refused);
            CardState state;
            const auto small = [](auto value) { return static_cast<std::uint8_t>(value); };
            if (mirror.blend) state.blend = 1, state.blendSource = small(mirror.blendSrc), state.blendTarget = small(mirror.blendDst);
            if (mirror.alphaTest) state.alphaTest = 1, state.alphaFunction = small(mirror.alphaFunc & 7), state.alphaReference = small(AlphaRefByte(mirror.alphaRef));
            if (mirror.depthTest) state.depthTest = 1, state.depthFunction = small(mirror.depthFunc), state.depthWrite = mirror.depthWrite;
            state.isSigned = key.ops[0][0] == 8;
            state.mark = key.mark, state.layer = LayerOf(mirror);
            const bool lit = state.isSigned || !tape.selfLit;
            float shade[4];   // of all the corners
            for (int c = 0; c < 4; ++c) shade[c] = (state.isSigned && c < 3 ? dc.textureFactor[c] : dc.colorMul[c]) / (lit && c < 3 ? tape.day[state.isSigned ? 0 : c] : 1.0f);
            for (const float value : shade)
                if (!(value >= 0.0f && value <= 2.0f)) return void(++tape.refused);
            if (!lit) named |= kCardSelfLit;
            const bool decal = key.on[1], camera = decal && (dc.texMode & 8u) != 0, white = m->format == vf::V3F_T2F;
            const std::size_t firstCorner = tape.corners.size(), firstIndex = tape.indices.size();
            float frame[4];
            m->ViewportTransform(frame);
            const float *v = dc.view, *p = dc.projection;
            std::uint32_t of = 0;          // the corners' own colour last seen, and what it came to: most of a mesh has one
            std::uint16_t came[4] = {};
            for (int i = 0; i < vertexCount; ++i) {
                const std::uint8_t* const vertex = vertices + std::size_t(i) * std::size_t(m->stride);
                float at[3], uv[2][2] = {};
                std::memcpy(at, vertex, 12);
                const float eye[3] = {v[0] * at[0] + v[4] * at[1] + v[8] * at[2] + v[12], v[1] * at[0] + v[5] * at[1] + v[9] * at[2] + v[13],
                                      v[2] * at[0] + v[6] * at[1] + v[10] * at[2] + v[14]};
                CardCorner corner;   // every byte of it is set below
                for (int a = 0; a < 3; ++a) corner.place[a] = p[a] * eye[0] + p[4 + a] * eye[1] + p[8 + a] * eye[2] + p[12 + a];
                for (int a = 0; a < 2; ++a) corner.place[a] = corner.place[a] * frame[a] + frame[2 + a];
                if (white || m->stride >= 24) std::memcpy(uv[0], vertex + (white ? 12 : 16), 8);
                std::memcpy(uv[1], m->stride >= 32 ? vertex + 24 : reinterpret_cast<const std::uint8_t*>(uv[0]), 8);
                if (camera)   // the pattern of a material: it starts at the thing, so its place is the same for this zoom and turn (SC4DrawContext::ApplyMaterial)
                    for (int a = 0; a < 2; ++a) uv[1][a] = dc.texMat1[a] * eye[0] + dc.texMat1[4 + a] * eye[1] + dc.texMat1[8 + a] * eye[2] + dc.texMat1[12 + a];
                std::memcpy(corner.uv, uv, sizeof uv);
                std::uint32_t mine = 0;
                if (!white) std::memcpy(&mine, vertex + 12, 4);
                if (i == 0 || mine != of) {
                    of = mine;
                    for (int c = 0; c < 4; ++c) {
                        const float own = white || (state.isSigned && c < 3) ? 1.0f : float(vertex[12 + c]) / 255.0f;
                        came[c] = std::uint16_t(double(own * shade[c] * 32767.5f) + 0.5);   // lround() of a number that is not below 0, without the call
                    }
                }
                std::memcpy(corner.colour, came, sizeof came);
                corner.pictures = named;
                tape.corners.push_back(corner);   // one by one: resize() would clear them all first
            }
            const int count = list ? listCount : vertexCount;
            // With culling a back side is not written: the place is the frame's own (y up, as the card winds it), so the sign of the area is what the card
            // goes by, before it rounds the place to a part of a point. One without any area goes too: it has no point.
            const auto put = [&](int a, int b, int c) {
                std::uint32_t at[3] = {std::uint32_t(a), std::uint32_t(b), std::uint32_t(c)};
                for (std::uint32_t& i : at) i = std::uint32_t(firstCorner) + (list ? list[i] : i);
                const float *o = tape.corners[at[0]].place, *q = tape.corners[at[1]].place, *r = tape.corners[at[2]].place;
                if (mirror.cull && (double(q[0]) - o[0]) * (double(r[1]) - o[1]) - (double(q[1]) - o[1]) * (double(r[0]) - o[0]) <= 0) return;
                for (const std::uint32_t i : at) tape.indices.push_back(i);   // not insert(): a call for three numbers
            };
            if (primitive == GL_TRIANGLES)
                for (int i = 0; i + 2 < count; i += 3) put(i, i + 1, i + 2);
            else
                for (int i = 0; i + 2 < count; ++i) put(i + i % 2, i + 1 - i % 2, i + 2);   // a strip's every second one is wound the other way
            const std::size_t written = tape.indices.size() - firstIndex;
            if (written == 0) return tape.corners.resize(firstCorner);
            const auto known = std::find(tape.states.begin(), tape.states.end(), state);
            const auto number = std::uint32_t(known - tape.states.begin());
            if (known == tape.states.end()) tape.states.push_back(state);
            tape.runs.push_back({number, std::uint32_t(firstIndex), std::uint32_t(written)});
        }
        // What the shader does not draw as Encode does.
        bool Refused(const ProgramKey& key, const dx7::MetalRenderState& dc, unsigned primitive) const {
            static constexpr std::uint8_t kModulate[6] = {4, 2, 1, 4, 2, 1}, kSigned[6] = {8, 2, 3, 4, 2, 0}, kDecal[5] = {13, 2, 1, 2, 1};   // operation and arguments, the alpha's behind
            if (primitive != GL_TRIANGLES && primitive != GL_TRIANGLE_STRIP) return true;
            if (dc.projection[3] != 0.0f || dc.projection[7] != 0.0f || dc.projection[11] != 0.0f || dc.projection[15] != 1.0f) return true;
            if (!key.on[0] || (std::memcmp(key.ops[0], kModulate, 6) != 0 && std::memcmp(key.ops[0], kSigned, 6) != 0)) return true;
            if (key.on[1] && std::memcmp(key.ops[1], kDecal, 5) != 0) return true;
            if ((dc.texMode & 5u) != 0) return true;   // the first picture's coordinates by the camera or a matrix
            if (!key.on[1] || (dc.texMode & 10u) == 0) return false;
            const float* const t = dc.texMat1;   // only a material's own: one scale, no turn
            return (dc.texMode & 8u) == 0 || !(t[0] > 0.0f) || t[5] != -t[0] || t[1] != 0.0f || t[4] != 0.0f || t[8] != 0.0f || t[9] != 0.0f;
        }
        bool Pictures(bool decal, std::uint32_t& named) {
            std::uint32_t number[2] = {}, how[2] = {};
            for (int st = 0; st < 1 + int(decal); ++st) {
                const StageCfg& c = m->cfg[st];
                const Texture& t = m->textures.find(c.texture)->second;
                if (t.width > kCardLayer || t.height > kCardLayer || (c.magFilter == 2) != (c.minFilter == 2) || (t.levels > 1 && c.mipFilter >= 2)) return false;
                how[st] = (c.addressU == 3 ? kCardClampU : 0u) | (c.addressV == 3 ? kCardClampV : 0u) | (c.magFilter == 2 ? kCardSmooth : 0u);
                const auto [at, isNew] = numbers.try_emplace(c.texture, std::uint32_t(pictures.size()));
                if (isNew && !Add(t)) return numbers.erase(at), false;
                number[st] = at->second;
            }
            named = CardPictures(number[0], how[0], number[1], how[1]);
            return true;
        }
        bool Add(const Texture& t) {
            if (mostLayers == 0) {
                GLint most = 0;
                glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &most);
                mostLayers = std::uint32_t(std::clamp(most, 16, 1024));
            }
            if (full || pictures.size() > kCardMostPictures) return full = true, false;
            CardLayers before = places;
            const CardPlace place = places.Put(t.width, t.height);
            if (places.Layers() > mostLayers || (places.Layers() > layerRoom && !MakeLayers())) return places = before, full = true, false;
            todo.push_back(std::uint32_t(pictures.size()));
            pictures.push_back({place, t.width, t.height, t.name});
            return true;
        }
        // The game's texture goes: its picture stays for what names it. Another one may get the number that the game had for it.
        void Gone(std::uint32_t texture) {
            const auto at = numbers.find(texture);
            if (at == numbers.end()) return;
            pictures[at->second].from = 0;
            numbers.erase(at);
        }
        void Changed(std::uint32_t texture) {
            const auto at = numbers.find(texture);
            if (at == numbers.end() || pictures[at->second].from != 0) return;
            pictures[at->second].from = m->textures.find(texture)->second.name;
            todo.push_back(at->second);
        }
        bool Full() const override { return full; }
        void BeginPictures() override {
            pictures.assign(1, {});
            numbers.clear();
            todo.clear();
            places = {};
            full = false;
        }

        // Asked before each new store: may it be taken on top of all that is held (the one that it replaces too)?
        bool Fits(std::size_t more) {
            const CardBytes held = Bytes();
            if (held.corners + held.indices + held.pictures + more <= kMostCardBytes) return true;
            return limit = true, false;
        }
        static void NoErrors() { for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {} }
        bool Put(std::size_t at, const CardCorner* from, std::size_t count) override {
            if (m->contextGone) return false;
            m->Dirty();
            if (at + count > cornerRoom) {
                const std::size_t room = at + count + (at + count) / 4;   // what an edit adds finds its place
                if (!Fits(room * sizeof(CardCorner))) return false;
                NoErrors();   // the new store's alone is looked at; asking costs, so only here
                // What is there goes by the process, once in a while: Apple's OpenGL says that it has no copy from buffer to buffer.
                std::vector<CardCorner> there(std::min(at, cornerRoom));   // the rest is written over
                if (!corners) glGenBuffers(1, &corners);
                glBindBuffer(GL_ARRAY_BUFFER, corners);
                if (!there.empty()) glGetBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(there.size() * sizeof(CardCorner)), there.data());
                glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(room * sizeof(CardCorner)), nullptr, GL_STATIC_DRAW);
                if (glGetError() != GL_NO_ERROR) return false;
                if (!there.empty()) glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(there.size() * sizeof(CardCorner)), there.data());
                cornerRoom = room;
                ++growths, reread += there.size() * sizeof(CardCorner);
                if (!vao) glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                const auto place = [](std::size_t offset) { return reinterpret_cast<const void*>(offset); };
                for (GLuint i = 0; i < 4; ++i) glEnableVertexAttribArray(i);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(CardCorner), place(offsetof(CardCorner, place)));
                glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(CardCorner), place(offsetof(CardCorner, uv)));
                glVertexAttribPointer(2, 4, GL_UNSIGNED_SHORT, GL_TRUE, sizeof(CardCorner), place(offsetof(CardCorner, colour)));
                glVertexAttribIPointer(3, 1, GL_UNSIGNED_INT, sizeof(CardCorner), place(offsetof(CardCorner, pictures)));
                glBindVertexArray(m->vao);
            }
            glBindBuffer(GL_ARRAY_BUFFER, corners);
            glBufferSubData(GL_ARRAY_BUFFER, GLintptr(at * sizeof(CardCorner)), GLsizeiptr(count * sizeof(CardCorner)), from);
            return true;
        }
        // Only the changed ranges go into the store as it is, once no queued draw reads it. Else all of it goes into a new store: that waits for
        // nothing either. Mapped, not glBufferSubData: with Apple's OpenGL that is 25 µs a call, and a changed block is hundreds of ranges.
        std::size_t List(const std::vector<std::uint32_t>& list, const CardRanges& changed) override {
            if (m->contextGone || !vao) return 0;
            m->Dirty();
            NoErrors();
            if (!indices) glGenBuffers(1, &indices);
            glBindVertexArray(vao);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
            const std::size_t bytes = list.size() * sizeof list[0];
            const auto read = [this] { const GLenum is = glClientWaitSync(drawn, 0, 0); return is == GL_ALREADY_SIGNALED || is == GL_CONDITION_SATISFIED; };
            std::size_t sent = 0;
            if (bytes == indexBytes && !unfenced && (!drawn || read())) {
                const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_FLUSH_EXPLICIT_BIT;
                if (auto* const to = static_cast<std::uint32_t*>(glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, GLsizeiptr(bytes), flags))) {
                    for (const auto& [from, end] : changed) {
                        std::copy(list.data() + from, list.data() + end, to + from);
                        glFlushMappedBufferRange(GL_ELEMENT_ARRAY_BUFFER, GLintptr(from * sizeof list[0]), GLsizeiptr((end - from) * sizeof list[0]));
                        sent += (end - from) * sizeof list[0];
                    }
                    if (glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER) != GL_TRUE || glGetError() != GL_NO_ERROR) sent = 0;   // the store was lost, or a range refused
                }
            }
            if (sent == 0 && Fits(bytes)) {
                NoErrors();   // a failed map's error is not the new store's
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(bytes), list.data(), GL_DYNAMIC_DRAW);
                if (glGetError() == GL_NO_ERROR) indexBytes = sent = bytes, NotDrawn();   // no draw has read this store
                else indexBytes = 0;   // the next list wants a new store too
            }
            glBindVertexArray(m->vao);
            return sent;
        }
        void NotDrawn() {
            if (drawn) glDeleteSync(drawn);
            drawn = nullptr;
            unfenced = false;
        }
        void Look(const CardMove& by, const float (&light)[3]) override {
            moved = by;
            std::copy_n(light, 3, day);
        }

        static GLuint Link(const std::string& vertex, const std::string& fragment) {
            const GLuint vs = Compile(GL_VERTEX_SHADER, vertex), fs = Compile(GL_FRAGMENT_SHADER, fragment), p = glCreateProgram();
            glAttachShader(p, vs);
            glAttachShader(p, fs);
            glLinkProgram(p);
            glDeleteShader(vs);
            glDeleteShader(fs);
            return p;
        }
        // Layers for all the pictures there are, those that are there kept. False: the card has no memory for more or may not take it, and all is as it was; no
        // more is asked for until Drop.
        bool MakeLayers() {
            const std::uint32_t room = std::min(std::bit_ceil(std::max(places.Layers(), 16u)), mostLayers);
            if (!Fits(std::size_t(room) * kCardLayer * kCardLayer * 4)) return false;
            m->Dirty();
            NoErrors();
            glActiveTexture(GL_TEXTURE0);
            if (!layers) {   // the table of their places comes with the first ones
                glGenTextures(1, &table);
                glBindTexture(GL_TEXTURE_2D, table);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16UI, kCardMostPictures + 1, 1, 0, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, nullptr);
            }
            GLuint larger = 0;
            glGenTextures(1, &larger);
            glBindTexture(GL_TEXTURE_2D_ARRAY, larger);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
            glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, kCardLayer, kCardLayer, GLsizei(room), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            if (layers) {
                GLuint fbo[2] = {};
                glGenFramebuffers(2, fbo);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[1]);
                glDisable(GL_SCISSOR_TEST);
                for (std::uint32_t i = 0; i < std::min(layerRoom, room); ++i) {
                    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, layers, 0, GLint(i));
                    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, larger, 0, GLint(i));
                    glBlitFramebuffer(0, 0, kCardLayer, kCardLayer, 0, 0, kCardLayer, kCardLayer, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                }
                glDeleteFramebuffers(2, fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
            }
            if (glGetError() != GL_NO_ERROR) {
                NoErrors();
                glDeleteTextures(1, &larger);
                if (!layers) glDeleteTextures(1, &table), table = 0;
                mostLayers = layerRoom;
                return false;
            }
            if (layers) glDeleteTextures(1, &layers);
            layers = larger;
            layerRoom = room;
            return true;
        }
        void CopyPictures() {
            if (todo.empty()) return;
            m->Dirty();
            glActiveTexture(GL_TEXTURE0);
            if (!copy) copy = Link(kCardCopyVertex, kCardCopyFragment);
            glUseProgram(copy);
            glUniform1i(glGetUniformLocation(copy, "uFrom"), 0);
            const GLint uAt = glGetUniformLocation(copy, "uAt");
            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            for (const GLenum off : {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST}) glDisable(off);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glBindVertexArray(vao);   // no corner is read
            glBindSampler(0, m->DefaultSampler());
            for (const std::uint32_t number : todo) {
                Picture& p = pictures[number];
                if (p.from == 0) continue;
                glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, layers, 0, GLint(p.layer));
                glViewport(GLint(p.x), GLint(p.y), GLsizei(p.width), GLsizei(p.height));
                glBindTexture(GL_TEXTURE_2D, std::exchange(p.from, 0));
                glUniform2i(uAt, GLint(p.x), GLint(p.y));
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            todo.clear();
            glDeleteFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, m->At().fbo);
            std::vector<std::uint16_t> rows((kCardMostPictures + 1) * 4);
            for (std::size_t i = 1; i < pictures.size(); ++i) {
                const Picture& p = pictures[i];
                const std::uint32_t row[4] = {p.x | p.y << 8, p.layer, p.width, p.height};
                std::copy_n(row, 4, rows.begin() + std::ptrdiff_t(i * 4));
            }
            glBindTexture(GL_TEXTURE_2D, table);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kCardMostPictures + 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, rows.data());
        }
        const Program& ProgramOf(const CardState& state) {
            const bool several = m->At().samples > 1;
            Program& p = programs[int(state.isSigned) | (state.alphaTest ? int(state.alphaFunction) + 1 : 0) << 1 | int(several) << 8];
            if (p.name) return p;
            static const char* const kIs[8] = {"!= a && a ==", "<", "==", "<=", ">", "!=", ">=", "== a || a =="};   // never and always
            const std::string defines = std::string("#version 330 core\n#define SIGNED ") + (state.isSigned ? "1" : "0") + "\n#define ALPHA_TEST " + (state.alphaTest ? "1" : "0") +
                                        "\n#define ALPHA_IS " + kIs[state.alphaFunction] +
                                        "\n#define EDGE " + (several ? "centroid" : "") + "\n";   // (a picture is read inside its polygon)
            p.name = Link(defines + kCardVertexShader, defines + kCardFragmentShader);
            glUseProgram(p.name);
            glUniform1i(glGetUniformLocation(p.name, "uLayers"), 0);
            glUniform1i(glGetUniformLocation(p.name, "uTable"), 1);
            p.alphaReference = glGetUniformLocation(p.name, "uAlphaReference");
            p.moved = glGetUniformLocation(p.name, "uMoved");
            p.day = glGetUniformLocation(p.name, "uDay");
            p.mark = glGetUniformLocation(p.name, "uMark");
            return p;
        }
        void Draw(const CardRun* runs, std::size_t count, const std::vector<CardState>& states) override {
            if (m->contextGone || !vao || count == 0) return;
            CopyPictures();
            for (const CardState& state : states) ProgramOf(state);
            m->Dirty();
            GLuint looks = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const CardState& from = states[runs[i].state];
                const Program& program = ProgramOf(from);
                StateMirror state;
                state.blend = from.blend != 0, state.blendSrc = from.blendSource, state.blendDst = from.blendTarget;
                state.depthTest = from.depthTest != 0, state.depthFunc = from.depthFunction, state.depthWrite = from.depthWrite != 0;
                state.cull = false;
                m->SyncState(state, LayerKind(from.layer), program.name);
                if (i == 0) {
                    glBindVertexArray(vao);
                    glActiveTexture(GL_TEXTURE1);
                    glBindTexture(GL_TEXTURE_2D, table);
                    glBindSampler(1, 0);
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D_ARRAY, layers);
                    glBindSampler(0, 0);
                }
                if (looks != program.name) looks = program.name, glUniformMatrix4x3fv(program.moved, 1, GL_TRUE, moved.add[0]), glUniform3fv(program.day, 1, day);
                static constexpr float kMarks[4] = {-1.0f, 0.0f, 1.0f, 176.0f / 255.0f};   // by DrawMark, as the other programs write it
                glUniform1f(program.mark, kMarks[from.mark & 3]);
                if (from.alphaTest) glUniform1ui(program.alphaReference, from.alphaReference);
                glDrawElements(GL_TRIANGLES, GLsizei(runs[i].count), GL_UNSIGNED_INT, reinterpret_cast<const void*>(std::size_t(runs[i].first) * 4));
                ++m->draws;
            }
            NotDrawn();
            drawn = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            unfenced = !drawn;
            m->Dirty();
        }
        void Drop() override {
            BeginPictures();
            if (!m->contextGone) {
                m->Dirty();
                for (const auto& [key, program] : programs) glDeleteProgram(program.name);
                if (copy) glDeleteProgram(copy);
                if (vao) glDeleteVertexArrays(1, &vao);
                for (const GLuint buffer : {corners, indices}) if (buffer) glDeleteBuffers(1, &buffer);
                for (const GLuint texture : {layers, table}) if (texture) glDeleteTextures(1, &texture);
                NotDrawn();
            }
            drawn = nullptr;
            programs.clear();
            copy = vao = corners = indices = layers = table = 0;
            layerRoom = mostLayers = 0;
            cornerRoom = indexBytes = 0;
            limit = false;
        }
        CardBytes Bytes() const override { return {cornerRoom * sizeof(CardCorner), indexBytes, std::size_t(layerRoom) * kCardLayer * kCardLayer * 4, growths, reread, limit}; }
    };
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
int cGLGDriver::Samples() const { GL_ON_MAIN(); return impl_->sceneSamples; }
// The scene target, the backing store and the effects' program (it reads the scene's depth) depend on the sample count.
bool cGLGDriver::ApplyAntiAliasing() { GL_ON_MAIN();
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

std::uint32_t cGLGDriver::DrawCalls() const { GL_ON_MAIN(); return impl_->draws; }
ICityCards* cGLGDriver::CityCards() { GL_ON_MAIN();
    if (impl_->contextGone || SoftwareRendering()) return nullptr;   // the Software choice: drawn as ever (Vulkan and Metal have none)
    if (!impl_->cards) {
        const auto* const card = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        if (card && std::strstr(card, "llvmpipe")) return nullptr;   // software all the same, chosen from outside (LIBGL_ALWAYS_SOFTWARE)
        impl_->cards = std::make_unique<Impl::Cards>(impl_.get());
    }
    return impl_->cards.get();
}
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
    std::vector<std::uint16_t>& rebased = s.scratchIndices;
    rebased.resize(static_cast<std::size_t>(count));
    std::uint32_t lo = 0xffffffff, hi = 0;
    const auto rebase = [&](const auto* from) {   // into the range that is used
        for (int i = 0; i < count; ++i) lo = std::min<std::uint32_t>(lo, from[i]), hi = std::max<std::uint32_t>(hi, from[i]);
        for (int i = 0; i < count; ++i) rebased[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(from[i] - lo);
    };
    if (indexType == 1) rebase(static_cast<const std::uint8_t*>(indices));
    else if (indexType == 3) rebase(static_cast<const std::uint16_t*>(indices));
    else rebase(static_cast<const std::uint32_t*>(indices));
    Encode(GL_TRIANGLES, s.base + std::size_t(lo) * s.stride, static_cast<int>(hi - lo + 1), rebased.data(), count);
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
    key.mark = MarkOf(mirror_, key.on[0], key.ops[0]);
    if (CardTape* const tape = cardTape) {
        const bool timed = tape->takeMs && tape->takes++ % kCardTimedDraw == kCardTimedDraw / 2;   // not the first: it may bring a picture
        const double began = timed ? platform::PerfNowMs() : 0.0;
        s.cards->Take(*tape, mirror_, key, primitive, vertices, vertexCount, indices, indexCount);
        if (timed) *tape->takeMs += (platform::PerfNowMs() - began) * kCardTimedDraw;
        return;
    }
    key.samples = std::uint8_t(s.At().samples);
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
    s.SyncState(mirror_, LayerOf(mirror_), program);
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
void cGLGDriver::PresentFrame(int x, int y, int width, int height, int, int windowHeight) { GL_ON_MAIN();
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

void cGLGDriver::FrameSwapped() { GL_ON_MAIN();
    impl_->Dirty();
    glBindFramebuffer(GL_FRAMEBUFFER, impl_->frame.fbo);
}

RendererFacts cGLGDriver::ContextFacts() { GL_ON_MAIN();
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

bool cGLGDriver::ReadBack(std::vector<std::uint8_t>& bgra, std::uint32_t& width, std::uint32_t& height) { GL_ON_MAIN();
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

// ---- four samples in the frame's place ----
// No other programs are needed: at a minimum of 1.0 every sample has its own colours and texture coordinates, taken where it lies (OpenGL 4.0,
// "Sample Shading"), and the texture level stays, for the derivatives are still those from pixel to pixel.
static void ForgetErrors() {   // (a context that is lost gives them for ever)
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
}
bool cGLGDriver::BeginFourSamples(float (&places)[4][2]) { GL_ON_MAIN();
    Impl& s = *impl_;
    if (s.contextGone || s.four.fbo || s.scene.fbo || (epoxy_gl_version() < 40 && !epoxy_has_gl_extension("GL_ARB_sample_shading"))) return false;
    ForgetErrors();   // what came before is not this target's
    s.Dirty();
    glGenFramebuffers(1, &s.four.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, s.four.fbo);
    GLuint sampled[2] = {};
    glGenRenderbuffers(2, sampled);
    s.four.color = sampled[0], s.four.depth = sampled[1];
    for (int i = 0; i < 2; ++i) {   // in the frame's own formats, as a resolve asks for
        glBindRenderbuffer(GL_RENDERBUFFER, sampled[i]);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, i ? GL_DEPTH_COMPONENT32F : GL_RGBA8, GLsizei(s.pixelWidth), GLsizei(s.pixelHeight));
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, i ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, sampled[i]);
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
    if (!s.four.fbo) return false;
    s.Dirty();
    const GLint w = GLint(s.pixelWidth), h = GLint(s.pixelHeight);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.four.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.frame.fbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, s.four.fbo);
    if (platform::PerfLogOn()) glFinish();   // the log tells the card's work from the reading, which would wait for it
    return glGetError() == GL_NO_ERROR;
}

void cGLGDriver::EndFourSamples() { GL_ON_MAIN();
    Impl& s = *impl_;
    if (!s.four.fbo) return;
    s.Dirty();
    glDisable(GL_SAMPLE_SHADING);
    glMinSampleShading(0.0f);
    const GLuint sampled[2] = {s.four.color, s.four.depth};
    glDeleteFramebuffers(1, &s.four.fbo);
    glDeleteRenderbuffers(2, sampled);
    s.four = {};
    glBindFramebuffer(GL_FRAMEBUFFER, s.frame.fbo);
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
