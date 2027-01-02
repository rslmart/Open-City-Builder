// cGLGDriver's target of four samples (BeginFourSamples) over an OpenGL that keeps what is bound, enabled and alive: where the card does not give
// one, all is as before it was asked for, and the frame is read as ever. And the pictures beside its stored one, where there is no room for one.
// And its vertex buffer, where that stays mapped: what a draw still reads is not written over.
#include <epoxy/gl.h>

#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "platform/MainThread.h"
#include "render/gd/GLGDriver.h"
#include "render/gd/ViewEffects.h"

static int failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond), ++failures; \
    } while (0)

// The calls that the driver's file names: each does nothing, but for those that main and Card take over.
template <class F> struct Nothing;
template <class R, class... A> struct Nothing<R(EPOXY_CALLSPEC*)(A...)> { static R EPOXY_CALLSPEC Call(A...) { return R(); } };
#define N(f) decltype(f) f = &Nothing<decltype(f)>::Call;
N(glActiveTexture) N(glAttachShader) N(glBindBuffer) N(glBindBufferRange) N(glBindFramebuffer) N(glBindRenderbuffer) N(glBindSampler) N(glBindTexture)
N(glBindVertexArray) N(glBlendFunc) N(glBlitFramebuffer) N(glBufferData) N(glBufferStorage) N(glBufferSubData) N(glCheckFramebufferStatus) N(glClear)
N(glClearColor) N(glClearDepth) N(glClientWaitSync) N(glColorMask) N(glCompileShader) N(glCompressedTexSubImage2D) N(glCreateProgram) N(glCreateShader)
N(glCullFace) N(glDeleteBuffers) N(glDeleteFramebuffers) N(glDeleteProgram) N(glDeleteRenderbuffers) N(glDeleteShader) N(glDeleteSync) N(glDeleteTextures)
N(glDepthFunc) N(glDepthMask) N(glDisable) N(glDisableVertexAttribArray) N(glDrawArrays) N(glDrawElementsBaseVertex) N(glEnable)
N(glEnableVertexAttribArray) N(glFenceSync) N(glFinish) N(glFramebufferRenderbuffer) N(glFramebufferTexture2D) N(glFrontFace) N(glGenBuffers)
N(glGenFramebuffers) N(glGenRenderbuffers) N(glGenSamplers) N(glGenTextures) N(glGenVertexArrays) N(glGetError) N(glGetIntegerv) N(glGetMultisamplefv)
N(glGetProgramInfoLog) N(glGetProgramiv) N(glGetShaderInfoLog) N(glGetShaderiv) N(glGetString) N(glGetUniformBlockIndex) N(glGetUniformLocation)
N(glLinkProgram) N(glMapBufferRange) N(glMinSampleShading) N(glPixelStorei) N(glReadPixels) N(glRenderbufferStorageMultisample) N(glSamplerParameteri)
N(glScissor) N(glShaderSource) N(glTexImage2D) N(glTexParameteri) N(glTexStorage2D) N(glTexSubImage2D) N(glUniform1i) N(glUniform4f) N(glUniform4fv)
N(glGetBufferSubData) N(glDeleteVertexArrays) N(glDrawElements) N(glFramebufferTextureLayer) N(glTexImage3D) N(glUniform1ui) N(glUniform2i)
N(glUniform3fv) N(glUniformMatrix4x3fv) N(glVertexAttribIPointer)
N(glUniformBlockBinding) N(glFlushMappedBufferRange) N(glUnmapBuffer) N(glUseProgram) N(glVertexAttrib2f) N(glVertexAttrib4f) N(glVertexAttribPointer) N(glViewport)
N(glBlendFuncSeparate) N(glBlendColor) N(glDeleteSamplers) N(glGetTexLevelParameteriv) N(glTexImage2DMultisample) N(glUniform1f)
int epoxy_gl_version() { return 41; }

