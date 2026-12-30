// The order the two model passes draw in: the depth key of a model and the original's sort (port: one body for the renderer's
// passes, sc4/Render3D.cpp, and for the drawing without the city lock, render/scene/MoverDrawing.h). Also what stands for a texture
// where its number decides an order.
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "s3d/S3DMath.h"

namespace scene {

// dev, SC4_STABLEORDER: a texture counts in every order by its content (a hash, by driver number; 0: not known). Its driver number depends
// on the order in which the textures were made and on which were released, so two runs whose pictures are compared may draw overlapping
// models of different textures in another order. Null: not asked for.
inline std::atomic<std::uint32_t>* const contentNumbers = std::getenv("SC4_STABLEORDER") ? new std::atomic<std::uint32_t>[0x10000]() : nullptr;
inline void NumberByContent(std::uint32_t texture, const std::uint8_t* pixels, std::size_t bytes) {
    if (!contentNumbers || texture >= 0x10000) return;
    std::uint32_t hash = 2166136261u;
    for (std::size_t i = 0; i < bytes; ++i) hash = (hash ^ pixels[i]) * 16777619u;
    contentNumbers[texture].store(hash ? hash : 1, std::memory_order_relaxed);
}
// What a texture counts as among others: its number, unless its content is asked for.
inline std::uint32_t TextureOrder(std::uint32_t texture) {
    const std::uint32_t content = contentNumbers && texture < 0x10000 ? contentNumbers[texture].load(std::memory_order_relaxed) : 0;
    return content ? content : texture;
}

// The sort value of a thing that let its texture go: the number may be another texture's by its next draw. It is `id` then, as before a
// first texture. SC4_STABLEORDER: the content stays, as the picture this one is compared with still has the texture. SC4_SCENECHECK:
// the number stays, for a freed one is not given out again there (render/gd/TextureTable.h) and the city's own model has it still.
constexpr std::uint32_t kLetGo = 0xc0de0000u;   // SC4_STABLEORDER only: the low half is what ContentSortValue gave
inline std::uint32_t ContentSortValue(std::uint32_t sortValue) {
    if ((sortValue & 0xffff0000u) == kLetGo) return sortValue & 0xffffu;
    const std::uint32_t content = TextureOrder(sortValue);
    return content == sortValue ? sortValue : ((content ^ (content >> 16)) & 0x3fff) + 1;
}
inline const bool freedNumbersStay = std::getenv("SC4_SCENECHECK") != nullptr;
inline std::uint32_t SortValueWithout(std::uint32_t sortValue, std::uint32_t id) {
    if (freedNumbersStay) return sortValue;
    if (!contentNumbers) return id;
    const std::uint32_t content = ContentSortValue(sortValue);
    return content == sortValue ? id : kLetGo | content;
}

// (0x100764240 / 0x100764c54): the projected half extent plus the projected centre, rounded to 1/65535, mixed with the model's own
// sort value: key = round(value * 65535) + (sortValue & 0xffff0000) + sortValue * 0x10000. projection: the gradient of the viewport
// Z along world x / y / z, and the Z of the world origin plus one. The half extent is of the products' absolute values, as in
// Windows (0x007c2eb0).
inline std::uint32_t DepthOf(const cS3DBoundingBox& box, const float projection[4]) {   // round(value * 65535)
    const float extentX = std::fabs((box.max[0] - box.min[0]) * projection[0]);
    const float extentY = std::fabs((box.max[1] - box.min[1]) * projection[1]);
    const float extentZ = std::fabs((box.max[2] - box.min[2]) * projection[2]);
    const float centreX = (box.min[0] + box.max[0]) * 0.5f * projection[0];
    const float centreY = (box.min[1] + box.max[1]) * 0.5f * projection[1];
    const float centreZ = (box.min[2] + box.max[2]) * 0.5f * projection[2];
    const float value = (extentX + extentY + extentZ) * 0.5f + (centreX + centreY) + centreZ + projection[3];
    const float added = value * 65535.0f + 12582912.0f;   // 1.5 * 2^23: the original's float to int
    std::uint32_t bits = 0;
    std::memcpy(&bits, &added, sizeof bits);
    return bits - 0x4b400000u;
}
inline std::uint32_t DepthKey(const cS3DBoundingBox& box, const float projection[4], std::uint32_t sortValue) {
    if (contentNumbers) sortValue = ContentSortValue(sortValue);
    return DepthOf(box, projection) + (sortValue & 0xffff0000u) + (sortValue << 16);
}

// cModelSort<cSortModelsFrontToBack>::sort (GOG 0x007c56d0, partition 0x007c3950) and cModelSort<cSortModelsBackToFront>::sort
// (GOG 0x007c5710, partition 0x007c3a10). A quicksort with a middle pivot: the element at (count - 1) / 2 goes to the front,
// every later element that sorts before it is swapped down to the next free place (front to back: a greater key, back to
// front: a smaller one, both unsigned), the pivot goes to the last such place, the left part is sorted by recursion and the
// right part by the loop. Equal keys keep the order this gives them, as in the original.
template <class Entry>
void SortByKey(Entry* list, int count, bool frontToBack) {
    while (count - 1 > 0) {
        std::swap(list[0], list[(count - 1) / 2]);
        const std::uint32_t pivot = list[0].key;
        int position = 0;
        for (int j = 1; j < count; ++j) {
            const bool before = frontToBack ? pivot < list[j].key : list[j].key < pivot;
            if (before) std::swap(list[++position], list[j]);
        }
        std::swap(list[0], list[position]);
        SortByKey(list, position, frontToBack);
        list += position + 1;
        count -= position + 1;
    }
}

}  // namespace scene
