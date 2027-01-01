// Where a ray meets the terrain: the walks, written once over a source of heights. The live terrain is one source, the drawing's
// own copy another (scene::GroundDrawing::Surface, built-in mod "simthread").
// A source has CellsX() and CellsZ(), and per vertex Altitude(x, z), WaterDepth(x, z) and Flipped(x, z): the cell's other diagonal.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "s3d/S3DMath.h"
#include "sc4/GeometryUtilities.h"
#include "sc4/cSTETerrain.h"

namespace sc4 {

struct LiveSurface {
    explicit LiveSurface(const cSTETerrain& terrain)
        : cellsX(static_cast<int>(terrain.CellCountX())), cellsZ(static_cast<int>(terrain.CellCountZ())), vertices(terrain.Vertices().data()),
          water(terrain.WaterDepth().data()) {}
    int CellsX() const { return cellsX; }
    int CellsZ() const { return cellsZ; }
    float Altitude(int x, int z) const { return vertices[Index(x, z)].altitude; }
    float WaterDepth(int x, int z) const { return water[Index(x, z)]; }
    bool Flipped(int x, int z) const { return (vertices[Index(x, z)].flags & (kVertexFlipInternal | kVertexFlipExternal)) != 0; }

    int cellsX, cellsZ;
    const cSTETerrain::Vertex* vertices;
    const float* water;

private:
    std::size_t Index(int x, int z) const { return static_cast<std::size_t>(z) * static_cast<std::size_t>(cellsX + 1) + static_cast<std::size_t>(x); }
};

// cSTETerrain::GetAltitude: the altitude between the vertices (always over the even diagonal, as the original).
template <class Surface>
float AltitudeBetween(const Surface& surface, float x, float z) {
    const auto cell = [](float at, int cells) {
        return static_cast<int>(std::min(static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(at * 0.0625f))), static_cast<std::uint32_t>(cells - 1)));
    };
    const int cx = cell(x, surface.CellsX()), cz = cell(z, surface.CellsZ());
    const float h00 = surface.Altitude(cx, cz);
    const float fx = x - static_cast<float>(cx) * 16.0f;
    const float fz = z - static_cast<float>(cz) * 16.0f;
    const float lo = fx <= fz ? fx : fz;
    const float hi = fz < fx ? fx : fz;
    const float hMid = fx <= fz ? surface.Altitude(cx, cz + 1) : surface.Altitude(cx + 1, cz);
    const float h11 = surface.Altitude(cx + 1, cz + 1);
    return ((hMid - h00) * hi + (h11 - hMid) * lo) * 0.0625f + h00;
}

