// The image codecs behind cGZGimexReader / cGZGimexWriter. The original links EA's Gimex library; that library is
// third-party code outside the specs (gimex.md: "FreeCity4 uses its own decoders and encoders for the formats it
// needs"), so the port answers the IGimexLibrary calls with libpng for PNG, the system's libjpeg(-turbo) for JPEG, a
// small reader / writer for BMP, and readers for Targa and GIF that follow the Windows library's.
//
// Pixels cross the seam as Gimex frames, rows top down, the row pitch given by the caller: 32-bit little-endian A8R8G8B8
// dwords (bytes B, G, R, A), or, for an 8-bit picture (a gray or palette PNG, a gray JPEG, an 8-bit BMP), one palette index a pixel with
// the palette (bytes B, G, R, 0) in the frame description, as the factory's 8-bit translations expect (a gray picture's
// palette is the identity, so an 8-bit gray buffer gets the gray values: the region height picture). The save description's alpha bits (+0x438) decide whether a PNG keeps its alpha;
// its quality (+0x430: the animation recorder and the picture view ask 100, the snapshot 10-100) is the JPEG quality.
#include "app/NativeGimex.h"

#include <png.h>

#include <csetjmp>
#include <cstdio>   // jpeglib.h needs FILE first
#include <jpeglib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "gz/Buffer.h"
#include "gz/GimexReaderWriter.h"
#include "gz/cIGZFile.h"
#include "rz/COMDirectors.h"

namespace native {
namespace {

enum Module : int { kNone = 0, kPng = kGimexModulePng, kBmp = kGimexModuleBmp, kJpg = kGimexModuleJpg, kTga = kGimexModuleTga, kGif = kGimexModuleGif };

bool ReadAll(cIGZFile* file, std::vector<std::uint8_t>& out) {
    if (!file || !file->IsOpen()) return false;
    const std::uint32_t length = file->Length();
    if (length == 0xffffffffu || length == 0) return false;
    out.resize(length);
    file->SeekToBegin();
    return file->Read(out.data(), length);
}

// What a stream holds: a decoded image (reading) or the file to write.
struct Stream {
    int module = kNone;
    int width = 0, height = 0;
    int bits = 32;                    // 32, or 8 for an indexed frame
    std::vector<std::uint8_t> bgra;   // decoded, top down, width * bits / 8 per row
    std::uint8_t palette[0x400] = {}; // an 8-bit frame's palette: B, G, R, 0 per entry
    cIGZFile* output = nullptr;
    bool wrote = false;
};

// The factory and the buffers count a frame's bytes in 32 bits (cGZGimexFactory::LoadWithReader): a picture whose pixels do
// not fit that count is refused before anything is allocated for it.
bool FrameFits(std::uint64_t width, std::uint64_t height, std::uint64_t bytesPerPixel) {
    return width != 0 && height != 0 && width <= 0x7fffffffu && height <= 0x7fffffffu / bytesPerPixel / width;
}

std::uint32_t Le32(const std::uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
std::uint16_t Le16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }

bool DecodePng(const std::vector<std::uint8_t>& data, Stream& s) {
    png_image image;
    std::memset(&image, 0, sizeof image);
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, data.data(), data.size())) return false;
    if (!FrameFits(image.width, image.height, 4)) {
        png_image_free(&image);
        return false;
    }
    s.width = static_cast<int>(image.width);
    s.height = static_cast<int>(image.height);
    const png_uint_32 source = image.format;
    if (source & PNG_FORMAT_FLAG_COLORMAP) {   // a palette picture: its indices and its colors
        image.format = PNG_FORMAT_BGRA_COLORMAP;
        std::vector<std::uint8_t> colormap(PNG_IMAGE_COLORMAP_SIZE(image));
        s.bits = 8;
        s.bgra.resize(PNG_IMAGE_SIZE(image));
        if (!png_image_finish_read(&image, nullptr, s.bgra.data(), 0, colormap.data())) {
            png_image_free(&image);
            return false;
        }
        for (png_uint_32 i = 0; i < image.colormap_entries && i < 256; ++i) std::memcpy(&s.palette[i * 4], &colormap[i * 4], 3);
        return true;
    }
    if ((source & ~PNG_FORMAT_FLAG_LINEAR) == PNG_FORMAT_GRAY) {   // gray without alpha: the values themselves
        for (int i = 0; i < 256; ++i) std::memset(&s.palette[i * 4], i, 3);
        s.bits = 8;
        if (source & PNG_FORMAT_FLAG_LINEAR) {   // 16-bit gray: the high byte of each sample (no gamma change)
            image.format = PNG_FORMAT_LINEAR_Y;
            std::vector<std::uint16_t> wide(PNG_IMAGE_SIZE(image) / 2);
            if (!png_image_finish_read(&image, nullptr, wide.data(), 0, nullptr)) {
                png_image_free(&image);
                return false;
            }
            s.bgra.resize(wide.size());
            for (std::size_t i = 0; i < wide.size(); ++i) s.bgra[i] = static_cast<std::uint8_t>(wide[i] >> 8);
            return true;
        }
        image.format = PNG_FORMAT_GRAY;
    } else {
        image.format = PNG_FORMAT_BGRA;
    }
    s.bgra.resize(PNG_IMAGE_SIZE(image));
    if (!png_image_finish_read(&image, nullptr, s.bgra.data(), 0, nullptr)) {
        png_image_free(&image);
        return false;
    }
    return true;
}

