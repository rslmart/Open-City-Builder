#version 450
#extension GL_GOOGLE_include_directive : require
// Between gd.vert and gd_ms_bounds.frag, for the cutouts drawn with anti-aliasing.
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) in vec4 gColor[];
layout(location = 1) in vec2 gUv0[];
layout(location = 2) in vec2 gUv1[];
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec2 vUv0;
layout(location = 2) out vec2 vUv1;
layout(location = 3) flat out vec4 vBounds;
#include "../../shaders/picture_bounds.glsl"
