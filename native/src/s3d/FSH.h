// FSH texture container (resource type 0x7ab50e44), read like cS3DShapeFile (0x10046d322..0x10046d7ea):
//   "SHPI", u32 file size, u32 entry count, u32 directory id, then entries { char tag[4]; u32 offset }.
//   Each frame: u8 code, u24 offset of the next attachment (0 = none), s16 width, s16 height, u32 misc
//   (top nibble = mip count - 1, low 12 bits = x centre) followed by pixel data.
// Codes: 0x60 DXT1, 0x61 DXT3, 0x62 DXT5, 0x78 RGB565, 0x7d ARGB8888, 0x7e ARGB1555, 0x7f RGB888,
//        0x6d ARGB4444, 0x7b 8-bit paletted (palette attachment).
#pragma once
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace s3d {

struct FshFrameInfo {
    std::uint32_t code = 0;
    std::int32_t width = 0, height = 0;
    std::uint32_t tag = 0;                // directory entry name
    std::uint32_t mipCount = 0;           // levels after the first
    std::int32_t centerX = 0;
    const std::uint8_t* pixels = nullptr; // frame + 0x10
    const std::uint8_t* attachment = nullptr;   // GetCurrentFrameInfo only: the palette-type attachment found for an 8-bit frame
};

struct FshLevel {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;   // RGBA8, R first
};

class FshFile {
public:
    bool Open(const std::uint8_t* data, std::size_t size);     // copies the buffer
    std::uint32_t FrameCount() const { return entryCount_; }
    std::uint32_t GetNumFrames() const { return entryCount_; }                // cS3DShapeFile::GetNumFrames @ 0x10046d3b0
    // @ 0x10046d4fc: makes `index` the current frame and, for 8-bit paletted frames (code 0x7a/0x7b), finds the first
    // attachment of a palette type (codes 0x24, 0x29, 0x2a, 0x2d) along the chain. False only for an index past the end.
    bool SetCurrentFrameByIndex(std::uint32_t index);
    // @ 0x10046d72c: the current frame as GetFrame reports it, plus the attachment found above (null if none).
    bool GetCurrentFrameInfo(FshFrameInfo& info) const;
    bool GetFrame(std::uint32_t index, FshFrameInfo& info) const;
    // Decode a frame's top mip level to tightly packed RGBA8 (R first). False for unsupported codes.
    bool DecodeRgba8(std::uint32_t index, std::vector<std::uint8_t>& rgba, int& width, int& height) const {
        return DecodeRgba8Level(index, 0, rgba, width, height);
    }
    // Decode mip level `level` (0..mipCount) the way cS3DFSHTextureFactory::SerialRead (0x10046638e) finds it: each level
    // starts at the previous one plus its byte size rounded up to 16, and a dimension halves only while it is above the
    // format's minimum (4 for DXT, 1 otherwise). The size reported is max(1, size >> level), what SetBindingImageData
    // (0x10030724e) uploads; a DXT level below 4x4 is its 4x4 block's top-left corner. False past the data or the count.
    bool DecodeRgba8Level(std::uint32_t index, std::uint32_t level, std::vector<std::uint8_t>& rgba, int& width, int& height) const;
    // Levels 0..mipCount of a frame; stops at the first level that does not decode. False when level 0 does not.
    bool DecodeRgba8Levels(std::uint32_t index, std::vector<FshLevel>& levels) const;

private:
    static bool DecodeStored(std::uint32_t code, const std::uint8_t* p, int width, int height, std::vector<std::uint8_t>& rgba);
    std::vector<std::uint8_t> data_;
    std::uint32_t entryCount_ = 0;
    std::uint32_t current_ = 0xffffffffu;      // +0x18
    std::size_t attachment_ = 0;               // +0x20 (offset into data_; 0 = none)
};

// bytes per pixel x 2 of a frame code (cS3DShapeFile::PixelWidthMul2): 1 = DXT1 (4 bpp), 2 = 8 bpp, 4 = 16 bpp,
// 6 = 24 bpp, 8 = 32 bpp, 0 = unsupported
std::uint32_t PixelWidthMul2(std::uint32_t code);

// A frame's decoded levels as one ARGB8888 driver texture with levels.size() mip levels (the binding factory's
// CreateNewBinding + SetBindingImageData): swaps each level to BGRA in place, creates the texture unless `id` is given
// (an existing texture is re-uploaded, as a re-tint does) and uploads every level. `Driver` is gd::cIGZGDriver or a test
// double with the same two calls. Returns the texture id (0 when there are no levels).
template <class Driver>
std::uint32_t UploadRgba8Levels(Driver& driver, std::vector<FshLevel>& levels, std::uint32_t id = 0) {
    if (levels.empty()) return id;
    for (FshLevel& l : levels)
        for (std::size_t p = 0; p + 3 < l.rgba.size(); p += 4) std::swap(l.rgba[p], l.rgba[p + 2]);   // RGBA -> BGRA
    // the buffer cache's calling convention (gz/BufferSimGLCache.cpp): internal format 4 = 32-bit, upload format 3, type 1
    if (id == 0)
        id = driver.CreateTexture(4, static_cast<std::uint32_t>(levels[0].width), static_cast<std::uint32_t>(levels[0].height),
                                  static_cast<std::uint32_t>(levels.size()), 1);
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const auto w = static_cast<std::uint32_t>(levels[i].width), h = static_cast<std::uint32_t>(levels[i].height);
        driver.LoadTextureLevel(id, static_cast<std::uint32_t>(i), 0, 0, w, h, 3, 1, w, levels[i].rgba.data());
    }
    return id;
}

void DecodeDxt1(const std::uint8_t* src, int w, int h, std::uint8_t* rgba);
void DecodeDxt3(const std::uint8_t* src, int w, int h, std::uint8_t* rgba);
void DecodeDxt5(const std::uint8_t* src, int w, int h, std::uint8_t* rgba);

}  // namespace s3d