// Uncompressed BMP: 8-bit (palette), 24-bit and 32-bit, bottom-up or top-down.
bool DecodeBmp(const std::vector<std::uint8_t>& data, Stream& s) {
    if (data.size() < 54 || data[0] != 'B' || data[1] != 'M') return false;
    const std::uint32_t offset = Le32(&data[10]);
    const std::uint32_t headerSize = Le32(&data[14]);
    const std::int32_t width = static_cast<std::int32_t>(Le32(&data[18]));
    std::int32_t height = static_cast<std::int32_t>(Le32(&data[22]));
    const std::uint16_t bits = Le16(&data[28]);
    const std::uint32_t compression = Le32(&data[30]);
    if (width <= 0 || height == 0 || height == INT32_MIN || (compression != 0 && compression != 3) || (bits != 8 && bits != 24 && bits != 32)) return false;
    const bool topDown = height < 0;
    if (topDown) height = -height;
    if (!FrameFits(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 4)) return false;
    const std::uint64_t pitch = (static_cast<std::uint64_t>(width) * bits / 8 + 3) & ~std::uint64_t{3};
    if (offset + pitch * static_cast<std::uint64_t>(height) > data.size()) return false;
    std::uint32_t colors = Le32(&data[46]);
    if (colors == 0 || colors > 256) colors = 256;
    // the palette follows the header: its place is checked in 64 bits, before anything points at it
    const std::uint64_t paletteAt = 14 + static_cast<std::uint64_t>(headerSize);
    if (bits == 8 && paletteAt + colors * 4 > data.size()) return false;
    s.width = width;
    s.height = height;
    if (bits == 8) {   // an indexed frame with the file's palette
        s.bits = 8;
        const std::uint8_t* palette = data.data() + paletteAt;
        for (std::uint32_t i = 0; i < colors; ++i) std::memcpy(&s.palette[i * 4], palette + i * 4, 3);
        s.bgra.assign(static_cast<std::size_t>(width) * height, 0);
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* row = data.data() + offset + pitch * static_cast<std::size_t>(topDown ? y : height - 1 - y);
            std::uint8_t* out = s.bgra.data() + static_cast<std::size_t>(y) * width;
            for (int x = 0; x < width; ++x) out[x] = row[x] < colors ? row[x] : 0;
        }
        return true;
    }
    s.bgra.assign(static_cast<std::size_t>(width) * height * 4, 0);
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = data.data() + offset + pitch * static_cast<std::size_t>(topDown ? y : height - 1 - y);
        std::uint8_t* out = s.bgra.data() + static_cast<std::size_t>(y) * width * 4;
        for (int x = 0; x < width; ++x, out += 4) {
            if (bits == 24) {
                std::memcpy(out, row + x * 3, 3);
                out[3] = 0xff;
            } else {
                std::memcpy(out, row + x * 4, 4);
                out[3] = 0xff;   // BI_RGB 32-bit: the fourth byte is unused
            }
        }
    }
    return true;
}

// ---- Targa (the Windows library's "Targa" module: is 0x00a09be0, info 0x00a09d80, read 0x00a0a4a0, a row 0x00a0a600) ----

// How well the 18-byte header looks like a Targa file's: 0 when the color map type, the image type (1-3, 9-11) or the pixel
// size (8, 15, 16, 24, 32) is not one the module reads, 60 when they are, 100 when the sizes are in its usual range too.
int TgaScore(const std::uint8_t* h) {
    const std::uint8_t type = h[2], bits = h[16];
    if (h[1] >= 2 || type == 0 || !(type < 4 || (type > 8 && type < 12))) return 0;
    if (bits != 8 && bits != 15 && bits != 16 && bits != 24 && bits != 32) return 0;
    const std::uint16_t width = Le16(h + 12), height = Le16(h + 14);
    if (width == 0 || width > 0x1000 || height == 0 || height > 0x800) return 60;
    if (Le16(h + 3) >= 0x100 || Le16(h + 5) > 0x100 || h[7] > 0x20 || Le16(h + 8) > 0x1000 || Le16(h + 10) > 0x800) return 60;
    return 100;
}

