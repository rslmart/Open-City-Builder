// When a cached texture of the models, networks and lots goes (app/NativeModelMaker.cpp, ReleaseUnusedTextures). The original counts the
// bindings: the last release deletes the texture (Windows 0x008090e0 -> 0x0080a4d0), a network texture is released by the first draw in
// another zoom (0x0061c5f0), and a free pool of 2 to 8 MB softens it (texBindMaxFree). Port: a short time takes the pool's place, so
// that a zoom or a turn and back loads nothing again.
#pragma once

namespace native {

struct TextureHold {
    static constexpr double kKeptMs = 5000.0;
    static constexpr int kByUses = -1;
    int uses = 0;          // the city's: material layers of model resources, lot cells, shadows, the texture this is the lit twin of
    int zoom = kByUses;    // a network texture: the view's zoom when it was last looked up; it stays while that is the zoom
    bool pinned = false;   // its number was given away: it stays for the process
    double since = 0.0;    // when it was last found in use

    bool Gone(bool named, int viewZoom, double now) {   // named: by a record of the drawing
        if (!pinned && uses <= 0 && !named && (zoom == kByUses || zoom != viewZoom)) return now - since >= kKeptMs;
        since = now;
        return false;
    }
};

}  // namespace native
