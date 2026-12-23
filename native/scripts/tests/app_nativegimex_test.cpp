// The port's image codecs through cGZGimexFactory: a 32-bit buffer saved as PNG (alpha kept for A8R8G8B8, dropped for
// X8R8G8B8), as BMP and as JPEG, then loaded back; the 16-bit conversions both ways (gimex.md sections 5 and 6); 8-bit gray PNGs
// and 8-bit BMPs arrive as indexed frames, so an 8-bit gray buffer gets the values themselves (the region height picture).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <algorithm>
#include <png.h>

#include <cstdio>
#include <jpeglib.h>

#include "app/NativeGimex.h"
#include "gz/Buffer.h"
#include "gz/GimexFactory.h"
#include "gz/GimexReaderWriter.h"
#include "rz/COMDirectors.h"
#include "rz/cRZFile.h"
#include "rz/cRZString.h"

namespace gz { void RegisterDirectorMaker(const char*, DirectorMaker) {} }   // the test makes its readers itself

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
cGZBuffer* Make(int w, int h, std::int32_t type, std::uint32_t bits) {
    auto* b = new cGZBuffer;
    b->AddRef();
    b->Init(w, h, cGZBufferColorType{type, bits});
    return b;
}
std::uint32_t Pixel32(cIGZBuffer* b, int x, int y) {
    std::uint32_t v;
    std::memcpy(&v, static_cast<std::uint8_t*>(b->GetColorSurfaceBits()) + y * b->GetColorSurfaceStride() + x * 4, 4);
    return v;
}
std::uint16_t Pixel16(cIGZBuffer* b, int x, int y) {
    std::uint16_t v;
    std::memcpy(&v, static_cast<std::uint8_t*>(b->GetColorSurfaceBits()) + y * b->GetColorSurfaceStride() + x * 2, 2);
    return v;
}
void Set32(cIGZBuffer* b, int x, int y, std::uint32_t v) {
    std::memcpy(static_cast<std::uint8_t*>(b->GetColorSurfaceBits()) + y * b->GetColorSurfaceStride() + x * 4, &v, 4);
}
void Set16(cIGZBuffer* b, int x, int y, std::uint16_t v) {
    std::memcpy(static_cast<std::uint8_t*>(b->GetColorSurfaceBits()) + y * b->GetColorSurfaceStride() + x * 2, &v, 2);
}
}  // namespace

