// NativeHugeTiles — Combine and Split on the region screen (phase 14, the 512x512 Cities mod). Port-only.
//
// Combine turns a 2x2 block of undeveloped large tiles into one 512x512 tile: the four saves (a tile may have none) move to
// <region>/Combined Tiles/<x>_<z>/ with parts.txt naming them, and config.bmp gets an 8x8 yellow square in place of the four
// 4x4 blue ones. Nothing else changes, so Split undoes it exactly: the 512 city's save goes (after the player confirms), the
// four saves move back and the blue squares return. The first time the 512 tile opens without a save, its terrain is the
// four saves' terrain side by side (CombinedParts, cSTETerrain::LoadCombined).
#pragma once

#include <array>
#include <string>

namespace native {

// The four large tiles of a combined 512x512 tile, in the order north-west, north-east, south-west, south-east.
struct HugeTileParts {
    std::array<std::string, 4> saves;   // full paths; empty for a tile that had no save
};

// The parts kept for the 512x512 tile at (x, z) of the region directory `regionDir` (ending in '/'); false when the tile was
// not combined from saves (a tile of a region made with 512 tiles, or one combined from four tiles without saves).
bool ReadHugeTileParts(const std::string& regionDir, int x, int z, HugeTileParts& out);

// Moves the four tiles' saves (`parts`, order as above, empty = none) to the Combined Tiles folder and paints the 8x8 square at
// (x, z) yellow. The region must be shut down around it. False (and nothing changed) when a step fails.
bool CombineHugeTile(const std::string& regionDir, int x, int z, const HugeTileParts& parts);

// Paints the four 4x4 squares of the 512x512 tile at (x, z) blue and moves its parts' saves back into the region directory
// (a name already taken gets " (2)", " (3)" ...). The 512 city's own save (`citySave`, empty = none) is deleted only once the
// bitmap is written. The region must be shut down around it. False (and nothing changed) when the bitmap cannot be written.
bool SplitHugeTile(const std::string& regionDir, int x, int z, const std::string& citySave);

// A new region whose every tile is 512x512 (the new-region dialog's "512x512 tiles" box): config.bmp cleared and covered with
// 8x8 yellow squares (a bitmap side that is not a multiple of 8 leaves its last rows / columns empty).
bool MakeHugeTileRegion(const std::string& regionDir);

}  // namespace native
