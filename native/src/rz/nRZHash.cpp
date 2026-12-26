#include "rz/nRZHash.h"

#include <array>
#include <cctype>

namespace {

struct Tables {
    std::array<std::uint32_t, 256> crc24{};
    std::array<std::array<std::uint32_t, 256>, 8> crc32{};   // [k]: of a byte with k zero bytes behind it; [0] is the original's table
    Tables() {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t x = i << 16;
            for (int bit = 0; bit < 8; ++bit) {
                x <<= 1;
                if (x & 0x1000000u) x ^= 0x1864cfbu;
            }
            crc24[i] = x;
            std::uint32_t y = i << 24;
            for (int bit = 0; bit < 8; ++bit) y = (y & 0x80000000u) ? (y << 1) ^ 0x04c11db7u : (y << 1);
            crc32[0][i] = y;
        }
        for (std::size_t k = 1; k < crc32.size(); ++k)
            for (std::uint32_t i = 0; i < 256; ++i) crc32[k][i] = (crc32[k - 1][i] << 8) ^ crc32[0][crc32[k - 1][i] >> 24];
    }
};

const Tables& GetTables() {
    static const Tables tables;
    return tables;
}

}  // namespace

std::uint32_t nRZHash::CRC24(const char* text, bool lowerCase) noexcept {
    if (*text == '\0') return 0xb704ceu;
    const auto& t = GetTables().crc24;
    std::uint32_t crc = 0xb704ceu;
    for (; *text != '\0'; ++text) {
        auto c = static_cast<std::int32_t>(static_cast<signed char>(*text));
        if (lowerCase) c = std::tolower(c);
        crc = (crc << 8) ^ t[((crc >> 16) ^ static_cast<std::uint32_t>(c)) & 0xff];
    }
    return crc & 0xffffffu;
}

std::uint32_t nRZHash::CRC32(const unsigned char* data, std::uint32_t length) noexcept {
    const auto& t = GetTables().crc32;
    std::uint32_t crc = 0xffffffffu;
    // port: eight bytes at a time; put together byte by byte, so any alignment and byte order will do
    const auto word = [](const unsigned char* p) {
        return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | std::uint32_t(p[3]);
    };
    for (; length >= 8; length -= 8, data += 8) {
        const std::uint32_t a = crc ^ word(data), b = word(data + 4);
        crc = t[7][a >> 24] ^ t[6][(a >> 16) & 0xff] ^ t[5][(a >> 8) & 0xff] ^ t[4][a & 0xff] ^
              t[3][b >> 24] ^ t[2][(b >> 16) & 0xff] ^ t[1][(b >> 8) & 0xff] ^ t[0][b & 0xff];
    }
    for (; length != 0; --length, ++data) crc = (crc << 8) ^ t[0][(crc >> 24) ^ *data];
    return crc;
}
