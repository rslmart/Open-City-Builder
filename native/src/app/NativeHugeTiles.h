// NativeHugeTiles — Combine and Split on the region screen (phase 14, the 512x512 and 1024x1024 Cities mods). Port-only.
//
// Combine turns a 2x2 block of undeveloped tiles into one of twice the side: four large tiles into a 512x512 tile (`side` 8
// region cells), four 512x512 tiles into a 1024x1024 tile (16). The four saves (a tile may have none) move to
// <region>/Combined Tiles/<x>_<z>/ (1024: <x>_<z>_16/) with parts.txt naming them, and config.bmp gets one yellow 8x8 (1024:
// magenta 16x16) square in place of the four. Nothing else changes, so Split undoes it exactly: the big city's save goes (after
// the player confirms), the four saves move back and their squares return. The first time the combined tile opens without a
// save, its terrain is the four saves' terrain side by side (OpenParts in NativeRegionScreen.cpp, cSTETerrain::LoadCombined).
// A file `pending` is in the tile's folder while either is under way: SettleHugeTiles ends one that was interrupted.
#pragma once

#include <array>
#include <string>
#include <vector>

#include "sc4/Region.h"

namespace native {

// The four tiles of a combined tile, in the order north-west, north-east, south-west, south-east.
struct HugeTileParts {
    std::array<std::string, 4> saves;   // full paths; empty for a tile that had no save
    bool damaged = false;               // the folder is a link, the list is missing or incomplete, or a save it names is not there
};

// The parts kept for the combined tile at (x, z) of the region directory `regionDir` (ending in '/'); false when the tile was
// not combined from saves (a tile painted in config.bmp, or one combined from four tiles without saves).
bool ReadHugeTileParts(const std::string& regionDir, int x, int z, int side, HugeTileParts& out);

// Moves the four tiles' saves (`parts`, order as above, empty = none) to the tile's folder and paints its square at (x, z). The
// region must be shut down around it. False (and the saves moved back) when a step fails.
bool CombineHugeTile(const std::string& regionDir, int x, int z, int side, const HugeTileParts& parts);

// Paints the four squares of the combined tile at (x, z) and moves its parts' saves back into the region directory (a name
// already taken gets " (2)", " (3)" ...). The big city's own save (`citySave`, empty = none) is deleted only once the bitmap is
// written. The region must be shut down around it. False (and nothing changed) when the marker or bitmap cannot be written, or the tile's
// folder is a link. Both flush to the disk what a later step relies on before it.
bool SplitHugeTile(const std::string& regionDir, int x, int z, int side, const std::string& citySave);

// Ends an interrupted Combine or Split in each tile folder that holds `pending`: with the tile in `locations` (just read from the
// region's config.bmp) only the marker goes, else the saves move back. Called when a region opens, before its saves are read.
void SettleHugeTiles(const std::string& regionDir, const std::vector<cISC4Region::cLocation>& locations);

// A new region whose every tile is 512x512 (the new-region dialog's "512x512 tiles" box): config.bmp cleared, `side` squares a
// side (the dialog's 32, 48 or 64), and covered with 8x8 yellow squares (a side that is not a multiple of 8 leaves its last
// rows / columns empty).
bool MakeHugeTileRegion(const std::string& regionDir, int side = 32);

}  // namespace native
