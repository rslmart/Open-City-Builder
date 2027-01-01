// Anti-aliasing (render/gd/ViewEffects.h, AntiAliasing), shared by both drivers' fragment shaders. The includer declares vColor,
// vUv0, vUv1, t0, t1, STAGE0, STAGE1, ALPHA_TEST, SAMPLES, CUTOUT, shade() and alphaPasses().
//
// Multisampling smooths the edges of polygons. Most outlines in the city are not polygon edges: a building, a tree or a fence is a
// picture on a simple shape, cut out by the alpha test. So the alpha test runs at every sample's own position here, and the
// samples that fail it are taken out of the pixel's coverage. A pixel every sample of which passes keeps the color it has
// without anti-aliasing (one texture read at its center), so the inside of a picture does not change; a pixel on an outline
// takes the mean color of the samples that are part of the picture.
vec2 sampleOffset(int i) {   // from the pixel's center, in pixels, in gl_FragCoord's directions
#ifdef SAMPLE_OFFSETS
    const vec2 offsets[SAMPLES] = vec2[SAMPLES](SAMPLE_OFFSETS);
    return offsets[i];
#else   // Vulkan's standard sample locations
    if (SAMPLES == 2) return i == 0 ? vec2(0.25) : vec2(-0.25);
    if (SAMPLES == 4) {
        const vec2 four[4] = vec2[4](vec2(-0.125, -0.375), vec2(0.375, -0.125), vec2(-0.375, 0.125), vec2(0.125, 0.375));
        return four[i];
    }
    const vec2 eight[8] = vec2[8](vec2(0.0625, -0.1875), vec2(-0.0625, 0.1875), vec2(0.3125, 0.0625), vec2(-0.1875, -0.3125),
                                  vec2(-0.3125, 0.3125), vec2(-0.4375, -0.0625), vec2(0.1875, 0.4375), vec2(0.4375, -0.4375));
    return eight[i];
#endif
}
vec4 shadeAt(vec2 o, vec4 dcx, vec4 dcy, vec2 d0x, vec2 d0y, vec2 d1x, vec2 d1y) {
    vec4 texel0 = STAGE0 != 0 ? textureGrad(t0, vUv0 + d0x * o.x + d0y * o.y, d0x, d0y) : vec4(0.0);
    vec4 texel1 = STAGE1 != 0 ? textureGrad(t1, vUv1 + d1x * o.x + d1y * o.y, d1x, d1y) : vec4(0.0);
    return shade(clamp(vColor + dcx * o.x + dcy * o.y, 0.0, 1.0), texel0, texel1);
}
// The rest is for a cutout (CUTOUT: an opaque picture whose first texture's alpha is a mask of whole texels, on or off).
//
// The blend stays inside the picture's own copy of the texture (`tile`, the whole part of its coordinates): the textures repeat, and a
// read across the end would mix in the opposite edge. Large pictures are cut into tiles, and that would show as a line between two of them.
// It also stays inside the part of the texture that the triangle shows (PICTURE_BOUNDS: vBounds, from picture_bounds.glsl or GLGDriver.cpp's vertex shader): the picture next
// to it in the same texture would show as a line at the triangle's edge.
vec2 tile = vec2(0.0);
vec2 inTile(vec2 uv, vec2 size) {
    uv = clamp(uv, tile + 0.5 / size, tile + 1.0 - 0.5 / size);
#ifdef PICTURE_BOUNDS
    vec2 from = ceil(vBounds.xy * size - 0.5), to = max(floor(vBounds.zw * size + 0.5), from + 1.0);   // whole texels
    uv = clamp(uv, (from + 0.5) / size, (to - 0.5) / size);
#endif
    return uv;
}
// A texel's color counts by its alpha, so the hidden texels around the picture (mostly black) do not darken its outline.
vec4 visibleTexel(vec2 uv, vec4 plain) {
    if (plain.a > 0.999) return plain;
    vec2 size = vec2(textureSize(t0, 0)), at = uv * size - 0.5, corner = floor(at), f = at - corner;
    vec4 a = textureLod(t0, inTile((corner + vec2(0.5, 0.5)) / size, size), 0.0), b = textureLod(t0, inTile((corner + vec2(1.5, 0.5)) / size, size), 0.0);
    vec4 c = textureLod(t0, inTile((corner + vec2(0.5, 1.5)) / size, size), 0.0), d = textureLod(t0, inTile((corner + vec2(1.5, 1.5)) / size, size), 0.0);
    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y) * vec4(a.a, b.a, c.a, d.a);
    float sum = w.x + w.y + w.z + w.w;
    return sum > 0.01 ? vec4((a.rgb * w.x + b.rgb * w.y + c.rgb * w.z + d.rgb * w.w) / sum, plain.a) : plain;
}
// The mask through a cubic B-spline (four linear reads): enlarged, its steps become a curve instead of a larger staircase. Along
// a straight edge the outline stays where it is; the factor keeps lines one texel wide in one piece.
float roundedMask(vec2 uv) {
    vec2 size = vec2(textureSize(t0, 0)), at = uv * size - 0.5, corner = floor(at), f = at - corner;
    vec2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0, w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0;
    vec2 w3 = f * f * f / 6.0, w2 = 1.0 - w0 - w1 - w3, g0 = w0 + w1, g1 = w2 + w3;
    vec2 p0 = inTile((corner - 0.5 + w1 / g0) / size, size), p1 = inTile((corner + 1.5 + w3 / g1) / size, size);
    float a = g0.y * (g0.x * textureLod(t0, p0, 0.0).a + g1.x * textureLod(t0, vec2(p1.x, p0.y), 0.0).a) +
              g1.y * (g0.x * textureLod(t0, vec2(p0.x, p1.y), 0.0).a + g1.x * textureLod(t0, p1, 0.0).a);
    return min(a * 1.18, 1.0);
}
vec4 cutoutAt(vec2 o, bool enlarged, vec4 dcx, vec4 dcy, vec2 d0x, vec2 d0y, vec2 d1x, vec2 d1y) {
    vec2 uv = inTile(vUv0 + d0x * o.x + d0y * o.y, vec2(textureSize(t0, 0)));
    vec4 texel0 = visibleTexel(uv, textureGrad(t0, uv, d0x, d0y));
    if (enlarged) texel0.a = roundedMask(uv);
    vec4 texel1 = STAGE1 != 0 ? textureGrad(t1, vUv1 + d1x * o.x + d1y * o.y, d1x, d1y) : vec4(0.0);
    return shade(clamp(vColor + dcx * o.x + dcy * o.y, 0.0, 1.0), texel0, texel1);
}
// At a polygon's edge the blend can reach into the next picture of the same texture: there the sample's own texel decides whether it
// is part of the picture, as it does without anti-aliasing.
bool ownTexelHidden(vec2 o, vec2 d0x, vec2 d0y) {
    vec2 size = vec2(textureSize(t0, 0));
    return textureLod(t0, inTile((floor((vUv0 + d0x * o.x + d0y * o.y) * size) + 0.5) / size, size), 0.0).a < 0.5;
}
// `color`: the pixel's color at its center on entry, its final color on return. False: nothing of the pixel is covered.
bool multisampled(inout vec4 color) {
    vec4 dcx = dFdx(vColor), dcy = dFdy(vColor);
    vec2 d0x = dFdx(vUv0), d0y = dFdy(vUv0), d1x = dFdx(vUv1), d1y = dFdy(vUv1);
    int full = (1 << SAMPLES) - 1, covered = gl_SampleMaskIn[0] & full;
    gl_SampleMask[0] = full;
    if (ALPHA_TEST == 0) {
        if (covered == full || covered == 0) return true;
        // a polygon's edge: the color at the middle of the part it covers (the pixel's center can lie outside the polygon, where
        // the coordinates run into the neighboring picture of the same texture)
        vec2 middle = vec2(0.0);
        float n = 0.0;
        for (int i = 0; i < SAMPLES; ++i)
            if ((covered & (1 << i)) != 0) { middle += sampleOffset(i); n += 1.0; }
        color = shadeAt(middle / n, dcx, dcy, d0x, d0y, d1x, d1y);
        return true;
    }
    bool enlarged = false;
    if (CUTOUT != 0) {
        vec2 size = vec2(textureSize(t0, 0));
        vec2 middle = vec2(0.0);   // of the covered samples: the pixel's center can lie outside the picture
        float covers = 0.0;
        for (int i = 0; i < SAMPLES; ++i)
            if ((covered & (1 << i)) != 0) { middle += sampleOffset(i); covers += 1.0; }
        if (covers > 0.0) middle /= covers;
        tile = floor(vUv0 + d0x * middle.x + d0y * middle.y);
        enlarged = max(dot(d0x * size, d0x * size), dot(d0y * size, d0y * size)) < 0.75 * 0.75;   // a texel covers more than a pixel
    }
    int passed = 0;
    float n = 0.0;
    vec4 sum = vec4(0.0);
    for (int i = 0; i < SAMPLES; ++i) {
        if ((covered & (1 << i)) == 0) continue;
        vec4 s = CUTOUT != 0 ? cutoutAt(sampleOffset(i), enlarged, dcx, dcy, d0x, d0y, d1x, d1y) : shadeAt(sampleOffset(i), dcx, dcy, d0x, d0y, d1x, d1y);
        if (!alphaPasses(s.a)) continue;
        if (CUTOUT != 0 && covered != full && ownTexelHidden(sampleOffset(i), d0x, d0y)) continue;
        passed |= 1 << i;
        sum += s;
        n += 1.0;
    }
    if (passed == 0) return false;
    if (passed != full) color = sum / n;
    else if (CUTOUT != 0) color = cutoutAt(vec2(0.0), false, dcx, dcy, d0x, d0y, d1x, d1y);
    gl_SampleMask[0] = passed;
    return true;
}