// A 15- or 16-bit pixel (5 bits a channel) widened to bytes B, G, R, A: the top bit is the alpha when the file has one.
void Tga16(const std::uint8_t* p, bool alpha, std::uint8_t* out) {
    const std::uint32_t v = Le16(p);
    out[0] = static_cast<std::uint8_t>((v & 0x1f) * 0xff / 0x1f);
    out[1] = static_cast<std::uint8_t>(((v >> 5) & 0x1f) * 0xff / 0x1f);
    out[2] = static_cast<std::uint8_t>(((v >> 10) & 0x1f) * 0xff / 0x1f);
    out[3] = !alpha || (v & 0x8000) ? 0xff : 0;
}

// 8-bit pictures (gray, or with a color map of 15, 16, 24 or 32 bits an entry) become an indexed frame, the others a 32-bit
// one; raw or run-length packed (the image type's bit 8), rows bottom up unless the descriptor's bit 0x20 says top down,
// pixels right to left with its bit 0x10. Every row starts at a packet of its own, as the original reads it.
bool DecodeTga(const std::vector<std::uint8_t>& data, Stream& s) {
    if (data.size() < 18) return false;
    const std::uint8_t* h = data.data();
    const std::uint32_t idLength = h[0], mapType = h[1], type = h[2], mapFirst = Le16(h + 3), mapLength = Le16(h + 5), mapBits = h[7];
    const std::uint32_t width = Le16(h + 12), height = Le16(h + 14), descriptor = h[17];
    std::uint32_t bits = h[16];
    if (bits == 0) bits = 8;
    if (bits != 8 && bits != 15 && bits != 16 && bits != 24 && bits != 32) return false;
    if (!FrameFits(width, height, 4)) return false;
    const bool alpha = (descriptor & 0xf) == 1;   // a color map entry of 15 or 16 bits has an alpha bit when the descriptor says one
    std::size_t at = 18 + idLength;
    if (at > data.size()) return false;
    s.width = static_cast<int>(width);
    s.height = static_cast<int>(height);
    if (bits == 8) {
        s.bits = 8;
        if (mapType == 0) {   // gray
            for (int i = 0; i < 256; ++i) {
                std::memset(&s.palette[i * 4], i, 3);
                s.palette[i * 4 + 3] = 0xff;
            }
        } else {
            const std::size_t entry = (mapBits + 7) >> 3;
            if (at + entry * mapLength > data.size()) return false;
            for (std::uint32_t i = 0; i < mapLength && mapFirst + i < 256; ++i) {
                const std::uint8_t* in = &data[at + entry * i];
                std::uint8_t* out = &s.palette[(mapFirst + i) * 4];
                if (mapBits == 32) std::memcpy(out, in, 4);
                else if (mapBits == 24) std::memcpy(out, in, 3), out[3] = 0xff;
                else if (mapBits == 15 || mapBits == 16) Tga16(in, alpha, out);
            }
            at += entry * mapLength;
        }
    } else {
        s.bits = 32;
        if (mapType != 0) at += ((mapBits + 7) >> 3) * static_cast<std::size_t>(mapLength);   // a color map the pixels do not use
        if (at > data.size()) return false;
    }
    const std::size_t in = (bits + 7) >> 3, out = static_cast<std::size_t>(s.bits / 8);
    s.bgra.assign(static_cast<std::size_t>(width) * height * out, 0);
    const auto pixel = [&](const std::uint8_t* from, std::uint8_t* to) {
        if (bits == 8) *to = *from;
        else if (bits == 24) std::memcpy(to, from, 3), to[3] = 0xff;
        else if (bits == 32) std::memcpy(to, from, 4);
        else Tga16(from, false, to);   // a 15- or 16-bit picture reads opaque; only a color map's entries keep the bit
    };
    const bool packed = (type & 8) != 0;
    for (std::uint32_t y = 0; y < height; ++y) {
        std::uint8_t* row = s.bgra.data() + static_cast<std::size_t>((descriptor & 0x20) ? y : height - 1 - y) * width * out;
        if (!packed) {
            if (at + in * width > data.size()) return false;
            for (std::uint32_t x = 0; x < width; ++x) pixel(&data[at + in * x], row + out * x);
            at += in * width;
        } else {
            for (std::uint32_t x = 0; x < width;) {
                if (at >= data.size()) return false;
                const std::uint32_t head = data[at++], count = (head & 0x7f) + 1;
                const std::size_t bytes = (head & 0x80) ? in : in * count;
                if (at + bytes > data.size()) return false;
                for (std::uint32_t i = 0; i < count && x + i < width; ++i) pixel(&data[at + ((head & 0x80) ? 0 : in * i)], row + out * (x + i));
                at += bytes;
                x += count;
            }
        }
        if (descriptor & 0x10)
            for (std::uint32_t a = 0, b = width - 1; a < b; ++a, --b)
                for (std::size_t k = 0; k < out; ++k) std::swap(row[a * out + k], row[b * out + k]);
    }
    return true;
}