namespace {
struct Card {
    GLuint next = 0, draw = 0, read = 0, renderbuffer = 0, readFrom = 0;
    std::set<GLuint> framebuffers, renderbuffers;
    bool shading = false, memory = true;
    float least = 0.0f;
    GLenum error = GL_NO_ERROR;
    std::vector<GLuint> blit;   // the last one: read from, drawn to, the two rectangles, what is copied
    // buffers that stay mapped, and a card that draws only when it is waited for: the draws' bytes of the vertex buffer, and how many are done
    bool storage = false;
    std::vector<std::unique_ptr<std::uint8_t[]>> mapped;
    std::vector<std::pair<std::size_t, std::size_t>> draws;
    std::size_t done = 0, stride = 0, overwritten = 0;
} card;

void TakeOver() {
    glGenFramebuffers = [](GLsizei n, GLuint* out) { for (int i = 0; i < n; ++i) card.framebuffers.insert(out[i] = ++card.next); };
    glGenRenderbuffers = [](GLsizei n, GLuint* out) { for (int i = 0; i < n; ++i) card.renderbuffers.insert(out[i] = ++card.next); };
    glDeleteFramebuffers = [](GLsizei n, const GLuint* names) { for (int i = 0; i < n; ++i) card.framebuffers.erase(names[i]); };
    glDeleteRenderbuffers = [](GLsizei n, const GLuint* names) { for (int i = 0; i < n; ++i) card.renderbuffers.erase(names[i]); };
    glBindFramebuffer = [](GLenum target, GLuint name) {
        if (target != GL_READ_FRAMEBUFFER) card.draw = name;
        if (target != GL_DRAW_FRAMEBUFFER) card.read = name;
    };
    glBindRenderbuffer = [](GLenum, GLuint name) { card.renderbuffer = name; };
    glRenderbufferStorageMultisample = [](GLenum, GLsizei, GLenum, GLsizei, GLsizei) { if (!card.memory) card.error = GL_OUT_OF_MEMORY; };
    glTexStorage2D = [](GLenum, GLsizei, GLenum, GLsizei, GLsizei) { if (!card.memory) card.error = GL_OUT_OF_MEMORY; };
    glCheckFramebufferStatus = [](GLenum) -> GLenum { return card.memory ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT; };
    glGetIntegerv = [](GLenum what, GLint* out) { *out = what == GL_SAMPLES ? 4 : 256; };
    glGetError = []() -> GLenum { return std::exchange(card.error, GLenum(GL_NO_ERROR)); };
    glEnable = [](GLenum what) { if (what == GL_SAMPLE_SHADING) card.shading = true; };
    glDisable = [](GLenum what) { if (what == GL_SAMPLE_SHADING) card.shading = false; };
    glMinSampleShading = [](GLfloat least) { card.least = least; };
    glBlitFramebuffer = [](GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield mask, GLenum) {
        card.blit = {card.read, card.draw, GLuint(a), GLuint(b), GLuint(c), GLuint(d), GLuint(e), GLuint(f), GLuint(g), GLuint(h), mask};
    };
    glReadPixels = [](GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*) { card.readFrom = card.read; };
    glGetProgramiv = [](GLuint, GLenum, GLint* out) { *out = GL_TRUE; };
    glMapBufferRange = [](GLenum, GLintptr, GLsizeiptr bytes, GLbitfield) -> void* { return card.mapped.emplace_back(new std::uint8_t[std::size_t(bytes)]).get(); };
    glVertexAttribPointer = [](GLuint, GLint, GLenum, GLboolean, GLsizei stride, const void*) { card.stride = std::size_t(stride); };
    glDrawArrays = [](GLenum, GLint first, GLsizei count) {
        const std::size_t from = std::size_t(first) * card.stride, to = from + std::size_t(count) * card.stride;
        for (std::size_t i = card.done; i < card.draws.size(); ++i) card.overwritten += from < card.draws[i].second && card.draws[i].first < to;
        card.draws.emplace_back(from, to);
    };
    glFenceSync = [](GLenum, GLbitfield) { return reinterpret_cast<GLsync>(card.draws.size() + 1); };   // behind the draws so far
    glClientWaitSync = [](GLsync fence, GLbitfield, GLuint64) -> GLenum {
        card.done = std::max(card.done, reinterpret_cast<std::size_t>(fence) - 1);
        return GL_CONDITION_SATISFIED;
    };
}
}  // namespace
bool epoxy_has_gl_extension(const char* name) { return card.storage && std::string(name) == "GL_ARB_buffer_storage"; }

