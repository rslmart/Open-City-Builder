// The built-in visual effects' fragment body (phase 21, render/gd/ViewEffects.h), shared by both drivers: the OpenGL driver
// compiles it at run time after its own header, the Vulkan driver's fx.frag includes it. The header declares uScene (a copy
// of the frame), uDepth (the frame's depth), uBloom (bloom.glsl's blurred glow, a quarter of the frame's size), P0..P3
// (ViewEffectParams), fragColor and ROWS_UP (1.0 where gl_FragCoord counts rows upward, OpenGL; -1.0 where downward, Vulkan). gl_FragCoord addresses the frame target
// directly in both (bottom-up rows with OpenGL's bottom-left origin, top-down rows with Vulkan's top-left one), and every
// neighborhood below is symmetric, so the one body serves both.
vec3 sceneAt(vec2 uv) { return texture(uScene, uv).rgb; }
// What the pixel shows (gd::DrawMark): 0 a model's picture, otherwise the ground or a model's solid part (layerAt).
float markAt(vec2 uv) {
    ivec2 size = textureSize(uScene, 0);
    return texelFetch(uScene, clamp(ivec2(uv * vec2(size)), ivec2(0), size - 1), 0).a;
}
// The frame's depth; with anti-aliasing (DEPTH_MULTISAMPLE: uDepth is a sampler2DMS) the first sample of the pixel.
#ifdef DEPTH_MULTISAMPLE
float depthAt(vec2 uv) {
    ivec2 size = textureSize(uDepth);
    return texelFetch(uDepth, clamp(ivec2(uv * vec2(size)), ivec2(0), size - 1), 0).r;
}
#else
float depthAt(vec2 uv) { return texture(uDepth, uv).r; }
#endif

// The depth offset the ground's layer of a pixel was drawn with (gd::DrawMark, gd::LayerOf): -3 the bare terrain, 0 a street or a lot, 2 a decal, 3 a shadow.
// x: the offset; y: how far off it can be, for a pixel that mixes layers (with anti-aliasing: the average of four samples, the depth of one).
vec2 layerAt(float mark) {
    float v = floor(mark * 255.0 + 0.5);
    if (v == 255.0 || v < 140.0 || v == 191.0) return vec2(0.0);   // 191 and below 140: the edge of a model
    if (v == 176.0) return vec2(-3.0, 0.0);
    if (v == 239.0 || v == 165.0) return vec2(2.0, 0.0);
    if (v == 227.0 || v == 213.0 || v == 157.0 || v == 147.0) return vec2(3.0, 0.0);
    if (v == 235.0 || v == 215.0 || v == 216.0 || v == 196.0) return vec2(-1.5, 1.5);   // a street or a lot and the bare terrain beside it
    return v > 213.0 ? vec2(1.5) : vec2(0.0, 3.0);
}
// A beam of light (gd::LayerOf): its depth is not that of anything solid. Also the few pixels of a model's edge that average to as little.
bool isLight(float mark) {
    float v = floor(mark * 255.0 + 0.5);
    return (v > 0.0 && v <= 60.0) || v == 115.0 || v == 108.0 || v == 102.0 || v == 96.0 || v == 79.0 || v == 74.0 || v == 71.0 || v == 66.0;
}
// 0 a model, 1 the bare terrain and what lies on it (water, shadows), 2 a street, a lot or a model's solid part.
int kindOf(float mark) { return mark < 0.5 ? 0 : mark < 0.7 ? 1 : 2; }

// The view distance of a depth-buffer value, from the projection's z and w rows (ortho or perspective alike).
float viewDistance(float depth) {
    float ndc = depth * 2.0 - 1.0;
    return abs((P1.y - P1.w * ndc) / (P1.z * ndc - P1.x));
}

