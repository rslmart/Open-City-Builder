// What the drawing's copy of the terrain has still to hear of (built-in mod "simthread", port): the terrain notes every write to its
// water, flags, texture layers and colours by tile (the altitudes have their own range, cSTETerrain::TakeChangedAltitudes), the
// terrain view the cells it levels. sc4/GroundScene.h owns it and sends what differs. Whoever writes holds the city lock, but of `shown`.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "render/scene/GroundDrawing.h"

namespace sc4 {

struct TerrainFeed {
    int vertsX = 0, vertsZ = 0, tilesX = 0;
    std::vector<std::uint8_t> tiles;   // scene::TerrainPart, by tile
    bool any = false;
    std::map<std::pair<int, int>, scene::LevelCell> levelled;   // by z, x
    std::set<std::pair<int, int>> levelChanged;
    std::vector<std::uint8_t> pipes;   // while the pipes are shown: what their view draws, by the vertex a cell starts at
    // The cells around the rows last drawn without the city, as left, top, right and bottom of 16 bits each; 0: none yet. The drawing's
    // thread writes it, without the lock (NoteShown): a packet's pipes are taken there.
    std::atomic<std::uint64_t> shown{0};
    void NoteShown(const scene::ViewRows& rows) {
        if (!rows.known || rows.rowBegin >= rows.rowEnd) return;
        const auto part = [](int cell) { return static_cast<std::uint64_t>(std::clamp(cell, 0, 0xffff)); };
        shown.store(part(*std::min_element(rows.colStart + rows.rowBegin, rows.colStart + rows.rowEnd)) | part(rows.rowBegin) << 16 |
                        part(*std::max_element(rows.colEnd + rows.rowBegin, rows.colEnd + rows.rowEnd)) << 32 | part(rows.rowEnd) << 48,
                    std::memory_order_relaxed);
    }

    void Resize(int x, int z) {
        vertsX = x;
        vertsZ = z;
        tilesX = (x + scene::kTileSide - 1) >> scene::kTileShift;
        tiles.assign(static_cast<std::size_t>(tilesX) * static_cast<std::size_t>((z + scene::kTileSide - 1) >> scene::kTileShift), 0);
        any = false;
    }
    void Note(int parts, int left, int top, int right, int bottom) {   // vertices, inclusive
        left = std::max(left, 0) >> scene::kTileShift;
        right = std::min(right, vertsX - 1);
        bottom = std::min(bottom, vertsZ - 1);
        for (int z = std::max(top, 0) >> scene::kTileShift; bottom >= 0 && z <= bottom >> scene::kTileShift; ++z)
            for (int x = left; right >= 0 && x <= right >> scene::kTileShift; ++x) {
                tiles[static_cast<std::size_t>(z * tilesX + x)] |= static_cast<std::uint8_t>(parts);
                any = true;
            }
    }
};

}  // namespace sc4