int main() {
    platform::MarkMainThread();
    TakeOver();
    const std::unique_ptr<gd::cGLGDriver> driver = gd::cGLGDriver::Create(64, 48);
    CHECK(driver != nullptr);
    if (!driver) return 1;
    driver->Clear(gd::kClearColor);
    const GLuint frame = card.draw;
    const std::set<GLuint> framebuffers = card.framebuffers;
    std::vector<std::uint8_t> pixels;
    std::uint32_t width = 0, height = 0;
    const auto asBefore = [&] {   // the frame's own is drawn to and read from, and nothing is left of the other
        const bool bound = card.draw == frame && card.read == frame && card.renderbuffer == 0 && !card.shading && card.least == 0.0f;
        driver->Clear(gd::kClearColor);
        return bound && card.draw == frame && driver->ReadBack(pixels, width, height) && card.readFrom == frame && card.framebuffers == framebuffers && card.renderbuffers.empty();
    };
    CHECK(frame != 0 && asBefore());
    float places[4][2] = {};
    card.memory = false;
    CHECK(!driver->BeginFourSamples(places) && !driver->ResolveFourSamples());
    CHECK(asBefore());
    card.memory = true;
    CHECK(driver->BeginFourSamples(places) && card.shading && card.least == 1.0f && card.renderbuffers.size() == 2);
    driver->Clear(gd::kClearColor);
    const GLuint samples = card.draw;
    CHECK(samples != frame && driver->ResolveFourSamples() && driver->ReadBack(pixels, width, height));
    CHECK(card.readFrom == frame && card.draw == samples);   // read where the four are one, and drawn on where they are not
    CHECK((card.blit == std::vector<GLuint>{samples, frame, 0, 0, 64, 48, 0, 0, 64, 48, GL_COLOR_BUFFER_BIT}));   // the four made one: all of the picture, only its colour
    driver->EndFourSamples();
    CHECK(asBefore());
    void* extension = nullptr;
    CHECK(driver->Punt(0x669565fe, &extension) && extension);
    auto& store = *static_cast<gd::IBackingStore*>(extension);
    CHECK(store.Create(64, 48) && store.MakeSecond());
    const std::set<GLuint> two = card.framebuffers;
    card.memory = false;
    CHECK(!store.MakeSecond(1, false) && card.error == GL_NO_ERROR && card.framebuffers == two && card.draw == frame && card.read == frame);
    CHECK(!store.Create(64, 48) && !store.Exists() && card.error == GL_NO_ERROR && card.framebuffers == framebuffers && card.draw == frame);   // nor for the stored one
    card.memory = true;
    CHECK(store.Create(64, 48) && store.MakeSecond() && card.framebuffers.size() == two.size());
    const auto shown = [&] { return store.RestoreToFrame(0, 0, 64, 48, 0, 0), card.blit[0]; };
    const GLuint stored = shown();
    CHECK(store.MakeSecond(1, false) && store.MakeSecond(4, false) && card.framebuffers.size() == two.size() + 2 && card.draw == frame && shown() == stored);
    store.ExchangeSecond(4);
    const GLuint fourth = shown();
    store.ExchangeSecond(4), store.ExchangeSecond(1);
    CHECK(fourth != stored && shown() != stored && shown() != fourth);
    // Anti-aliasing: the city is drawn into the scene, which the store goes by, and the frame gets it at the end. What was kept beside the store is gone.
    CHECK(!driver->ApplyAntiAliasing() && driver->Samples() == 1);
    gd::SetViewEffectSettings({.antiAliasing = true});
    CHECK(!driver->ApplyAntiAliasing());   // no city is on the screen
    gd::SetCityOnScreen(true);
    CHECK(driver->ApplyAntiAliasing() && driver->Samples() == 4 && !driver->ApplyAntiAliasing());
    CHECK(card.framebuffers.size() == framebuffers.size() + 2 && card.draw == frame && !driver->BeginFourSamples(places));
    gd::IViewEffects* const view = driver->ViewEffects();
    card.blit.clear();
    store.SaveFromFrame(0, 0, 64, 48, 0, 0);
    CHECK(card.blit.empty());   // between two scenes there is nothing to copy
    view->BeginScene();
    driver->Clear(gd::kClearColor);
    const GLuint scene = card.draw;
    CHECK(scene != frame && store.MakeSecond() && card.draw == scene && shown() != frame && card.blit[1] == scene);
    view->ApplyToView(0, 0, 0, 0, nullptr);
    CHECK(card.blit[0] == scene && card.blit[1] == frame && card.draw == frame);
    gd::SetCityOnScreen(false);
    CHECK(driver->ApplyAntiAliasing() && driver->Samples() == 1);
    store.Destroy();
    CHECK(asBefore());
    // draws of many sizes, three times round the vertex buffer of 64 MB
    card.storage = true;
    const std::unique_ptr<gd::cGLGDriver> streams = gd::cGLGDriver::Create(64, 48);
    CHECK(streams != nullptr && card.mapped.size() == 3);
    const std::vector<std::uint8_t> vertices(500000 * 24);   // a position, a colour and a texture place each: 24 bytes do not divide a quarter
    for (int i = 0; i < 30; ++i) {
        streams->InterleavedArrays(gd::vf::V3F_C4UB_T2F, 0, vertices.data());
        streams->DrawArrays(gd::prim::Triangles, 0, 99999 + i * 7 % 5 * 99999);
    }
    CHECK(card.draws.size() == 30 && card.done > 0 && card.overwritten == 0);
    if (failures == 0) std::puts("gd_foursamples: all passed");
    return failures != 0;
}