// ---- GIF (the Windows library's "Compuserve GIF" module: is 0x00a08160, the file walk 0x00a07d30, info 0x00a08270,
// an image 0x00a07be0, the LZW codes 0x00a076b0) ----

// The picture is the logical screen as an indexed frame with the global color table (gray without one): filled with the
// transparent index (the background index when the file names none), then the first image drawn into it. An image that
// reaches past the screen is moved back inside (one larger than the screen fails); pixels of the transparent index are left
// as they are; a local color table is read and not used. The file is walked to its trailer, and anything it cannot follow
// (a block of an unknown kind, data cut short) fails the picture.
bool DecodeGif(const std::vector<std::uint8_t>& data, Stream& s) {
    if (data.size() < 13 || (std::memcmp(data.data(), "GIF87a", 6) != 0 && std::memcmp(data.data(), "GIF89a", 6) != 0)) return false;
    const std::size_t size = data.size();
    const int screenWidth = Le16(&data[6]), screenHeight = Le16(&data[8]);
    const std::uint8_t screenFlags = data[10], background = data[11];
    const int colorBits = (screenFlags & 7) + 1;
    std::size_t at = 13;
    const std::uint8_t* table = nullptr;
    if (screenFlags & 0x80) {
        if (at + (std::size_t{3} << colorBits) > size) return false;
        table = &data[at];
        at += std::size_t{3} << colorBits;
    }
    if (!FrameFits(static_cast<std::uint32_t>(screenWidth), static_cast<std::uint32_t>(screenHeight), 4)) return false;
    // the data sub-blocks that follow `at`, skipped up to and with their terminator
    const auto skipBlocks = [&]() {
        for (;;) {
            if (at >= size) return false;
            const std::size_t length = data[at++];
            if (length == 0) return true;
            if (at + length > size) return false;
            at += length;
        }
    };
    int transparent = -1, images = 0;
    for (;;) {
        if (at >= size) return false;
        const std::uint8_t kind = data[at++];
        if (kind == ';') break;
        if (kind == '!') {   // an extension; the graphic control one (0xf9) may name the transparent index
            if (at + 2 > size) return false;
            const std::uint8_t label = data[at], length = data[at + 1];
            if (label == 0xf9 && length >= 4) {
                if (at + 2 + length > size) return false;
                if (data[at + 2] & 1) transparent = data[at + 5];
            }
            ++at;
            if (!skipBlocks()) return false;
            continue;
        }
        if (kind != ',' || at + 9 > size) return false;
        int left = Le16(&data[at]), top = Le16(&data[at + 2]);
        const int width = Le16(&data[at + 4]), height = Le16(&data[at + 6]);
        const std::uint8_t flags = data[at + 8];
        at += 9;
        if (flags & 0x80) at += std::size_t{3} << ((flags & 7) + 1);
        if (at >= size) return false;
        const int codeSize = data[at++];
        if (images++ != 0) {   // only the first image is the picture
            if (!skipBlocks()) return false;
            continue;
        }
        s.bits = 8;
        s.width = screenWidth;
        s.height = screenHeight;
        s.bgra.assign(static_cast<std::size_t>(screenWidth) * screenHeight, static_cast<std::uint8_t>(transparent < 0 ? background : transparent));
        if (screenHeight < top + height) top = screenHeight - height;
        if (screenWidth < left + width) left = screenWidth - width;
        if (top < 0 || left < 0 || codeSize < 1 || codeSize > 11) return false;
        // the LZW codes, least significant bit first, out of the sub-blocks
        std::size_t blockLeft = 0;
        std::uint32_t hold = 0;
        int held = 0;
        const int clear = 1 << codeSize, end = clear + 1;
        int codeBits = codeSize + 1, next = clear + 2, previous = -1;
        std::vector<std::uint16_t> prefix(4096);
        std::vector<std::uint8_t> suffix(4096), stack;
        const auto firstOf = [&](int code) {
            while (code > clear) code = prefix[static_cast<std::size_t>(code)];
            return static_cast<std::uint8_t>(code);
        };
        bool ended = false;
        const auto row = [&](std::uint8_t* out, int count) {
            int x = 0;
            const auto drain = [&] {
                for (; !stack.empty() && x < count; ++x, stack.pop_back())
                    if (stack.back() != transparent) out[x] = stack.back();
            };
            drain();
            while (x < count && !ended) {
                while (held < codeBits) {
                    if (blockLeft == 0) {
                        if (at >= size || data[at] == 0 || at + 1 + data[at] > size) return false;
                        blockLeft = data[at++];
                    }
                    hold |= static_cast<std::uint32_t>(data[at++]) << held;
                    held += 8;
                    --blockLeft;
                }
                const int code = static_cast<int>(hold & ((1u << codeBits) - 1));
                hold >>= codeBits;
                held -= codeBits;
                if (code == end) {
                    ended = true;
                    break;
                }
                if (code == clear) {
                    codeBits = codeSize + 1;
                    next = clear + 2;
                    previous = -1;
                    continue;
                }
                // the string of this code: its own, or for the code about to be made the one before it and that one's first
                // index again. The first code after a clear is an index by itself.
                if (code > next || (code == next && previous < 0) || (previous < 0 && code > clear)) return false;
                const std::uint8_t first = firstOf(code == next ? previous : code);
                if (code == next) stack.push_back(first);
                for (int walk = code == next ? previous : code;; walk = prefix[static_cast<std::size_t>(walk)]) {
                    if (walk <= clear) {
                        stack.push_back(static_cast<std::uint8_t>(walk));
                        break;
                    }
                    stack.push_back(suffix[static_cast<std::size_t>(walk)]);
                }
                if (previous >= 0 && next < 4096) {   // the code before it, with this string's first index, is the next entry
                    prefix[static_cast<std::size_t>(next)] = static_cast<std::uint16_t>(previous);
                    suffix[static_cast<std::size_t>(next)] = first;
                    if (++next == (1 << codeBits) && codeBits < 12) ++codeBits;
                }
                previous = code;
                drain();
            }
            return true;
        };
        // Rows in file order, or the four interlaced passes as the original walks them (0x00a07c84): a pass ends at the image's
        // height and the next one starts at half of its step. For an image of two to four rows that start, row 4, is below the
        // image, and on a screen of that few rows it is below the picture too: the original writes that row past the picture's
        // memory. Here its pixels are read and dropped.
        int y = top, step = 8;
        std::vector<std::uint8_t> dropped;
        for (int line = 0; line < height; ++line) {
            std::uint8_t* out = nullptr;
            if (y < screenHeight) {
                out = s.bgra.data() + static_cast<std::size_t>(y) * screenWidth + left;
            } else {
                dropped.assign(static_cast<std::size_t>(width), 0);
                out = dropped.data();
            }
            if (!row(out, width)) return false;
            if (!(flags & 0x40)) {
                ++y;
            } else {
                y += step;
                if (y >= height) {
                    if ((step - 1) & y) step >>= 1;
                    y = step >> 1;
                }
            }
        }
        if (blockLeft > size - at) return false;
        at += blockLeft;
        if (!skipBlocks()) return false;
    }
    if (images == 0) return false;
    if (!table) {
        for (int i = 0; i < 256; ++i) std::memset(&s.palette[i * 4], i, 3);
    } else {
        for (int i = 0; i < (1 << colorBits); ++i) {
            s.palette[i * 4] = table[i * 3 + 2];
            s.palette[i * 4 + 1] = table[i * 3 + 1];
            s.palette[i * 4 + 2] = table[i * 3];
        }
    }
    for (int i = 0; i < (table ? 1 << colorBits : 256); ++i) s.palette[i * 4 + 3] = i == transparent ? 0 : 0xff;
    return true;
}

