// An FSH frame as a driver texture with every level the file holds, as the original's binding factory makes it (CreateNewBinding
// @ 0x100306ede picks the format, SetBindingImageData @ 0x10030724e loads the levels; Windows 0x0080a110, 0x00809b90).
#pragma once
#include <cstdint>
#include <utility>
#include <vector>

#include "render/gd/HostGDriver.h"
#include "render/gd/TextureTable.h"
#include "render/scene/DrawOrder.h"
#include "s3d/FSH.h"

namespace native {

// A frame's levels for the driver: DXT blocks as they are in the file (they point into it), other formats as pixels; everything
// as pixels when the driver takes no S3TC textures.
inline bool ReadFshLevels(const s3d::FshFile& file, std::uint32_t frame, std::vector<s3d::FshLevel>& levels) {
    return file.DecodeLevels(frame, levels, 0xffffffffu, gd::CurrentRendererFacts().dxt);
}

// Loads the levels into texture `id`. The driver takes B, G, R, A bytes: the levels of pixels are swapped in place.
template <class Driver>
void LoadFshLevels(Driver& driver, std::uint32_t id, std::vector<s3d::FshLevel>& levels) {
    for (std::size_t i = 0; i < levels.size(); ++i) {
        s3d::FshLevel& level = levels[i];
        const auto w = static_cast<std::uint32_t>(level.width), h = static_cast<std::uint32_t>(level.height);
        if (level.blocks) {   // upload formats 8, 9, 10 = DXT1, 3, 5
            driver.LoadTextureLevel(id, static_cast<std::uint32_t>(i), 0, 0, w, h, level.code - 0x60 + 8, 0, w, level.blocks);
            continue;
        }
        for (std::size_t p = 0; p + 3 < level.rgba.size(); p += 4) std::swap(level.rgba[p], level.rgba[p + 2]);
        // upload format 3, pixel type 1 = 32-bit ARGB, little endian (gz/BufferSimGLCache.cpp)
        driver.LoadTextureLevel(id, static_cast<std::uint32_t>(i), 0, 0, w, h, 3, 1, w, level.rgba.data());
    }
}

template <class Driver>
std::uint32_t CreateFshTexture(Driver& driver, std::vector<s3d::FshLevel>& levels) {
    const std::uint32_t format = levels[0].blocks ? levels[0].code - 0x60 + gd::kFmtDXT1 : gd::kFmtARGB8888;
    const std::uint32_t id = driver.CreateTexture(format, static_cast<std::uint32_t>(levels[0].width), static_cast<std::uint32_t>(levels[0].height),
                                                  static_cast<std::uint32_t>(levels.size()), 1);
    scene::NumberByContent(id, levels[0].blocks ? levels[0].blocks : levels[0].rgba.data(), levels[0].Bytes());
    LoadFshLevels(driver, id, levels);
    return id;
}

}  // namespace native
