#version 450
#extension GL_GOOGLE_include_directive : require
#define GD_MULTISAMPLE 1
#define PICTURE_BOUNDS 1
layout(location = 3) flat in vec4 vBounds;
#include "gd_body.glsl"
