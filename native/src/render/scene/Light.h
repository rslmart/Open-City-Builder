// The city's light as plain values (port): the colour of a direction, of a normal at a place under the hills' shadow, and of a
// model. There is one body for both owners: cSC4LightingManager itself, over its live state, and, with the built-in mod
// "simthread", the drawing's own copy (GroundDrawing.h, without the city lock). The addresses are the original's.
//
// A source has: Crest(index, crest) (false: outside the hills' crest array) and Normal(x, z), the terrain's interpolated normal.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "gz/StreamOps.h"

namespace scene {

// The colour byte of a light from 0 to 1 (the original's rounding, see LightingManager.cpp).
inline std::uint8_t LightByte(float v) {
    const float biased = v + 49152.0f;
    std::uint32_t i;
    std::memcpy(&i, &biased, sizeof i);
    i -= 0x47400000u;
    return static_cast<std::uint8_t>(i - (i >> 8));
}

// floor(x) as the original computes it: (int)(x - 0.5 + 12582912.0) with one correction step for exact values
// (0x100779fe4, 0x10077a334, 0x10077a6e8, ...). The magic add rounds to nearest-even, so the sequence is exactly floor for every
// input the game passes (positive cell coordinates and texture coordinates).
inline std::int32_t LightFloor(float v) {
    const float biased = v - 0.5f + 12582912.0f;
    std::int32_t rounded;
    std::memcpy(&rounded, &biased, sizeof rounded);
    rounded -= 0x4b400000;
    return static_cast<float>(rounded + 1) == v ? rounded + 1 : rounded;
}

// The clamp every terrain query makes: min(value, extent - 0.001) with the difference computed in double precision, then 0 for
// negatives (0x1007784c9, 0x100778a90).
inline float ClampToTerrain(float value, float extent) {
    const float maximum = static_cast<float>(static_cast<double>(extent) - 0.001);
    const float clamped = value <= maximum ? value : maximum;
    return value < 0.0f ? 0.0f : clamped;
}

// cSTETerrain::GetLerpedNormal's body, for a place on the map: at(x, z, axis) is the vertex's normal.
template <class At>
cS3DVector3 LerpedNormal(float x, float z, At&& at) {
    const float gx = x * 0.0625f, gz = z * 0.0625f;
    const int cx = static_cast<int>(gx), cz = static_cast<int>(gz);
    const float fx = gx - static_cast<float>(cx), fz = gz - static_cast<float>(cz);
    float n[3];
    for (int k = 0; k < 3; ++k) {
        const float a = at(cx, cz, k), c = at(cx, cz + 1, k);
        const float top = (at(cx + 1, cz, k) - a) * fx + a;
        const float bottom = (at(cx + 1, cz + 1, k) - c) * fx + c;
        n[k] = (bottom - top) * fz + top;
    }
    const float inverse = 1.0f / std::sqrt(n[2] * n[2] + n[1] * n[1] + n[0] * n[0]);
    return {n[0] * inverse, n[1] * inverse, n[2] * inverse};
}

// What the light is worked out with besides its state: the lighting exemplar's values (LightingTunables adds the rest).
struct LightTuning {
    float modelTerrainShadowAmount = 0.6f;       // kModelTerrainShadowAmount @ 0x100b17a2c
    float floraTerrainShadowAmount = 0.6f;       // kFloraTerrainShadowAmount @ 0x100b17a30
    float automataTerrainShadowAmount = 0.6f;    // kAutomataTerrainShadowAmount @ 0x100b17a34
    float hillShadowStrength = 1.0f;             // kHillShadowStrength @ 0x100b17a64
    bool useEnvironmentMap = true;               // kUseEnvironmentMap @ 0x100b17a50
    bool testTerrainShadowing = false;           // kTestTerrainShadowing @ 0x100b91125
    friend bool operator==(const LightTuning&, const LightTuning&) = default;
};

struct LightMap {   // a colour map; no pixels: there is none
    const std::uint32_t* pixels = nullptr;
    std::size_t count = 0;
    std::uint32_t width = 0, height = 0;
    std::int32_t stride = 0;
    friend bool operator==(const LightMap&, const LightMap&) = default;
};

// The manager's state (the offsets are its own).
struct Light {
    float rotation[4] = {0, 0, 0, 0};                     // +0xb8 (cos, -sin, sin, cos)
    cS3DVector3 diffuse{0, 0, 0}, side{0, 0, 0};          // +0x88, +0x94: rotated with the view
    cS3DVector3 global{1, 1, 1};                          // +0xc8
    float width = 0.0f, depth = 0.0f;                     // +0x188, +0x18c: the terrain's, in metres
    float inverseCellSize = 0.0f;                         // +0x194
    std::int32_t strideX = 0, strideZ = 0, base = 0;      // +0x22c..: the crest array's place of a vertex
    bool hillShadows = false;                             // +0x238
    bool terrain = false;                                 // there is a terrain map (+0x20)
    LightMap maps[2];                                     // +0x100, +0x108
    std::int32_t CrestIndex(float x, float z) const {
        return LightFloor(z * inverseCellSize) * strideZ + base + LightFloor(x * inverseCellSize) * strideX;
    }
};
inline bool SameVector(const cS3DVector3& a, const cS3DVector3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
// What the clock changes of the light: beside the colour that all is multiplied with, the terrain's floor (its second light colour, which the
// city works out with the first) and scatter colours, and how far the water has its night colours.
struct Daylight {
    cS3DVector3 global{1, 1, 1}, floor{0, 0, 0}, scatter{0, 0, 0};
    float night = 0.0f;
};
inline bool SameLight(const Light& a, const Light& b) {
    return std::equal(a.rotation, a.rotation + 4, b.rotation) && SameVector(a.diffuse, b.diffuse) && SameVector(a.side, b.side) &&
           SameVector(a.global, b.global) && a.width == b.width && a.depth == b.depth && a.inverseCellSize == b.inverseCellSize &&
           a.strideX == b.strideX && a.strideZ == b.strideZ && a.base == b.base && a.hillShadows == b.hillShadows &&
           a.terrain == b.terrain && std::equal(a.maps, a.maps + 2, b.maps);
}

inline cS3DVector3 LightTexel(std::uint32_t pixel) {
    return {static_cast<float>(pixel & 0xffu) * 0.003921569f, static_cast<float>((pixel >> 8) & 0xffu) * 0.003921569f,
            static_cast<float>((pixel >> 16) & 0xffu) * 0.003921569f};
}
// The texel of a rotated direction with this map's size, floored; false: none.
inline bool LightCell(const LightMap& size, float p, float q, std::size_t& x, std::size_t& y) {
    std::int32_t ix = LightFloor(static_cast<float>(static_cast<double>(size.width) * ((static_cast<double>(p) + 1.0) * 0.5)));
    std::int32_t iy = LightFloor(static_cast<float>(static_cast<double>(size.height) * ((static_cast<double>(q) + 1.0) * 0.5)));
    if (static_cast<std::uint32_t>(ix) >= size.width) ix = static_cast<std::int32_t>(size.width) - 1;
    if (static_cast<std::uint32_t>(iy) >= size.height) iy = static_cast<std::int32_t>(size.height) - 1;
    x = static_cast<std::size_t>(ix);
    y = static_cast<std::size_t>(iy);
    return ix >= 0 && iy >= 0;
}

// GetColor(direction) @ 0x100779fe4: rotate the direction into the view frame (x and z only), then either sample the first colour
// map or combine two directional lobes over a 0.05 ambient base. Everything is clamped to 1.
inline cS3DVector3 LightColor(const Light& light, const LightTuning& tuning, const cS3DVector3& direction) {
    const float rotatedX = light.rotation[1] * direction.z + light.rotation[0] * direction.x;
    const float rotatedZ = light.rotation[3] * direction.z + light.rotation[2] * direction.x;
    cS3DVector3 result{0, 0, 0};
    const LightMap& map = light.maps[0];
    if (tuning.useEnvironmentMap && map.count != 0) {
        std::size_t x = 0, y = 0;
        if (!LightCell(map, rotatedX, rotatedZ, x, y)) return result;
        const std::size_t index = y * static_cast<std::size_t>(map.stride) + x;
        if (index >= map.count) return result;
        result = LightTexel(map.pixels[index]);
    } else {
        // First lobe: the side direction. r and g get dot + 0.05, b gets 0.8 * dot + 0.05.
        const float dot = light.side.y * direction.y + light.side.x * rotatedX + light.side.z * rotatedZ;
        result = {0.05f, 0.05f, 0.05f};
        if (0.0f < dot) result = {dot + 0.05f, dot + 0.05f, 0.8f * dot + 0.05f};
        // Second lobe: the diffuse direction; r unchanged, g += 0.1 * dot, b += 0.5 * dot.
        const float diffuseDot = light.diffuse.y * direction.y + light.diffuse.x * rotatedX + light.diffuse.z * rotatedZ;
        if (0.0f < diffuseDot) {
            result.y = result.y + 0.1f * diffuseDot;
            result.z = result.z + 0.5f * diffuseDot;
        }
    }
    if (1.0f < result.x) result.x = 1.0f;
    if (1.0f < result.y) result.y = 1.0f;
    if (1.0f < result.z) result.z = 1.0f;
    return result;
}

// GetModelColor @ 0x1007788e6: samples the *second* colour map with the *first* map's size (a quirk). Without a map it falls back
// to GetColor(direction). y is ignored, which is why the -Y directional light equals +Y.
inline cS3DVector3 LightModelColor(const Light& light, const LightTuning& tuning, const cS3DVector3& direction) {
    const LightMap &first = light.maps[0], &second = light.maps[1];
    const float p = light.rotation[1] * direction.z + light.rotation[0] * direction.x;
    const float q = light.rotation[3] * direction.z + light.rotation[2] * direction.x;
    std::size_t x = 0, y = 0;
    if (tuning.useEnvironmentMap && first.pixels && second.count != 0 && LightCell(first, p, q, x, y)) {
        const std::size_t index = y * static_cast<std::size_t>(second.stride) + x;
        if (index < second.count) return LightTexel(second.pixels[index]);
    }
    return LightColor(light, tuning, direction);
}

// The normal bent towards the diffuse light by how far the hills' crest stands above the place.
inline cS3DVector3 BendNormal(const Light& light, const LightTuning& tuning, const cS3DVector3& normal, float above) {
    if (!(0.0f < above)) return normal;
    const float height = static_cast<float>(static_cast<double>(above * tuning.hillShadowStrength) * 0.01);
    const cS3DVector3 bent{normal.x + light.diffuse.x * height, height * light.diffuse.y + normal.y, normal.z + light.diffuse.z * height};
    float lengthSquared = bent.y * bent.y + bent.x * bent.x;
    lengthSquared = bent.z * bent.z + lengthSquared;
    if (!(0.0f < lengthSquared)) return normal;
    const float inverse = 1.0f / std::sqrt(lengthSquared);
    return {bent.x * inverse, bent.y * inverse, bent.z * inverse};
}

// GetColor(normal, position) @ 0x10077a334.
template <class Source>
cS3DVector3 LightColorAt(const Light& light, const LightTuning& tuning, const Source& source, const cS3DVector3& normal, const cS3DVector3& position) {
    float crest = 0.0f;
    if (!light.hillShadows || !source.Crest(light.CrestIndex(position.x, position.z), crest)) return LightColor(light, tuning, normal);
    return LightColor(light, tuning, BendNormal(light, tuning, normal, crest - position.y));
}

// GetModelLight @ 0x100778062, from the model's world box and whose amount of terrain shadow it takes. The direction comes from the
// hills' crest or, without hill shadows, from the terrain's normals around the box; the colour is
// (modelColour + (1 - modelColour) * (1 - amount)) * globalLight.
enum class ModelShadow : std::uint8_t { Model, Flora, Automata, Bridge };   // Bridge: a network piece lit without the terrain's shadow
template <class Source>
cS3DVector3 ModelLight(const Light& light, const LightTuning& tuning, const Source& source, const cS3DBoundingBox& box, ModelShadow shadow) {
    const float amount = shadow == ModelShadow::Flora      ? tuning.floraTerrainShadowAmount
                         : shadow == ModelShadow::Automata ? tuning.automataTerrainShadowAmount
                                                           : tuning.modelTerrainShadowAmount;
    const float averageX = (box.min[0] + box.max[0]) * 0.5f, averageZ = (box.min[2] + box.max[2]) * 0.5f;
    cS3DVector3 direction{0.0f, 1.0f, 0.0f};
    if (shadow == ModelShadow::Bridge) {
    } else if (tuning.testTerrainShadowing) {   // the debug path: the box centre folded into 0..1 by fmod 256
        return {std::fmod(averageX, 256.0f) * 0.00390625f, std::fmod(averageZ, 256.0f) * 0.00390625f, 1.0f};
    } else if (light.hillShadows) {
        float crest = 0.0f;
        if (0.0f <= averageX && 0.0f <= averageZ && averageX < light.width && averageZ < light.depth &&
            source.Crest(light.CrestIndex(averageX, averageZ), crest))
            direction = BendNormal(light, tuning, direction, crest - (box.min[1] + box.max[1]) * 0.5f);
    } else if (light.terrain) {
        const auto normal = [&](float x, float z) { return source.Normal(ClampToTerrain(x, light.width), ClampToTerrain(z, light.depth)); };
        const float spanX = box.max[0] - box.min[0], spanZ = box.max[2] - box.min[2];
        if (50.0f <= (spanZ > spanX ? spanZ : spanX)) {   // the average of the box's four corners
            direction = normal(box.min[0], box.min[2]);
            for (const cS3DVector3& n : {normal(box.min[0], box.max[2]), normal(box.max[0], box.min[2]), normal(box.max[0], box.max[2])})
                direction = {direction.x + n.x, direction.y + n.y, direction.z + n.z};
            direction = {direction.x * 0.25f, direction.y * 0.25f, direction.z * 0.25f};
        } else {
            direction = normal(averageX, averageZ);
        }
    } else {
        direction = {0.0f, 0.0f, 0.0f};
    }
    const cS3DVector3 model = LightModelColor(light, tuning, direction);
    const float scale = 1.0f - amount;
    return {((1.0f - model.x) * scale + model.x) * light.global.x, ((1.0f - model.y) * scale + model.y) * light.global.y,
            ((1.0f - model.z) * scale + model.z) * light.global.z};
}

}  // namespace scene
