#include "render/gd/GDriverBase.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace gd {

#pragma STDC FP_CONTRACT OFF

// The shipped driver converts a unit float to a byte as: v = bits(f + 49152.0f) - 0x47400000 (round-half-even, f*256 in the
// low mantissa bits); byte = (v & 0xff) - (v >> 8), so 1.0 -> 255 and 0.5 -> 128.
std::uint32_t QuantizeUnitFloat(float f) {
    const std::int32_t v = static_cast<std::int32_t>(std::bit_cast<std::uint32_t>(f + 49152.0f)) - 0x47400000;
    return static_cast<std::uint32_t>(v - (static_cast<std::uint32_t>(v) >> 8)) & 0xff;
}

std::uint32_t PackClearColor(float r, float g, float b, float a) {
    return QuantizeUnitFloat(b) | QuantizeUnitFloat(g) << 8 | QuantizeUnitFloat(r) << 16 | QuantizeUnitFloat(a) << 24;
}

std::uint32_t AlphaRefByte(float ref) { return QuantizeUnitFloat(ref); }
bool IsCutout(const StateMirror& m, bool stageOn, const std::uint8_t ops[6]) {
    if (!m.alphaTest || m.blend || !stageOn || !m.depthTest || (m.alphaFunc != 4 && m.alphaFunc != 6)) return false;   // greater, greater or equal
    const std::uint32_t ref = AlphaRefByte(m.alphaRef);
    if (ref < 64 || ref > 192) return false;   // the test cuts near the middle of the mask's edge
    return (ops[3] == 2 || ops[3] == 4) && ops[4] == 2;   // the texture's alpha, alone or times the vertex's
}


int SeparateTriangles(const std::uint8_t* vertices, std::size_t stride, int vertexCount, const std::uint16_t* indices, int indexCount,
                      bool strip, std::vector<std::uint8_t>& out) {
    const int count = indices ? indexCount : vertexCount;
    const int corners = (strip ? std::max(0, count - 2) : count / 3) * 3;
    if (corners == 0) return 0;
    out.resize(std::size_t(corners + 2) * stride);
    for (int i = 0; i < corners; ++i) {
        const int corner = i % 3;
        // a strip's triangle t is (t, t+1, t+2), and (t+1, t, t+2) for odd t
        const int at = !strip ? i : i / 3 + (corner < 2 && (i / 3) % 2 ? 1 - corner : corner);
        std::memcpy(&out[std::size_t(i) * stride], vertices + std::size_t(indices ? indices[at] : at) * stride, stride);
    }
    return corners;
}

}  // namespace gd