int main() {
    const char* dir = std::getenv("TMPDIR");
    const std::string base = std::string(dir && *dir ? dir : "/tmp") + "/nativegimex_test";
    native::InstallImageCodecs();
    cGZGimexFactory factory;
    factory.AddRef();
    factory.makeReader = [] { return static_cast<cIGZGimexReader*>(new cGZGimexReader()); };
    factory.makeWriter = [] { return static_cast<cIGZGimexWriter*>(new cGZGimexWriter()); };
    factory.makeBuffer = [] { return static_cast<cIGZBuffer*>(new cGZBuffer()); };

    // A8R8G8B8 through PNG: every pixel and its alpha come back.
    cGZBuffer* source = Make(5, 3, 9, 32);
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 5; ++x) Set32(source, x, y, 0x80000000u | static_cast<std::uint32_t>(x * 40) << 16 | static_cast<std::uint32_t>(y * 90) << 8 | 0x11u * (x + y));
    const cRZString png((base + "_a.png").c_str());
    CHECK(factory.SaveToFile(png, source, 100));
    cGZBuffer* back = Make(1, 1, 9, 32);
    CHECK(factory.LoadFromFile(png, back, 9));
    CHECK(back->Width() == 5 && back->Height() == 3);
    {
        // A module named outright (what cGZGimexFactory::SerialWrite does for a record, which has no file name):
        // kGimexModulePng writes a PNG whatever the file is called; a number the library has no module for fails.
        const std::string plain = base + "_module.dat";
        auto* file = new cRZFile(cRZString(plain.c_str()));
        file->AddRef();
        CHECK(file->Open(2, 1, 1));
        CHECK(factory.SaveToFile(static_cast<cIGZFile*>(file), kGimexModulePng, source, 100));
        file->Close();
        unsigned char head[8] = {};
        if (FILE* f = std::fopen(plain.c_str(), "rb")) {
            CHECK(std::fread(head, 1, 8, f) == 8);
            std::fclose(f);
        }
        CHECK(png_sig_cmp(head, 0, 8) == 0);
        CHECK(file->Open(2, 1, 1));
        CHECK(!factory.SaveToFile(static_cast<cIGZFile*>(file), 4, source, 100));
        file->Close();
        file->Release();
        std::remove(plain.c_str());
    }
    bool same = true;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 5; ++x) same = same && Pixel32(back, x, y) == Pixel32(source, x, y);
    CHECK(same);

    // X8R8G8B8: the PNG has no alpha; a load reads it opaque.
    cGZBuffer* opaque = Make(2, 2, 8, 32);
    Set32(opaque, 0, 0, 0x00123456u); Set32(opaque, 1, 0, 0x00abcdefu); Set32(opaque, 0, 1, 0x00010203u); Set32(opaque, 1, 1, 0x00fffefdu);
    const cRZString rgb((base + "_b.png").c_str());
    CHECK(factory.SaveToFile(rgb, opaque, 100));
    CHECK(factory.LoadFromFile(rgb, back, 9));
    CHECK(Pixel32(back, 0, 0) == 0xff123456u && Pixel32(back, 1, 1) == 0xfffffefdu);

    // BMP keeps the colors (24-bit) and reads opaque.
    const cRZString bmp((base + "_c.bmp").c_str());
    CHECK(factory.SaveToFile(bmp, opaque, 100));
    CHECK(factory.LoadFromFile(bmp, back, 9));
    CHECK(back->Width() == 2 && Pixel32(back, 1, 0) == 0xffabcdefu && Pixel32(back, 0, 1) == 0xff010203u);

    // R5G6B5 saved: 5- and 6-bit channels widen as c * 255 / 31 (63); loaded into R5G6B5: the green quirk (halved).
    cGZBuffer* rgb565 = Make(1, 1, 5, 16);
    Set16(rgb565, 0, 0, static_cast<std::uint16_t>(31 << 11 | 63 << 5 | 16));
    const cRZString p565((base + "_d.png").c_str());
    CHECK(factory.SaveToFile(p565, rgb565, 100));
    CHECK(factory.LoadFromFile(p565, back, 9));
    CHECK(Pixel32(back, 0, 0) == (0xff000000u | 255u << 16 | 255u << 8 | (16u * 255 / 31)));
    cGZBuffer* load565 = Make(1, 1, 5, 16);
    CHECK(factory.LoadFromFile(p565, load565, 5));
    CHECK(Pixel16(load565, 0, 0) == static_cast<std::uint16_t>(0xf800 | 0x3e0 | ((16u * 255 / 31) >> 3)));

    // A1R5G5B5 keeps its alpha bit through a load; X1R5G5B5 sets it.
    cGZBuffer* load1555 = Make(1, 1, 6, 16);
    CHECK(factory.LoadFromFile(png, load1555, 6));
    CHECK((Pixel16(load1555, 0, 0) & 0x8000) != 0);   // alpha 0x80 has the top bit
    cGZBuffer* load555 = Make(1, 1, 4, 16);
    CHECK(factory.LoadFromFile(rgb, load555, 4));
    CHECK(Pixel16(load555, 0, 0) == static_cast<std::uint16_t>(0x8000 | (0x12 >> 3) << 10 | (0x34 >> 3) << 5 | 0x56 >> 3));

    // An 8-bit gray PNG into an 8-bit gray buffer (cSLBuffer(path, 2, 0)): every value comes back as it is.
    cGZBuffer* gray = Make(1, 1, 2, 8);
    {
        std::uint8_t values[4 * 3];
        for (int i = 0; i < 12; ++i) values[i] = static_cast<std::uint8_t>(i * 21 + 3);
        png_image image;
        std::memset(&image, 0, sizeof image);
        image.version = PNG_IMAGE_VERSION;
        image.width = 4;
        image.height = 3;
        image.format = PNG_FORMAT_GRAY;
        CHECK(png_image_write_to_file(&image, (base + "_f.png").c_str(), 0, values, 4, nullptr));
        CHECK(factory.LoadFromFile(cRZString((base + "_f.png").c_str()), gray, 2));
        CHECK(gray->Width() == 4 && gray->Height() == 3);
        bool grays = true;
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x)
                grays = grays && static_cast<std::uint8_t*>(gray->GetColorSurfaceBits())[y * gray->GetColorSurfaceStride() + x] == values[y * 4 + x];
        CHECK(grays);
        // the same picture into a 32-bit buffer: the identity palette gives gray colors
        CHECK(factory.LoadFromFile(cRZString((base + "_f.png").c_str()), back, 9));
        CHECK((Pixel32(back, 1, 0) & 0x00ffffffu) == (24u << 16 | 24u << 8 | 24u));
    }

    // An 8-bit BMP (bottom-up, its own palette) into an 8-bit buffer: the indices, rows the right way up.
    {
        std::vector<std::uint8_t> file = {'B', 'M'};
        auto put32 = [&file](std::uint32_t v) { for (int i = 0; i < 4; ++i) file.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
        auto put16 = [&file](std::uint16_t v) { file.push_back(static_cast<std::uint8_t>(v)); file.push_back(static_cast<std::uint8_t>(v >> 8)); };
        put32(54 + 1024 + 8); put32(0); put32(54 + 1024);
        put32(40); put32(2); put32(2); put16(1); put16(8); put32(0); put32(8); put32(2835); put32(2835); put32(256); put32(0);
        for (int i = 0; i < 256; ++i) { file.push_back(static_cast<std::uint8_t>(i)); file.push_back(static_cast<std::uint8_t>(i)); file.push_back(static_cast<std::uint8_t>(i)); file.push_back(0); }
        for (std::uint8_t v : {200, 201, 0, 0, 100, 101, 0, 0}) file.push_back(v);   // bottom row first, rows padded to 4
        std::FILE* f = std::fopen((base + "_g.bmp").c_str(), "wb");
        std::fwrite(file.data(), 1, file.size(), f);
        std::fclose(f);
        CHECK(factory.LoadFromFile(cRZString((base + "_g.bmp").c_str()), gray, 2));
        const auto* bits = static_cast<std::uint8_t*>(gray->GetColorSurfaceBits());
        const std::uint32_t stride = gray->GetColorSurfaceStride();
        CHECK(gray->Width() == 2 && bits[0] == 100 && bits[1] == 101 && bits[stride] == 200 && bits[stride + 1] == 201);
        // a header size that wraps the palette's place in 32 bits (14 + 0xfffffff6 = 4): refused, nothing read outside the file
        for (int i = 0; i < 4; ++i) file[14 + i] = static_cast<std::uint8_t>(0xfffffff6u >> (8 * i));
        f = std::fopen((base + "_r.bmp").c_str(), "wb");
        std::fwrite(file.data(), 1, file.size(), f);
        std::fclose(f);
        CHECK(!factory.LoadFromFile(cRZString((base + "_r.bmp").c_str()), gray, 2));
    }

    // JPEG (6d). A smooth 16 x 16 picture saved as .jpg at quality 100 comes back within a few steps a channel, opaque; the
    // file is a JPEG; at quality 10 the file is smaller (the description's quality reaches the encoder).
    cGZBuffer* smooth = Make(16, 16, 8, 32);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) Set32(smooth, x, y, static_cast<std::uint32_t>(x * 15) << 16 | static_cast<std::uint32_t>(y * 15) << 8 | static_cast<std::uint32_t>(120 + x + y));
    const auto fileSize = [](const std::string& path) {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return -1L;
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fclose(f);
        return n;
    };
    {
        CHECK(factory.SaveToFile(cRZString((base + "_h.jpg").c_str()), smooth, 100));
        std::uint8_t head[3] = {};
        if (std::FILE* f = std::fopen((base + "_h.jpg").c_str(), "rb")) { CHECK(std::fread(head, 1, 3, f) == 3); std::fclose(f); }
        CHECK(head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff);
        CHECK(factory.LoadFromFile(cRZString((base + "_h.jpg").c_str()), back, 9));
        CHECK(back->Width() == 16 && back->Height() == 16);
        int worst = 0;
        bool opaqueAll = true;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                const std::uint32_t a = Pixel32(smooth, x, y), b = Pixel32(back, x, y);
                opaqueAll = opaqueAll && (b >> 24) == 0xff;
                for (int shift : {0, 8, 16}) worst = std::max(worst, std::abs(static_cast<int>((a >> shift) & 0xff) - static_cast<int>((b >> shift) & 0xff)));
            }
        CHECK(opaqueAll && worst <= 3);
        CHECK(factory.SaveToFile(cRZString((base + "_i.jpeg").c_str()), smooth, 10));
        CHECK(fileSize(base + "_i.jpeg") > 0 && fileSize(base + "_i.jpeg") < fileSize(base + "_h.jpg"));
    }
    // An 8-bit gray JPEG into an 8-bit gray buffer: the values (nearly: JPEG is lossy at any quality), and into a 32-bit
    // buffer as gray colors.
    {
        std::uint8_t values[8 * 8];
        for (int i = 0; i < 64; ++i) values[i] = static_cast<std::uint8_t>(60 + (i % 8) * 4 + (i / 8) * 3);
        jpeg_compress_struct info;
        jpeg_error_mgr error;
        info.err = jpeg_std_error(&error);
        jpeg_create_compress(&info);
        std::FILE* f = std::fopen((base + "_j.jpg").c_str(), "wb");
        jpeg_stdio_dest(&info, f);
        info.image_width = 8;
        info.image_height = 8;
        info.input_components = 1;
        info.in_color_space = JCS_GRAYSCALE;
        jpeg_set_defaults(&info);
        jpeg_set_quality(&info, 100, TRUE);
        jpeg_start_compress(&info, TRUE);
        while (info.next_scanline < 8) {
            JSAMPROW row = values + info.next_scanline * 8;
            jpeg_write_scanlines(&info, &row, 1);
        }
        jpeg_finish_compress(&info);
        jpeg_destroy_compress(&info);
        std::fclose(f);
        CHECK(factory.LoadFromFile(cRZString((base + "_j.jpg").c_str()), gray, 2));
        CHECK(gray->Width() == 8 && gray->Height() == 8);
        int worst = 0;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                worst = std::max(worst, std::abs(static_cast<int>(static_cast<std::uint8_t*>(gray->GetColorSurfaceBits())[y * gray->GetColorSurfaceStride() + x]) - values[y * 8 + x]));
        CHECK(worst <= 2);
        CHECK(factory.LoadFromFile(cRZString((base + "_j.jpg").c_str()), back, 9));
        const std::uint32_t c = Pixel32(back, 3, 0);
        CHECK(((c >> 16) & 0xff) == ((c >> 8) & 0xff) && ((c >> 8) & 0xff) == (c & 0xff) && std::abs(static_cast<int>(c & 0xff) - values[3]) <= 2);
    }
    // A file named .jpg that is no JPEG: the load fails.
    {
        std::FILE* f = std::fopen((base + "_k.jpg").c_str(), "wb");
        std::fputs("\xff\xd8\xffnot a picture", f);
        std::fclose(f);
        CHECK(!factory.LoadFromFile(cRZString((base + "_k.jpg").c_str()), back, 9));
    }

    // TGA and GIF (a player's Background3D picture may be either; the original's Gimex reads both): a 3 x 2 RLE 24-bit
    // bottom-up TGA (one run packet, one raw packet a row) and a 4 x 2 GIF whose LZW codes use a table entry and grow from
    // 3 to 4 bits; each cut short fails.
    {
        auto save = [&](const std::string& name, const std::vector<std::uint8_t>& bytes) {
            std::FILE* f = std::fopen((base + name).c_str(), "wb");
            std::fwrite(bytes.data(), 1, bytes.size(), f);
            std::fclose(f);
            return cRZString((base + name).c_str());
        };
        std::vector<std::uint8_t> tga = {0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 0, 24, 0};
        for (std::uint8_t v : {0x81, 0x10, 0x20, 0x30, 0x00, 0x40, 0x50, 0x60,         // bottom row: 2 x (B 10 G 20 R 30), then B 40 G 50 R 60
                               0x02, 1, 2, 3, 4, 5, 6, 7, 8, 9}) tga.push_back(v);   // top row: three raw pixels
        CHECK(factory.LoadFromFile(save("_l.tga", tga), back, 9));
        CHECK(back->Width() == 3 && back->Height() == 2);
        CHECK((Pixel32(back, 0, 0) & 0xffffffu) == 0x030201u && (Pixel32(back, 2, 0) & 0xffffffu) == 0x090807u);
        CHECK((Pixel32(back, 1, 1) & 0xffffffu) == 0x302010u && (Pixel32(back, 2, 1) & 0xffffffu) == 0x605040u);
        tga.resize(tga.size() - 2);
        CHECK(!factory.LoadFromFile(save("_m.tga", tga), back, 9));

        std::vector<std::uint8_t> gif = {'G', 'I', 'F', '8', '9', 'a', 4, 0, 2, 0, 0x81, 0, 0,
                                         0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255,                     // black, red, green, blue
                                         0x2c, 0, 0, 0, 0, 4, 0, 2, 0, 0, 2};                         // the image; LZW minimum 2
        // clear(4) 1 2 6 (= "1 2") at 3 bits, then 7 (= "2 1") 2 2 end(5) at 4 bits: 1 2 1 2 / 2 1 2 2
        std::uint32_t packed = 0;
        int used = 0;
        std::vector<std::uint8_t> lzw;
        for (auto [code, bits] : {std::pair{4, 3}, {1, 3}, {2, 3}, {6, 3}, {7, 4}, {2, 4}, {2, 4}, {5, 4}}) {
            packed |= static_cast<std::uint32_t>(code) << used;
            for (used += bits; used >= 8; used -= 8, packed >>= 8) lzw.push_back(static_cast<std::uint8_t>(packed));
        }
        if (used) lzw.push_back(static_cast<std::uint8_t>(packed));
        gif.push_back(static_cast<std::uint8_t>(lzw.size()));
        gif.insert(gif.end(), lzw.begin(), lzw.end());
        for (std::uint8_t v : {0, 0x3b}) gif.push_back(v);
        CHECK(factory.LoadFromFile(save("_n.gif", gif), back, 9));
        CHECK(back->Width() == 4 && back->Height() == 2);
        const std::uint32_t red = 0xff0000u, green = 0x00ff00u;
        bool colors = true;
        const std::uint32_t expect[8] = {red, green, red, green, green, red, green, green};
        for (int i = 0; i < 8; ++i) colors = colors && (Pixel32(back, i % 4, i / 4) & 0xffffffu) == expect[i];
        CHECK(colors);
        gif.resize(gif.size() - 4);
        CHECK(!factory.LoadFromFile(save("_o.gif", gif), back, 9));
        // Transparency and offset: a 4 x 2 screen whose transparent index is 3 (blue), a 2 x 1 image at (3, 1) clipped to one
        // pixel; then the same image wholly off the screen. The frame is the screen, filled with the transparent index.
        std::vector<std::uint8_t> clip(gif.begin(), gif.begin() + 25);
        for (std::uint8_t v : {0x21, 0xf9, 4, 1, 0, 0, 3, 0, 0x2c, 3, 0, 1, 0, 2, 0, 1, 0, 0, 2, 2, 0x8c, 0x0a, 0, 0x3b}) clip.push_back(v);
        CHECK(factory.LoadFromFile(save("_p.gif", clip), back, 9));   // codes clear 1 2 end at 3 bits: 0x8c 0x0a
        CHECK(back->Width() == 4 && back->Height() == 2 && (Pixel32(back, 0, 0) & 0xffffffu) == 0x0000ffu &&
              (Pixel32(back, 2, 1) & 0xffffffu) == 0x0000ffu && (Pixel32(back, 3, 1) & 0xffffffu) == red);
        clip[36] = 200;   // the image's top: far below the screen
        CHECK(factory.LoadFromFile(save("_p.gif", clip), back, 9) && (Pixel32(back, 3, 1) & 0xffffffu) == 0x0000ffu);
    }
    // A tiny file claiming a huge picture fails before anything is allocated: the gray JPEG above made 60000 x 60000.
    {
        std::FILE* jf = std::fopen((base + "_j.jpg").c_str(), "rb");
        std::vector<std::uint8_t> jpeg(4096);
        jpeg.resize(std::fread(jpeg.data(), 1, jpeg.size(), jf));
        std::fclose(jf);
        for (std::size_t i = 0; i + 9 < jpeg.size(); ++i)
            if (jpeg[i] == 0xff && jpeg[i + 1] == 0xc0) { jpeg[i + 5] = jpeg[i + 7] = 0xea; jpeg[i + 6] = jpeg[i + 8] = 0x60; break; }
        std::FILE* f = std::fopen((base + "_q.jpg").c_str(), "wb");
        std::fwrite(jpeg.data(), 1, jpeg.size(), f);
        std::fclose(f);
        CHECK(!factory.LoadFromFile(cRZString((base + "_q.jpg").c_str()), back, 9));
    }

    // Not an image: the load fails.
    {
        std::FILE* f = std::fopen((base + "_e.png").c_str(), "wb");
        std::fputs("not a picture", f);
        std::fclose(f);
        CHECK(!factory.LoadFromFile(cRZString((base + "_e.png").c_str()), back, 9));
    }

    for (cGZBuffer* b : {source, back, opaque, rgb565, load565, load1555, load555, gray, smooth}) b->Release();
    for (const char* s : {"_a.png", "_b.png", "_c.bmp", "_d.png", "_e.png", "_f.png", "_g.bmp", "_h.jpg", "_i.jpeg", "_j.jpg", "_k.jpg", "_l.tga", "_m.tga", "_n.gif", "_o.gif", "_p.gif", "_q.jpg", "_r.bmp"}) std::remove((base + s).c_str());
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("app_nativegimex: all checks passed\n");
    return failures ? 1 : 0;
}
