// An FSH frame as a driver texture with every level the file holds, as the original's binding factory makes it (Windows
// 0x0080a110 creates the levels, 0x00809b90 loads them).
#pragma once
#include <cstdint>
#include <utility>
#include <vector>

#include "render/scene/DrawOrder.h"
#include "s3d/FSH.h"

namespace native {

// Loads the levels into texture `id`. The driver takes B, G, R, A bytes: the levels are swapped in place.
template <class Driver>
void LoadFshLevels(Driver& driver, std::uint32_t id, std::vector<s3d::FshLevel>& levels) {
    for (std::size_t i = 0; i < levels.size(); ++i) {
        s3d::FshLevel& level = levels[i];
        for (std::size_t p = 0; p + 3 < level.rgba.size(); p += 4) std::swap(level.rgba[p], level.rgba[p + 2]);
        const auto w = static_cast<std::uint32_t>(level.width), h = static_cast<std::uint32_t>(level.height);
        // upload format 3, pixel type 1 = 32-bit ARGB, little endian (gz/BufferSimGLCache.cpp)
        driver.LoadTextureLevel(id, static_cast<std::uint32_t>(i), 0, 0, w, h, 3, 1, w, level.rgba.data());
    }
}

template <class Driver>
std::uint32_t CreateFshTexture(Driver& driver, std::vector<s3d::FshLevel>& levels) {
    const std::uint32_t id = driver.CreateTexture(4, static_cast<std::uint32_t>(levels[0].width), static_cast<std::uint32_t>(levels[0].height),
                                                  static_cast<std::uint32_t>(levels.size()), 1);
    scene::NumberByContent(id, levels[0].rgba.data(), levels[0].rgba.size());
    LoadFshLevels(driver, id, levels);
    return id;
}

}  // namespace native
