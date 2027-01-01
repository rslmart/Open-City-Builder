// SeparateTriangles: the vertices of a cutout drawn with anti-aliasing, each triangle's three in a row (render/gd/GDriverBase.h).
#include <cstdio>
#include <string>
#include <vector>

#include "render/gd/GDriverBase.h"

using namespace gd;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    const std::string in = "AaBbCcDdEeFfGg";   // seven vertices of two bytes
    const auto* v = reinterpret_cast<const std::uint8_t*>(in.data());
    std::vector<std::uint8_t> out;
    // the drawn vertices, without the two spare ones behind them
    const auto run = [&](int vertexCount, const std::uint16_t* indices, int indexCount, bool strip) {
        const int n = SeparateTriangles(v, 2, vertexCount, indices, indexCount, strip, out);
        CHECK(n == 0 || out.size() == std::size_t(n + 2) * 2);
        return std::string(reinterpret_cast<const char*>(out.data()), std::size_t(n) * 2);
    };
    const std::uint16_t quad[6] = {0, 1, 2, 0, 2, 3};
    CHECK(run(4, quad, 6, false) == "AaBbCcAaCcDd");
    CHECK(run(7, nullptr, 0, false) == "AaBbCcDdEeFf");          // an incomplete triangle is not drawn
    CHECK(run(5, nullptr, 0, true) == "AaBbCcCcBbDdCcDdEe");     // a strip: every second triangle turned, as GL draws it
    CHECK(run(2, nullptr, 0, true).empty());
    CHECK(run(2, nullptr, 0, false).empty());
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("OK");
    return 0;
}
