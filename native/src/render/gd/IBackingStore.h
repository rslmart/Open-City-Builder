// IBackingStore — the Metal driver service that replaces cSC43DRender's raw OpenGL framebuffer object (the "backing store" of
// the city view: a colour + depth copy of the last fully drawn static scene). Rectangles are in pixels with the origin at the
// top-left of the frame; source and destination blocks have the same size. Colour and depth are both copied, unfiltered.
// The frame is the persistent render target of the driver (contents survive between frames).
#pragma once
#include <cstdint>

namespace gd {

class IBackingStore {
public:
    virtual ~IBackingStore() = default;
    virtual bool Create(std::uint32_t width, std::uint32_t height) = 0;   // false when the storage cannot be made
    virtual void Destroy() = 0;
    virtual bool Exists() const = 0;
    // frame -> store
    virtual void SaveFromFrame(int srcX, int srcY, int width, int height, int dstX, int dstY) = 0;
    // store -> frame
    virtual void RestoreToFrame(int srcX, int srcY, int width, int height, int dstX, int dstY) = 0;
    // Port: store -> frame with the whole store moved by (moveX, moveY) FRAME pixels (top-left origin). A frame drawn finer than
    // the renderer's logical viewport (a UI scale other than 1) scrolls by whole frame pixels, which are not whole logical pixels;
    // the logical rectangles above round each edge on their own and the stored picture drifts from the camera. Drivers that do
    // not answer keep the logical path.
    virtual bool MovesByFramePixels() const { return false; }
    virtual void RestoreMovedByFramePixels(int moveX, int moveY) { (void)moveX; (void)moveY; }
    // Port: more pictures beside the stored one, by number. 0 is for what is made ready over several frames, the others are kept. MakeSecond makes
    // one if it is not there, and copies the stored one into it (copies); false: there is no room, or this driver has none. Exchange: it and the
    // stored one change places. Destroy ends all. CanMakeSecond asks for nothing but that: whether it is worth trying.
    static constexpr int kSeconds = 5;
    virtual bool CanMakeSecond() const { return false; }
    virtual bool MakeSecond(int number = 0, bool copies = true) { (void)number; (void)copies; return false; }
    virtual void ExchangeSecond(int number = 0) { (void)number; }
    virtual void DropSecond(int number = 0) { (void)number; }
};

}  // namespace gd