// libjpeg reports errors through a callback that must not return: it jumps back to the call.
struct JpegError {
    jpeg_error_mgr manager;
    std::jmp_buf jump;
};
void JpegFail(j_common_ptr info) { std::longjmp(reinterpret_cast<JpegError*>(info->err)->jump, 1); }
void JpegQuiet(j_common_ptr, int) {}   // warnings (a damaged but readable file) are not printed

// JPEG: a gray picture becomes an indexed frame with the identity palette (as a gray PNG), the rest 32-bit BGRA.
bool DecodeJpeg(const std::vector<std::uint8_t>& data, Stream& s) {
    struct State {
        jpeg_decompress_struct info;
        JpegError error;
    };
    const auto state = std::make_unique<State>();
    jpeg_decompress_struct& info = state->info;
    info.err = jpeg_std_error(&state->error.manager);
    state->error.manager.error_exit = JpegFail;
    state->error.manager.emit_message = JpegQuiet;
    if (setjmp(state->error.jump)) {
        jpeg_destroy_decompress(&info);
        return false;
    }
    jpeg_create_decompress(&info);
    jpeg_mem_src(&info, data.data(), static_cast<unsigned long>(data.size()));
    if (jpeg_read_header(&info, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&info);
        return false;
    }
    if (info.jpeg_color_space != JCS_GRAYSCALE && info.jpeg_color_space != JCS_YCbCr && info.jpeg_color_space != JCS_RGB) {
        jpeg_destroy_decompress(&info);   // CMYK / YCCK: not a picture the game writes
        return false;
    }
    if (!FrameFits(info.image_width, info.image_height, 4)) {
        jpeg_destroy_decompress(&info);
        return false;
    }
    s.bits = info.jpeg_color_space == JCS_GRAYSCALE ? 8 : 32;
    info.out_color_space = s.bits == 8 ? JCS_GRAYSCALE : JCS_EXT_BGRA;
    jpeg_start_decompress(&info);
    s.width = static_cast<int>(info.output_width);
    s.height = static_cast<int>(info.output_height);
    if (s.bits == 8)
        for (int i = 0; i < 256; ++i) std::memset(&s.palette[i * 4], i, 3);
    const std::size_t row = static_cast<std::size_t>(s.width) * static_cast<std::size_t>(s.bits / 8);
    s.bgra.assign(row * static_cast<std::size_t>(s.height), 0);
    while (info.output_scanline < info.output_height) {
        JSAMPROW line = s.bgra.data() + row * info.output_scanline;
        jpeg_read_scanlines(&info, &line, 1);
    }
    if (s.bits == 32)
        for (std::size_t i = 3; i < s.bgra.size(); i += 4) s.bgra[i] = 0xff;
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    return true;
}

