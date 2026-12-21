#include "s3d/FSH.h"

#include <algorithm>
#include <cstring>

namespace s3d {

std::uint32_t PixelWidthMul2(std::uint32_t code) {
    switch (code) {
        case 0x60: case 0x7a: return 1;
        case 0x61: case 0x62: case 0x64: case 0x7b: return 2;
        case 0x65: case 0x6d: case 0x78: case 0x7e: return 4;
        case 0x7d: return 8;
        case 0x7f: return 6;
        default: return 0;
    }
}

bool FshFile::Open(const std::uint8_t* data, std::size_t size) {
    if (size < 16 || std::memcmp(data, "SHPI", 4) != 0) return false;
    std::uint32_t declared;
    std::memcpy(&declared, data + 4, 4);
    if (declared > size) return false;
    data_.assign(data, data + size);
    std::memcpy(&entryCount_, data + 8, 4);
    if (16 + std::size_t(entryCount_) * 8 > size) { data_.clear(); entryCount_ = 0; return false; }
    return entryCount_ != 0;
}

bool FshFile::GetFrame(std::uint32_t index, FshFrameInfo& info) const {
    if (index >= entryCount_) return false;
    std::uint32_t tag, offset;
    std::memcpy(&tag, &data_[16 + std::size_t(index) * 8], 4);
    std::memcpy(&offset, &data_[16 + std::size_t(index) * 8 + 4], 4);
    if (offset + 16 > data_.size()) return false;
    const std::uint8_t* f = &data_[offset];
    std::int16_t w, h;
    std::uint32_t misc;
    std::memcpy(&w, f + 4, 2);
    std::memcpy(&h, f + 6, 2);
    std::memcpy(&misc, f + 12, 4);
    info.code = f[0];
    info.width = w;
    info.height = h;
    info.tag = tag;
    info.mipCount = misc >> 28;
    info.centerX = static_cast<std::int16_t>(static_cast<std::int32_t>(misc << 20) >> 20);
    info.pixels = f + 16;
    return true;
}

bool FshFile::SetCurrentFrameByIndex(std::uint32_t index) {
    if (current_ == index) return true;
    if (index >= entryCount_) return false;
    current_ = index;
    attachment_ = 0;
    std::uint32_t offset;
    std::memcpy(&offset, &data_[16 + std::size_t(index) * 8 + 4], 4);
    auto read32 = [&](std::size_t at, std::uint32_t& out) {
        if (at + 4 > data_.size()) return false;
        std::memcpy(&out, &data_[at], 4);
        return true;
    };
    std::uint32_t header;
    if (!read32(offset, header)) return true;
    std::uint32_t next = header;
    if ((next & 0xfe) == 0x7a && (next >>= 8) != 0) {
        std::size_t at = offset;
        do {
            std::uint32_t word;
            if (!read32(at + next, word)) return true;
            at += next;
            if (static_cast<std::uint8_t>(word) < 0x2e && ((0x261000000000ull >> (word & 0xff)) & 1)) {
                attachment_ = at;
                return true;
            }
            next = word >> 8;
        } while (next != 0);
    }
    return true;
}

bool FshFile::GetCurrentFrameInfo(FshFrameInfo& info) const {
    if (current_ >= entryCount_ || !GetFrame(current_, info)) return false;
    info.attachment = attachment_ ? &data_[attachment_] : nullptr;
    return true;
}

namespace {
inline void Rgb565(std::uint16_t v, std::uint8_t out[3]) {
    out[0] = static_cast<std::uint8_t>(((v >> 11) & 31) * 255 / 31);
    out[1] = static_cast<std::uint8_t>(((v >> 5) & 63) * 255 / 63);
    out[2] = static_cast<std::uint8_t>((v & 31) * 255 / 31);
}

// colour block shared by DXT1/3/5; returns whether the 3-colour (punch-through) mode applies
void ColourBlock(const std::uint8_t* b, std::uint8_t palette[4][4], bool dxt1) {
    std::uint16_t c0, c1;
    std::memcpy(&c0, b, 2);
    std::memcpy(&c1, b + 2, 2);
    Rgb565(c0, palette[0]);
    Rgb565(c1, palette[1]);
    palette[0][3] = palette[1][3] = 255;
    if (!dxt1 || c0 > c1) {
        for (int i = 0; i < 3; ++i) {
            palette[2][i] = static_cast<std::uint8_t>((2 * palette[0][i] + palette[1][i]) / 3);
            palette[3][i] = static_cast<std::uint8_t>((palette[0][i] + 2 * palette[1][i]) / 3);
        }
        palette[2][3] = palette[3][3] = 255;
    } else {
        for (int i = 0; i < 3; ++i) {
            palette[2][i] = static_cast<std::uint8_t>((palette[0][i] + palette[1][i]) / 2);
            palette[3][i] = 0;
        }
        palette[2][3] = 255;
        palette[3][3] = 0;
    }
}

template <class AlphaFn>
void DecodeBlocks(const std::uint8_t* src, int w, int h, std::uint8_t* rgba, int blockBytes, bool dxt1, AlphaFn alphaFn) {
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            const std::uint8_t* block = src + (std::size_t(by) * bw + bx) * blockBytes;
            std::uint8_t pal[4][4];
            ColourBlock(block + blockBytes - 8, pal, dxt1);
            std::uint32_t bits;
            std::memcpy(&bits, block + blockBytes - 4, 4);
            for (int py = 0; py < 4; ++py) {
                for (int px = 0; px < 4; ++px) {
                    const int x = bx * 4 + px, y = by * 4 + py;
                    const std::uint8_t* c = pal[(bits >> (2 * (py * 4 + px))) & 3];
                    if (x >= w || y >= h) continue;
                    std::uint8_t* o = rgba + (std::size_t(y) * w + x) * 4;
                    o[0] = c[0]; o[1] = c[1]; o[2] = c[2];
                    o[3] = dxt1 ? c[3] : alphaFn(block, py * 4 + px);
                }
            }
        }
    }
}
}  // namespace

