// The part of a plain model's draw that needs neither the driver nor the city (port): from the view and the model's own values
// to the matrix the driver loads. SC4DrawContext::RenderModelInstance does it right before it draws; with the built-in mod
// "simthread" it is done ahead, without the city lock, from copies (render/scene/MoverDrawing.h).
#pragma once

#include <cstdint>
#include <cstring>

#include "gz/StreamOps.h"
#include "render/scene/Light.h"
#include "s3d/MeshAndMaterial.h"
#include "s3d/S3DMath.h"

namespace scene {

struct ModelView {
    cS3DTransform transform;      // world to camera
    float unitsPerWorld = 0.0f;   // viewport units per world unit
    bool cullSmall = false;       // leave out models smaller than this many viewport units
    float smallest = 0.0f;
};

struct PreparedModel {
    bool drawn = false;           // false: too small on the screen
    cS3DTransform transform;      // model to camera
    float matrix[16] = {};        // the same as the driver takes it
};

// The light a model takes: the picture's global one, a colour the city worked out (cSC4LightingManager::GetModelLight), or what the
// drawing's own copy of the light gives for its world box when it is drawn (GroundDrawing::ModelLight).
struct TakenLight {
    enum class From : std::uint8_t { Global, Color, Scene } from = From::Global;
    ModelShadow shadow = ModelShadow::Model;
    cS3DVector3 color{0.0f, 0.0f, 0.0f};
    cS3DBoundingBox box{};
};
// SC4ViewUtilities' way from the world to the view's coordinates.
struct ViewProjection {
    float eye[3] = {0.0f, 0.0f, 0.0f};
    float cosYaw = 1.0f, sinYaw = 0.0f, cosPitch = 1.0f, sinPitch = 0.0f;
};
inline void ProjectToView(const ViewProjection& v, float* point) {   // SC4ViewUtilities::ProjectPointToViewCoordinates
    const float dx = point[0] - v.eye[0];
    const float dy = point[1] - v.eye[1];
    const float dz = point[2] - v.eye[2];
    point[0] = v.cosYaw * dx - v.sinYaw * dz;
    const float z1 = dz * v.cosYaw + dx * v.sinYaw;
    point[1] = v.cosPitch * dy - v.sinPitch * z1;
    point[2] = z1 * v.cosPitch + dy * v.sinPitch;
}
// A texture laid over the screen from a point in the view's coordinates on (the scaffolds of a construction site).
inline cS3DMatrix4 ProjectedTexture(const float* point, float scale) {
    cS3DMatrix4 matrix;
    matrix.m[0][0] = scale;
    matrix.m[1][1] = -scale;
    matrix.m[2][2] = scale;
    matrix.m[3][0] = -point[0] * scale;
    matrix.m[3][1] = point[1] * scale;
    matrix.m[3][2] = -point[2] * scale;
    return matrix;
}
// The textures of a material's two layers, read through its bindings.
struct MaterialTextures {
    std::uint32_t id[2] = {0, 0};
};

// s3d::cS3DModelInstanceAnimatedSprite, refreshed for a view.
struct Sprite {
    struct Vertex { float x, y, z; std::uint32_t color; float u, v; };
    Vertex vertices[4];
    std::uint32_t texture = 0;
    std::uint32_t stateValue = 0, stateMask = 0;   // cSC4PackedRenderState
    s3d::SC4DrawAttributes attributes;
    TakenLight light;
};

// The change counter is no part of the value.
inline bool SameTransform(const cS3DTransform& a, const cS3DTransform& b) {
    return a.flags == b.flags && a.scale == b.scale && std::memcmp(a.rotation, b.rotation, sizeof a.rotation) == 0 &&
           std::memcmp(a.translation, b.translation, sizeof a.translation) == 0;
}
inline bool SameView(const ModelView& a, const ModelView& b) {
    return SameTransform(a.transform, b.transform) && a.unitsPerWorld == b.unitsPerWorld && a.cullSmall == b.cullSmall &&
           a.smallest == b.smallest;
}

inline float LargestExtent(const cS3DBoundingBox& box) {
    // The original scans four floats starting at the z extent; slots 3 and 4 are another stack dword and the uninitialised
    // slot after it, so only the three real extents are used here.
    float largest = box.max[0] - box.min[0];
    if (box.max[1] - box.min[1] > largest) largest = box.max[1] - box.min[1];
    if (box.max[2] - box.min[2] > largest) largest = box.max[2] - box.min[2];
    return largest;
}

inline void BuildModelViewMatrix(const cS3DTransform& view, float out[16]) {
    const float factor = (view.flags & nS3D::kTransformScale) != 0 ? view.scale : 1.0f;
    const float(*r)[3] = view.rotation;
    out[0] = r[0][0] * factor;    out[1] = r[1][0] * factor;    out[2] = r[2][0] * factor;    out[3] = 0.0f;
    out[4] = r[0][1] * factor;    out[5] = r[1][1] * factor;    out[6] = r[2][1] * factor;    out[7] = 0.0f;
    out[8] = r[0][2] * factor;    out[9] = r[1][2] * factor;    out[10] = r[2][2] * factor;   out[11] = 0.0f;
    out[12] = view.translation[0];
    out[13] = view.translation[1];
    out[14] = view.translation[2];
    out[15] = 1.0f;
}

// Port: a building's flat base lies exactly on its lot's surface, and of two surfaces at the same depth the one drawn later has to show.
// The rounding of a model's own matrix would break that tie either way from row to row, seen as thin strips of the other surface. Models
// are therefore one centimeter closer to the camera, which has no perspective: only the depth changes.
constexpr float kModelDepthStep = 0.01f;

// largestExtent: of the model's world bounds; only read when small models are left out.
inline void PrepareModel(const ModelView& view, const cS3DTransform& model, float largestExtent, PreparedModel& out) {
    out.drawn = !(view.cullSmall && largestExtent * view.unitsPerWorld < view.smallest);
    if (!out.drawn) return;
    out.transform = view.transform;
    nS3D::MultiplyTransform(out.transform, model);
    BuildModelViewMatrix(out.transform, out.matrix);
    out.matrix[14] += kModelDepthStep;
}

}  // namespace scene