// A baseline color JPEG from the 32-bit frame; quality 1-100 (0 = libjpeg's default, 75), 4:4:4 from 90 up, else 4:2:0.
bool EncodeJpeg(const Stream& s, const std::uint8_t* pixels, std::size_t pitch, std::uint32_t quality, std::vector<std::uint8_t>& out) {
    struct State {   // on the heap: what changes after setjmp must not be an automatic variable
        jpeg_compress_struct info;
        JpegError error;
        unsigned char* buffer = nullptr;
        unsigned long size = 0;
        ~State() { std::free(buffer); }
    };
    const auto state = std::make_unique<State>();
    jpeg_compress_struct& info = state->info;
    info.err = jpeg_std_error(&state->error.manager);
    state->error.manager.error_exit = JpegFail;
    state->error.manager.emit_message = JpegQuiet;
    if (setjmp(state->error.jump)) {
        jpeg_destroy_compress(&info);
        return false;
    }
    jpeg_create_compress(&info);
    jpeg_mem_dest(&info, &state->buffer, &state->size);
    info.image_width = static_cast<JDIMENSION>(s.width);
    info.image_height = static_cast<JDIMENSION>(s.height);
    info.input_components = 4;
    info.in_color_space = JCS_EXT_BGRA;
    jpeg_set_defaults(&info);
    if (quality != 0) jpeg_set_quality(&info, static_cast<int>(std::min<std::uint32_t>(quality, 100)), TRUE);
    if (quality >= 90)   // full-resolution color at the high settings (the recorder and the picture view ask 100), as common encoders do
        for (int c = 0; c < info.num_components; ++c) info.comp_info[c].h_samp_factor = info.comp_info[c].v_samp_factor = 1;
    jpeg_start_compress(&info, TRUE);
    while (info.next_scanline < info.image_height) {
        JSAMPROW line = const_cast<JSAMPROW>(pixels + pitch * info.next_scanline);
        jpeg_write_scanlines(&info, &line, 1);
    }
    jpeg_finish_compress(&info);
    out.assign(state->buffer, state->buffer + state->size);
    jpeg_destroy_compress(&info);
    return true;
}

