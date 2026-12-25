// The order the two model passes draw in: the depth key of a model and the original's sort (port: one body for the renderer's
// passes, sc4/Render3D.cpp, and for the drawing without the city lock, render/scene/MoverDrawing.h).
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "s3d/S3DMath.h"

namespace scene {

// dev, SC4_STABLEORDER: a texture counts in the sort by its content. Its driver number depends on the order in which the textures were
// made, so two runs whose pictures are compared may draw overlapping models of different textures in another order.
inline std::atomic<std::uint16_t>* const contentNumbers = std::getenv("SC4_STABLEORDER") ? new std::atomic<std::uint16_t>[0x10000]() : nullptr;   // by driver number
inline void NumberByContent(std::uint32_t texture, const std::uint8_t* pixels, std::size_t bytes) {
    if (!contentNumbers || texture >= 0x10000) return;
    std::uint32_t hash = 2166136261u;
    for (std::size_t i = 0; i < bytes; ++i) hash = (hash ^ pixels[i]) * 16777619u;
    contentNumbers[texture].store(static_cast<std::uint16_t>(((hash ^ (hash >> 16)) & 0x3fff) + 1), std::memory_order_relaxed);
}

// (0x100764240 / 0x100764c54): the projected half extent plus the projected centre, rounded to 1/65535, mixed with the model's own
// sort value: key = round(value * 65535) + (sortValue & 0xffff0000) + sortValue * 0x10000. projection: the gradient of the viewport
// Z along world x / y / z, and the Z of the world origin plus one. The half extent is of the products' absolute values, as in
// Windows (0x007c2eb0).
inline std::uint32_t DepthKey(const cS3DBoundingBox& box, const float projection[4], std::uint32_t sortValue) {
    const float extentX = std::fabs((box.max[0] - box.min[0]) * projection[0]);
    const float extentY = std::fabs((box.max[1] - box.min[1]) * projection[1]);
    const float extentZ = std::fabs((box.max[2] - box.min[2]) * projection[2]);
    const float centreX = (box.min[0] + box.max[0]) * 0.5f * projection[0];
    const float centreY = (box.min[1] + box.max[1]) * 0.5f * projection[1];
    const float centreZ = (box.min[2] + box.max[2]) * 0.5f * projection[2];
    const float value = (extentX + extentY + extentZ) * 0.5f + (centreX + centreY) + centreZ + projection[3];
    const float added = value * 65535.0f + 12582912.0f;   // 1.5 * 2^23: the original's float to int
    if (contentNumbers && sortValue < 0x10000)
        if (const std::uint32_t number = contentNumbers[sortValue].load(std::memory_order_relaxed)) sortValue = number;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &added, sizeof bits);
    return bits - 0x4b400000u + (sortValue & 0xffff0000u) + (sortValue << 16);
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