void DecodeDxt1(const std::uint8_t* src, int w, int h, std::uint8_t* rgba) {
    DecodeBlocks(src, w, h, rgba, 8, true, [](const std::uint8_t*, int) { return std::uint8_t(255); });
}

void DecodeDxt3(const std::uint8_t* src, int w, int h, std::uint8_t* rgba) {
    DecodeBlocks(src, w, h, rgba, 16, false, [](const std::uint8_t* block, int i) {
        const std::uint8_t byte = block[i / 2];
        const int a4 = (i & 1) ? byte >> 4 : byte & 15;
        return static_cast<std::uint8_t>(a4 * 17);
    });
}

void DecodeDxt5(const std::uint8_t* src, int w, int h, std::uint8_t* rgba) {
    DecodeBlocks(src, w, h, rgba, 16, false, [](const std::uint8_t* block, int i) {
        std::uint8_t a[8];
        a[0] = block[0];
        a[1] = block[1];
        if (a[0] > a[1]) {
            for (int k = 1; k < 7; ++k) a[k + 1] = static_cast<std::uint8_t>(((7 - k) * a[0] + k * a[1]) / 7);
        } else {
            for (int k = 1; k < 5; ++k) a[k + 1] = static_cast<std::uint8_t>(((5 - k) * a[0] + k * a[1]) / 5);
            a[6] = 0;
            a[7] = 255;
        }
        std::uint64_t bits = 0;
        for (int k = 0; k < 6; ++k) bits |= std::uint64_t(block[2 + k]) << (8 * k);
        return a[(bits >> (3 * i)) & 7];
    });
}

bool FshFile::DecodeRgba8Level(std::uint32_t index, std::uint32_t level, std::vector<std::uint8_t>& rgba, int& width, int& height) const {
    FshFrameInfo f;
    if (!GetFrame(index, f) || f.width <= 0 || f.height <= 0 || level > f.mipCount) return false;
    const std::uint32_t mul2 = PixelWidthMul2(f.code);
    if (mul2 == 0) return false;
    const bool dxt = f.code >= 0x60 && f.code <= 0x62;
    const int minDim = dxt ? 4 : 1;
    // SerialRead's walk (0x100466671..0x1004666a1): offset = align16(offset + bytes); bytes halve with each dimension
    // Known limit: this recomputes each level's bytes from the halved dimensions; the original halves its previous byte
    // count and clamps DXT dimensions to at least 4. The two agree for power-of-two dimensions of 4 or more; a
    // non-power-of-two frame (65x64 ARGB, say) can place its deeper levels at different offsets.
    int sw = f.width, sh = f.height;
    std::size_t offset = 0;
    for (std::uint32_t i = 0; i < level; ++i) {
        offset = (offset + std::size_t(mul2) * sw * sh / 2 + 15) & ~std::size_t(15);
        if (sw > minDim) sw >>= 1;
        if (sh > minDim) sh >>= 1;
    }
    width = std::max(1, f.width >> level);
    height = std::max(1, f.height >> level);
    const std::size_t n = std::size_t(sw) * sh;
    // the pixel data must lie inside the file: the top level keeps its old rule (DXT1 unchecked), deeper levels count
    // whole DXT blocks
    const std::size_t avail = data_.size() - static_cast<std::size_t>(f.pixels - data_.data());
    if (level == 0) {
        if (f.code != 0x60 && n * mul2 / 2 > avail) return false;
    } else {
        const std::size_t need = dxt ? std::size_t((sw + 3) / 4) * ((sh + 3) / 4) * (f.code == 0x60 ? 8 : 16) : n * mul2 / 2;
        if (offset > avail || need > avail - offset) return false;
    }
    if (sw != width || sh != height) {   // a DXT level below 4x4: decode the block, keep its top-left corner
        std::vector<std::uint8_t> block;
        if (!DecodeStored(f.code, f.pixels + offset, sw, sh, block)) return false;
        rgba.assign(std::size_t(width) * height * 4, 255);
        for (int y = 0; y < height; ++y)
            std::memcpy(&rgba[std::size_t(y) * width * 4], &block[std::size_t(y) * sw * 4], std::size_t(width) * 4);
        return true;
    }
    return DecodeStored(f.code, f.pixels + offset, sw, sh, rgba);
}