bool EncodePng(const Stream& s, const std::uint8_t* pixels, std::size_t pitch, bool alpha, std::vector<std::uint8_t>& out) {
    png_image image;
    std::memset(&image, 0, sizeof image);
    image.version = PNG_IMAGE_VERSION;
    image.width = static_cast<png_uint_32>(s.width);
    image.height = static_cast<png_uint_32>(s.height);
    std::vector<std::uint8_t> rows;
    const void* source = pixels;
    png_int_32 stride = static_cast<png_int_32>(pitch);
    if (alpha) {
        image.format = PNG_FORMAT_BGRA;
    } else {
        image.format = PNG_FORMAT_BGR;
        rows.resize(static_cast<std::size_t>(s.width) * s.height * 3);
        for (int y = 0; y < s.height; ++y)
            for (int x = 0; x < s.width; ++x)
                std::memcpy(&rows[(static_cast<std::size_t>(y) * s.width + x) * 3], pixels + pitch * y + x * 4, 3);
        source = rows.data();
        stride = s.width * 3;
    }
    // One compression into a buffer of libpng's upper bound. Were that too small, the call fails and answers the size it needs.
    png_alloc_size_t size = PNG_IMAGE_PNG_SIZE_MAX(image);
    out.resize(size);
    if (!png_image_write_to_memory(&image, out.data(), &size, 0, source, stride, nullptr)) {
        if (size <= out.size()) return false;
        out.resize(size);
        if (!png_image_write_to_memory(&image, out.data(), &size, 0, source, stride, nullptr)) return false;
    }
    out.resize(size);
    return true;
}

void Put16(std::vector<std::uint8_t>& v, std::uint16_t x) { v.push_back(static_cast<std::uint8_t>(x)); v.push_back(static_cast<std::uint8_t>(x >> 8)); }
void Put32(std::vector<std::uint8_t>& v, std::uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(static_cast<std::uint8_t>(x >> (8 * i))); }

// A 24-bit bottom-up BMP.
void EncodeBmp(const Stream& s, const std::uint8_t* pixels, std::size_t pitch, std::vector<std::uint8_t>& out) {
    const std::size_t rowBytes = (static_cast<std::size_t>(s.width) * 3 + 3) & ~std::size_t{3};
    const std::uint32_t imageBytes = static_cast<std::uint32_t>(rowBytes * s.height);
    out.clear();
    out.push_back('B');
    out.push_back('M');
    Put32(out, 54 + imageBytes);
    Put32(out, 0);
    Put32(out, 54);
    Put32(out, 40);
    Put32(out, static_cast<std::uint32_t>(s.width));
    Put32(out, static_cast<std::uint32_t>(s.height));
    Put16(out, 1);
    Put16(out, 24);
    Put32(out, 0);
    Put32(out, imageBytes);
    Put32(out, 2835);
    Put32(out, 2835);
    Put32(out, 0);
    Put32(out, 0);
    for (int y = s.height - 1; y >= 0; --y) {
        const std::size_t start = out.size();
        for (int x = 0; x < s.width; ++x) out.insert(out.end(), pixels + pitch * y + x * 4, pixels + pitch * y + x * 4 + 3);
        out.resize(start + rowBytes, 0);
    }
}

