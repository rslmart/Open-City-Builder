// cGLGDriver's vertex buffer where it stays mapped (ARB_buffer_storage): what a queued draw still reads is not written over.
#include <epoxy/gl.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

#include "platform/MainThread.h"
#include "render/gd/GLGDriver.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// The calls that the driver's file names: each does nothing, but for those that main takes over.
template <class F> struct Nothing;
template <class R, class... A> struct Nothing<R(EPOXY_CALLSPEC*)(A...)> { static R EPOXY_CALLSPEC Call(A...) { return R(); } };
#define N(f) decltype(f) f = &Nothing<decltype(f)>::Call;
N(glActiveTexture) N(glAttachShader) N(glBindBuffer) N(glBindBufferRange) N(glBindFramebuffer) N(glBindSampler) N(glBindTexture) N(glBindVertexArray)
N(glBlendColor) N(glBlendFuncSeparate) N(glBlitFramebuffer) N(glBufferData) N(glBufferStorage) N(glBufferSubData) N(glCheckFramebufferStatus) N(glClear)
N(glClearColor) N(glClearDepth) N(glClientWaitSync) N(glColorMask) N(glCompileShader) N(glCompressedTexSubImage2D) N(glCreateProgram) N(glCreateShader)
N(glCullFace) N(glDeleteBuffers) N(glDeleteFramebuffers) N(glDeleteProgram) N(glDeleteSamplers) N(glDeleteShader) N(glDeleteSync) N(glDeleteTextures)
N(glDeleteVertexArrays) N(glDepthFunc) N(glDepthMask) N(glDisable) N(glDisableVertexAttribArray) N(glDrawArrays) N(glDrawElementsBaseVertex) N(glEnable)
N(glEnableVertexAttribArray) N(glFenceSync) N(glFramebufferTexture2D) N(glFrontFace) N(glGenBuffers) N(glGenFramebuffers) N(glGenSamplers)
N(glGenTextures) N(glGenVertexArrays) N(glGetError) N(glGetIntegerv) N(glGetMultisamplefv) N(glGetProgramInfoLog) N(glGetProgramiv)
N(glGetShaderInfoLog) N(glGetShaderiv) N(glGetString) N(glGetTexLevelParameteriv) N(glGetUniformBlockIndex) N(glGetUniformLocation) N(glLinkProgram)
N(glMapBufferRange) N(glPixelStorei) N(glReadPixels) N(glSamplerParameteri) N(glScissor) N(glShaderSource) N(glTexImage2D) N(glTexImage2DMultisample)
N(glTexParameteri) N(glTexStorage2D) N(glTexSubImage2D) N(glUniform1i) N(glUniform4f) N(glUniform4fv) N(glUniformBlockBinding) N(glUnmapBuffer)
N(glUseProgram) N(glVertexAttrib2f) N(glVertexAttrib4f) N(glVertexAttribPointer) N(glViewport)
int epoxy_gl_version() { return 33; }
bool epoxy_has_gl_extension(const char*) { return true; }

namespace {
constexpr int kStride = 24;   // a position, a colour and a texture place; it does not divide a quarter of the buffer
// A card that draws only when it is waited for.
std::vector<std::unique_ptr<std::uint8_t[]>> mapped;
std::vector<std::pair<std::size_t, std::size_t>> draws;   // the bytes of the vertex buffer each one reads
std::size_t done = 0, overwritten = 0;
}  // namespace

int main() {
    platform::MarkMainThread();
    glCheckFramebufferStatus = [](GLenum) -> GLenum { return GL_FRAMEBUFFER_COMPLETE; };
    glGetIntegerv = [](GLenum, GLint* out) { *out = 256; };
    glGetShaderiv = [](GLuint, GLenum, GLint* out) { *out = GL_TRUE; };
    glGetProgramiv = [](GLuint, GLenum, GLint* out) { *out = GL_TRUE; };
    glMapBufferRange = [](GLenum, GLintptr, GLsizeiptr bytes, GLbitfield) -> void* { return mapped.emplace_back(new std::uint8_t[std::size_t(bytes)]).get(); };
    glDrawArrays = [](GLenum, GLint first, GLsizei count) {   // its vertices are written by now
        const std::size_t from = std::size_t(first) * kStride, to = from + std::size_t(count) * kStride;
        for (std::size_t i = done; i < draws.size(); ++i) overwritten += from < draws[i].second && draws[i].first < to;
        draws.emplace_back(from, to);
    };
    glFenceSync = [](GLenum, GLbitfield) { return reinterpret_cast<GLsync>(draws.size() + 1); };   // behind the draws so far
    glClientWaitSync = [](GLsync fence, GLbitfield, GLuint64) -> GLenum {
        done = std::max(done, reinterpret_cast<std::size_t>(fence) - 1);
        return GL_CONDITION_SATISFIED;
    };

    const std::unique_ptr<gd::cGLGDriver> driver = gd::cGLGDriver::Create(64, 48);
    CHECK(driver != nullptr && mapped.size() == 3);
    if (!driver) return 1;
    // draws of many sizes, three times round the vertex buffer of 64 MB
    const std::vector<std::uint8_t> vertices(500000 * kStride);
    for (int i = 0; i < 30; ++i) {
        driver->InterleavedArrays(gd::vf::V3F_C4UB_T2F, 0, vertices.data());
        driver->DrawArrays(gd::prim::Triangles, 0, 99999 + i * 7 % 5 * 99999);
    }
    CHECK(draws.size() == 30 && done > 0);
    CHECK(overwritten == 0);
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("OK");
    return 0;
}