bool FshFile::DecodeRgba8Levels(std::uint32_t index, std::vector<FshLevel>& levels) const {
    levels.clear();
    FshFrameInfo f;
    if (!GetFrame(index, f)) return false;
    for (std::uint32_t level = 0; level <= f.mipCount; ++level) {
        FshLevel l;
        if (!DecodeRgba8Level(index, level, l.rgba, l.width, l.height)) break;
        levels.push_back(std::move(l));
    }
    return !levels.empty();
}

// One stored level of `code` at `p`, `width` x `height` texels, to RGBA8.
bool FshFile::DecodeStored(std::uint32_t code, const std::uint8_t* p, int width, int height, std::vector<std::uint8_t>& rgba) {
    const std::size_t n = std::size_t(width) * height;
    rgba.assign(n * 4, 255);
    switch (code) {
        case 0x60: DecodeDxt1(p, width, height, rgba.data()); return true;
        case 0x61: DecodeDxt3(p, width, height, rgba.data()); return true;
        case 0x62: DecodeDxt5(p, width, height, rgba.data()); return true;
        case 0x7d:
            for (std::size_t i = 0; i < n; ++i) {       // stored B, G, R, A
                rgba[i * 4 + 0] = p[i * 4 + 2];
                rgba[i * 4 + 1] = p[i * 4 + 1];
                rgba[i * 4 + 2] = p[i * 4 + 0];
                rgba[i * 4 + 3] = p[i * 4 + 3];
            }
            return true;
        case 0x7f:
            for (std::size_t i = 0; i < n; ++i) {
                rgba[i * 4 + 0] = p[i * 3 + 2];
                rgba[i * 4 + 1] = p[i * 3 + 1];
                rgba[i * 4 + 2] = p[i * 3 + 0];
            }
            return true;
        case 0x78:
            for (std::size_t i = 0; i < n; ++i) {
                std::uint16_t v;
                std::memcpy(&v, p + i * 2, 2);
                Rgb565(v, &rgba[i * 4]);
            }
            return true;
        case 0x7e:
            for (std::size_t i = 0; i < n; ++i) {
                std::uint16_t v;
                std::memcpy(&v, p + i * 2, 2);
                rgba[i * 4 + 0] = static_cast<std::uint8_t>(((v >> 10) & 31) * 255 / 31);
                rgba[i * 4 + 1] = static_cast<std::uint8_t>(((v >> 5) & 31) * 255 / 31);
                rgba[i * 4 + 2] = static_cast<std::uint8_t>((v & 31) * 255 / 31);
                rgba[i * 4 + 3] = (v & 0x8000) ? 255 : 0;
            }
            return true;
        case 0x6d:
            for (std::size_t i = 0; i < n; ++i) {
                std::uint16_t v;
                std::memcpy(&v, p + i * 2, 2);
                rgba[i * 4 + 0] = static_cast<std::uint8_t>(((v >> 8) & 15) * 17);
                rgba[i * 4 + 1] = static_cast<std::uint8_t>(((v >> 4) & 15) * 17);
                rgba[i * 4 + 2] = static_cast<std::uint8_t>((v & 15) * 17);
                rgba[i * 4 + 3] = static_cast<std::uint8_t>(((v >> 12) & 15) * 17);
            }
            return true;
        default: return false;     // 0x7b paletted textures need the palette attachment (5 of ~16k in the game)
    }
}

}  // namespace s3d