// Ambient occlusion from the depth buffer, after the unsharp masking of the depth (Luft, Colditz and Deussen 2006), in pairs: a
// pixel is compared with the mean of two opposite neighbors, which cancels any plane (the ground slopes across the screen under
// the tilted camera), so only a crease, a pixel farther than the surface around it, is shaded, in proportion to the depth of
// the crease against the neighborhood's size in the world. A pair with a neighbor far in front (a tall tree over the ground
// beside it) does not count, so there is no halo. Background (depth 1) neither shades nor is shaded.
// A model (the frame's alpha is 0, gd::DrawMark) is a picture on a few plain boxes, and the corners between the boxes are not where
// the picture has its own: a pair counts only where a model meets something else. The same goes for the bare terrain and the water, whose slopes
// have shading of their own.
// The ground's layers differ a little in the depth buffer. Each is put back where it belongs first, or the outline of a
// shadow would be shaded like a step in the ground, which shows at night, when the shadow itself is barely visible.
float occlusion(vec2 uv, vec2 texel) {
    float d0 = depthAt(uv);
    if (d0 >= 0.99999) return 0.0;
    float mark0 = markAt(uv);
    if (isLight(mark0)) return 0.0;
    vec2 layer0 = layerAt(mark0) * P3.z;
    float z0 = viewDistance(d0) + layer0.x;
    // world size of one pixel at this distance: perspective (w row = -z) scales with the distance, ortho does not
    float worldPerPixel = 2.0 / (abs(P2.x) * P0.w) * (abs(P1.z) > 0.5 ? z0 : 1.0);
    float radius = P2.y;
    float range = radius * worldPerPixel;   // the neighborhood's size in the world
    int kind = kindOf(mark0);
    float sum = 0.0;
    for (int i = 0; i < 20; ++i) {
        float t = (float(i) + 0.5) / 20.0;
        float r = mix(1.5, radius, sqrt(t));
        float a = float(i) * 2.39996323;   // the golden angle
        vec2 o = vec2(cos(a), ROWS_UP * sin(a)) * r * texel;   // the same neighbors whichever way the API counts rows
        vec2 reach = abs(uv - 0.5) + abs(o);
        if (max(reach.x, reach.y) > 0.5) continue;   // one of the two lies outside the picture
        float da = depthAt(uv + o), db = depthAt(uv - o);
        if (da >= 0.99999 || db >= 0.99999) continue;
        float markA = markAt(uv + o), markB = markAt(uv - o);
        if (isLight(markA) || isLight(markB)) continue;
        int kindA = kindOf(markA), kindB = kindOf(markB);
        if (kind < 2 && kindA == kind && kindB == kind) continue;
        // a model next to the water can be the part of a pier below it, which has the water's depth and its own mark: three steps off
        float below = kind == 1 || kindA == 1 || kindB == 1 ? 3.0 * P3.z * (float(kind == 0) + 0.5 * (float(kindA == 0) + float(kindB == 0))) : 0.0;
        vec2 layerA = layerAt(markA) * P3.z, layerB = layerAt(markB) * P3.z;
        float za = viewDistance(da) + layerA.x, zb = viewDistance(db) + layerB.x;
        float crease = z0 - 0.5 * (za + zb);                 // > 0: the pixel lies behind the surface around it
        float front = max(z0 - za, z0 - zb);                 // the nearer neighbor's lead
        // a crease shallower than a tenth of the neighborhood is rounding, not a corner
        sum += clamp((crease - 0.1 * range - below - layer0.y - 0.5 * (layerA.y + layerB.y)) / (0.25 * range), 0.0, 1.0) * (1.0 - smoothstep(range, 2.5 * range, front));
    }
    return sum / 20.0;
}

// Contrast-adaptive sharpening: the cross of four neighbors pulled away from the pixel, weighted less where the
// neighborhood's contrast is already high (no halos on hard edges, more detail where it is flat).
vec3 sharpened(vec2 uv, vec2 texel, vec3 c) {
    vec3 n = sceneAt(uv + vec2(0.0, texel.y)), s = sceneAt(uv - vec2(0.0, texel.y));
    vec3 e = sceneAt(uv + vec2(texel.x, 0.0)), w = sceneAt(uv - vec2(texel.x, 0.0));
    vec3 lo = min(min(min(n, s), min(e, w)), c), hi = max(max(max(n, s), max(e, w)), c);
    vec3 amount = sqrt(clamp(min(lo, 1.0 - hi) / max(hi, vec3(1e-4)), 0.0, 1.0));
    vec3 weight = amount * (-1.0 / mix(8.0, 5.0, P2.w));
    return clamp((c + (n + s + e + w) * weight) / (1.0 + 4.0 * weight), 0.0, 1.0);
}