class Codecs final : public IGimexLibrary {
public:
    int Find(const char* extension) override {
        std::string e = extension ? extension : "";
        if (!e.empty() && e[0] == '.') e.erase(0, 1);
        std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const int module = e == "png" ? kPng : e == "bmp" ? kBmp : e == "jpg" || e == "jpeg" ? kJpg : e == "gif" ? kGif
                           : e == "tga" || e == "vda" || e == "icb" || e == "vst" ? kTga : kNone;
        if (module != kNone) current_ = module;
        return module;
    }
    int Get() override { return current_; }
    void Set(int module) override { current_ = module; }
    int Is(cIGZFile* file) override {
        if (!file || !file->IsOpen()) return 0;
        const int position = file->Position();
        std::uint8_t head[18] = {};
        file->SeekToBegin();
        const bool read = file->Length() >= sizeof head && file->Read(head, sizeof head);
        file->SeekToPosition(position < 0 ? 0u : static_cast<std::uint32_t>(position));
        if (!read) return 0;
        if (current_ == kGif && (std::memcmp(head, "GIF87a", 6) == 0 || std::memcmp(head, "GIF89a", 6) == 0)) return 100;
        if (current_ == kTga) return TgaScore(head);
        if (current_ == kPng && png_sig_cmp(head, 0, 8) == 0) return 100;
        if (current_ == kBmp && head[0] == 'B' && head[1] == 'M') return 100;
        if (current_ == kJpg && head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff) return 100;
        return 0;
    }
    std::uint32_t Open(void** stream, cIGZFile* file) override {
        *stream = nullptr;
        std::vector<std::uint8_t> data;
        if (!ReadAll(file, data)) return 0;
        auto s = std::make_unique<Stream>();
        s->module = current_;
        const bool ok = current_ == kPng ? DecodePng(data, *s) : current_ == kBmp ? DecodeBmp(data, *s) : current_ == kJpg ? DecodeJpeg(data, *s)
                        : current_ == kTga ? DecodeTga(data, *s) : current_ == kGif ? DecodeGif(data, *s) : false;
        if (!ok) return 0;
        *stream = s.release();
        return 1;
    }
    bool Close(void* stream) override {
        delete static_cast<Stream*>(stream);
        return true;
    }
    cGZGimexInfo* Info(void* stream, std::uint32_t index) override {
        auto* s = static_cast<Stream*>(stream);
        if (!s || index != 0 || s->bgra.empty()) return nullptr;
        auto* info = new cGZGimexInfo;
        std::memset(info, 0, sizeof *info);
        info->width = s->width;
        info->height = s->height;
        info->bitsPerPixel = s->bits;
        if (s->bits == 8) std::memcpy(info->palette, s->palette, sizeof s->palette);
        return info;
    }
    int Read(void* stream, cGZGimexInfo* info, void* pixels, std::uint32_t pitch) override {
        auto* s = static_cast<Stream*>(stream);
        if (!s || !info || !pixels || s->bgra.empty()) return 0;
        const std::size_t row = static_cast<std::size_t>(s->width) * static_cast<std::size_t>(s->bits / 8);
        if (pitch < row) return 0;
        for (int y = 0; y < s->height; ++y)
            std::memcpy(static_cast<std::uint8_t*>(pixels) + static_cast<std::size_t>(pitch) * y, s->bgra.data() + row * y, row);
        return 1;
    }
    bool WriteOpen(void** stream, cIGZFile* file, std::uint32_t) override {
        *stream = nullptr;
        if (!file || !file->IsOpen() || (current_ != kPng && current_ != kBmp && current_ != kJpg)) return false;
        auto* s = new Stream;
        s->module = current_;
        s->output = file;
        *stream = s;
        return true;
    }
    int Write(void* stream, const cGZGimexInfo* info, const void* pixels, std::uint32_t pitch) override {
        auto* s = static_cast<Stream*>(stream);
        if (!s || !info || !pixels || info->bitsPerPixel != 32 || info->width <= 0 || info->height <= 0) return 0;
        s->width = info->width;
        s->height = info->height;
        std::uint32_t alphaBits = 0;
        std::memcpy(&alphaBits, reinterpret_cast<const std::uint8_t*>(info) + kGimexInfoAlphaBits, 4);
        std::vector<std::uint8_t> bytes;
        const auto* source = static_cast<const std::uint8_t*>(pixels);
        if (s->module == kPng) {
            if (!EncodePng(*s, source, pitch, alphaBits != 0, bytes)) return 0;
        } else if (s->module == kJpg) {
            std::uint32_t quality = 0;
            std::memcpy(&quality, reinterpret_cast<const std::uint8_t*>(info) + kGimexInfoQuality, 4);
            if (!EncodeJpeg(*s, source, pitch, quality, bytes)) return 0;
        } else {
            EncodeBmp(*s, source, pitch, bytes);
        }
        if (!s->output->Write(bytes.data(), static_cast<std::uint32_t>(bytes.size()))) return 0;
        s->wrote = true;
        return 1;
    }
    bool WriteClose(void* stream) override {
        auto* s = static_cast<Stream*>(stream);
        const bool ok = s && s->wrote && s->output->Flush();
        delete s;
        return ok;
    }
    void FreeInfo(cGZGimexInfo* info) override { delete info; }

private:
    int current_ = kNone;
};

}  // namespace

void InstallImageCodecs() {
    static Codecs codecs;
    SetGimexLibrary(&codecs);
    gz::RegisterDirectorMaker("cGZGimexReader", +[]() -> cIGZUnknown* { return new cGZGimexReader(); });
    gz::RegisterDirectorMaker("cGZGimexWriter", +[]() -> cIGZUnknown* { return new cGZGimexWriter(); });
    // The software buffer class (0xc470d325) the image factory's CreateBuffer and the buffer resources ask GZCOM for: without
    // it a factory made with `new cGZGimexFactory` could not load a picture at all (the region height picture, the city's).
    gz::RegisterDirectorMaker("cGZBuffer", +[]() -> cIGZUnknown* { return static_cast<cIGZBuffer*>(new cGZBuffer()); });
}

}  // namespace native