// cSTETerrainView3D::Pick (0x10074da8e): cell by cell along the ray's larger axis, both triangles of each cell. `cell`: the one hit.
template <class Surface>
bool PickCells(const Surface& surface, const float* origin, const float* dir, float* out, bool includeWater, int (&cell)[2]) {
    const int cellsX = surface.CellsX(), cellsZ = surface.CellsZ();
    const float sizeX = static_cast<float>(cellsX) * 16.0f, sizeZ = static_cast<float>(cellsZ) * 16.0f;
    const float boxMin[3] = {0.0f, -32768.0f, 0.0f}, boxMax[3] = {sizeX, 32768.0f, sizeZ};   // ptCityBoundingBoxMin @0x100a29ee0
    float entry[3] = {origin[0], origin[1], origin[2]};
    if (!SC4GeometryUtilities::RayIntersectsBoundingBox(origin, dir, boxMin, boxMax, entry)) return false;
    // Nudge the entry point 4 m inside the city, then walk cell by cell along the dominant axis.
    float fx = (entry[0] + (entry[0] < sizeX * 0.5f ? 4.0f : -4.0f)) * 0.0625f;
    float fz = (entry[2] + (entry[2] < sizeZ * 0.5f ? 4.0f : -4.0f)) * 0.0625f;
    const float adx = std::fabs(dir[0]), adz = std::fabs(dir[2]);
    float step[2];
    if (adx <= adz) { step[0] = adz == 0.0f ? 0.0f : adx / adz; step[1] = 1.0f; }
    else { step[0] = 1.0f; step[1] = adz / adx; }
    if (dir[0] < 0.0f) step[0] = -step[0];
    if (dir[2] < 0.0f) step[1] = -step[1];
    const auto height = [&](int x, int z) {
        const float y = surface.Altitude(x, z);
        if (!includeWater) return y;
        const float w = surface.WaterDepth(x, z);
        return (std::fabs(w) + w) * 0.5f + y;
    };
    // The original walks 0x300 cells at most. Port: a 1024 city's eye is 16384 m out and may be more cells than that from the ground
    // it looks at; a walk across a whole city takes its cells plus one, so no smaller city reaches the end of either count.
    const int most = std::max(0x300, std::max(cellsX, cellsZ) + 1);
    for (int iter = 0; iter < most; ++iter) {
        const std::int32_t cx = static_cast<std::int32_t>(fx), cz = static_cast<std::int32_t>(fz);
        if (cx < 0 || cz < 0 || cx >= cellsX || cz >= cellsZ) return false;
        for (int side = -1; side <= 1; ++side) {   // the cell and its neighbours across the walk
            const std::int32_t ux = adx <= adz ? cx : cx + side, uz = adx <= adz ? cz + side : cz;
            if (ux < 0 || uz < 0 || ux >= cellsX || uz >= cellsZ) continue;
            const float x0 = ux * 16.0f, z0 = uz * 16.0f, x1 = (ux + 1) * 16.0f, z1 = (uz + 1) * 16.0f;
            const float P0[3] = {x0, height(ux, uz), z0}, P1[3] = {x0, height(ux, uz + 1), z1}, P2[3] = {x1, height(ux + 1, uz + 1), z1},
                        P3[3] = {x1, height(ux + 1, uz), z0};
            const bool hit = !surface.Flipped(ux, uz) ? SC4GeometryUtilities::RayIntersectsTriangle(origin, dir, P0, P1, P2, out) ||
                                                            SC4GeometryUtilities::RayIntersectsTriangle(origin, dir, P0, P2, P3, out)
                                                      : SC4GeometryUtilities::RayIntersectsTriangle(origin, dir, P0, P1, P3, out) ||
                                                            SC4GeometryUtilities::RayIntersectsTriangle(origin, dir, P3, P1, P2, out);
            if (!hit) continue;
            cell[0] = ux;
            cell[1] = uz;
            return true;
        }
        fx += step[0];
        fz += step[1];
    }
    return false;
}

// The camera's pick (port): where the line through `origin` along `direction` goes under the ground. altitude(x, z): the ground there.
template <class Altitude>
bool MarchDown(int cellsX, int cellsZ, Altitude&& altitude, const cS3DVector3& origin, const cS3DVector3& direction, cS3DVector3& hit) {
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (length <= 0.0f || direction.y >= 0.0f) return false;
    const cS3DVector3 d{direction.x / length, direction.y / length, direction.z / length};
    const float sizeX = static_cast<float>(cellsX) * 16.0f, sizeZ = static_cast<float>(cellsZ) * 16.0f;
    auto above = [&](float t) {
        const float x = origin.x + d.x * t, y = origin.y + d.y * t, z = origin.z + d.z * t;
        // outside the city there is no ground: the line is above it
        if (x < 0.0f || z < 0.0f || x >= sizeX || z >= sizeZ) return 1.0f;
        return y - altitude(x, z);
    };
    // walk down the line from well above the terrain until it goes under, then halve the step. The camera asks from its own
    // plane, thousands of metres up: the walk goes on until the line is below the lowest possible ground (altitude 0).
    const float to = std::max(6000.0f, (origin.y + 16.0f) / -d.y);
    float t = -6000.0f, step = 8.0f;
    if (above(t) <= 0.0f) return false;
    while (above(t + step) > 0.0f) {
        t += step;
        if (t > to) return false;
    }
    for (int i = 0; i < 20; ++i) {
        step *= 0.5f;
        if (above(t + step) > 0.0f) t += step;
    }
    hit = cS3DVector3{origin.x + d.x * t, origin.y + d.y * t, origin.z + d.z * t};
    return true;
}

}  // namespace sc4