// The rest of the anti-aliasing, over the finished picture. The drivers smooth the outlines of models (multisample.glsl), but
// most edges in the city are painted inside a model's picture (balconies, window frames, ledges), stair steps included. The
// gradients around a pixel say whether one clear edge runs through it and in which direction (the structure tensor); such a pixel
// takes the mean color along that edge, which evens out the steps and leaves the contrast across the edge. Where there is no edge,
// or several that cross, the pixel stays as it is. The colors it averages are sharpened first when that effect is on.
vec3 detailAt(vec2 uv, vec2 texel, bool sharpen) {
    vec3 c = sceneAt(uv);
    return sharpen ? sharpened(uv, texel, c) : c;
}
vec3 smoothed(vec2 uv, vec2 texel, bool sharpen) {
    ivec2 at = ivec2(gl_FragCoord.xy), last = textureSize(uScene, 0) - 1;
    float l[25];
    for (int i = 0; i < 25; ++i)
        l[i] = dot(texelFetch(uScene, clamp(at + ivec2(i % 5 - 2, i / 5 - 2), ivec2(0), last), 0).rgb, vec3(0.299, 0.587, 0.114));
    float xx = 0.0, yy = 0.0, xy = 0.0;
    for (int y = 1; y <= 3; ++y)
        for (int x = 1; x <= 3; ++x) {
            int i = y * 5 + x;
            float gx = 0.5 * (l[i + 1] - l[i - 1]), gy = 0.5 * (l[i + 5] - l[i - 5]);
            float weight = float((2 - abs(x - 2)) * (2 - abs(y - 2))) / 16.0;
            xx += weight * gx * gx;
            yy += weight * gy * gy;
            xy += weight * gx * gy;
        }
    vec3 c = detailAt(uv, texel, sharpen);
    float clear = length(vec2(xx - yy, 2.0 * xy)) / (xx + yy + 1e-5);   // 1: one direction only, 0: none
    float amount = smoothstep(0.45, 0.8, clear) * smoothstep(0.02, 0.07, sqrt(xx + yy));
    if (amount <= 0.0) return c;
    float across = 0.5 * atan(2.0 * xy, xx - yy);
    vec2 along = vec2(-sin(across), cos(across)) * texel;
    vec3 mean = c + 0.717 * (detailAt(uv + along, texel, sharpen) + detailAt(uv - along, texel, sharpen)) +
                0.264 * (detailAt(uv + 2.0 * along, texel, sharpen) + detailAt(uv - 2.0 * along, texel, sharpen));
    return mix(c, mean / 2.962, amount);
}

// A gentle grade: a little more contrast around the city's typical mid-dark tones (so the whole picture does not darken),
// vibrance (more saturation where there is little), a touch warmer.
vec3 graded(vec3 c) {
    vec3 g = (c - 0.3) * 1.08 + 0.3;
    float luma = dot(g, vec3(0.299, 0.587, 0.114));
    float sat = max(max(g.r, g.g), g.b) - min(min(g.r, g.g), g.b);
    g = mix(vec3(luma), g, 1.0 + 0.3 * (1.0 - sat));
    g *= vec3(1.035, 1.0, 0.965);
    return clamp(mix(c, g, P3.x), 0.0, 1.0);
}

void main() {
    vec2 texel = P0.xy;
    vec2 uv = gl_FragCoord.xy * texel;
    int flags = int(P0.z + 0.5);
    vec4 scene = texture(uScene, uv);
    vec3 c = scene.rgb;
    if ((flags & 64) != 0) c = smoothed(uv, texel, (flags & 2) != 0);
    else if ((flags & 2) != 0) c = sharpened(uv, texel, c);
    if ((flags & 1) != 0) c *= 1.0 - P2.z * occlusion(uv, texel);
    if ((flags & 8) != 0) c += texture(uBloom, uv).rgb * P3.y;
    if ((flags & 4) != 0) c = graded(c);
    if ((flags & 16) != 0) c *= 0.5;
    if ((flags & 32) != 0) {   // dev: the view distance / 65536 in 24 bits (red the high byte, blue the low), background black
        float d = depthAt(uv);
        float v = d >= 0.99999 ? 0.0 : clamp(viewDistance(d) / 65536.0, 0.0, 1.0) * 16777215.0;
        c = vec3(floor(v / 65536.0), mod(floor(v / 256.0), 256.0), mod(v, 256.0)) / 255.0;
    }
    fragColor = vec4(c, scene.a);
}
