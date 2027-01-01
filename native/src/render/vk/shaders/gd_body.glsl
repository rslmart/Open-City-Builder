// The Vulkan fragment shader's body: gd.frag (one sample per pixel) and gd_ms.frag (GD_MULTISAMPLE: anti-aliasing) include it.
// cGLGDriver's fragment shader (GLGDriver.cpp kFragmentShader) for Vulkan: its #define variants are specialization constants
// (one SPIR-V module, specialized per pipeline): ids 0-1 the alpha test, 2-8 stage 0 (on, colour op, args, alpha op, args),
// 9-15 stage 1.
layout(constant_id = 0) const int ALPHA_TEST = 0;
layout(constant_id = 1) const int ALPHA_FUNC = 7;
layout(constant_id = 2) const int STAGE0 = 0;
layout(constant_id = 3) const int S0_COP = 1;
layout(constant_id = 4) const int S0_CA1 = 2;
layout(constant_id = 5) const int S0_CA2 = 1;
layout(constant_id = 6) const int S0_AOP = 1;
layout(constant_id = 7) const int S0_AA1 = 2;
layout(constant_id = 8) const int S0_AA2 = 1;
layout(constant_id = 9) const int STAGE1 = 0;
layout(constant_id = 10) const int S1_COP = 1;
layout(constant_id = 11) const int S1_CA1 = 2;
layout(constant_id = 12) const int S1_CA2 = 1;
layout(constant_id = 13) const int S1_AOP = 1;
layout(constant_id = 14) const int S1_AA1 = 2;
layout(constant_id = 15) const int S1_AA2 = 1;
layout(constant_id = 17) const int MARK = 2;   // gd::DrawMark
const int CUTOUT = MARK == 1 ? 1 : 0;
#ifdef GD_MULTISAMPLE
layout(constant_id = 16) const int SAMPLES = 4;
#endif
layout(std140, set = 0, binding = 0) uniform RenderState {
    mat4 world, view, projection, texMat0, texMat1;
    vec4 textureFactor, colorMul, ambient, lightDirection, lightDiffuse;
    uint stride, alphaRef, texMode, flags, alphaFunc, fvf, pad0, pad1;
} c;
layout(set = 1, binding = 0) uniform sampler2D t0;
layout(set = 2, binding = 0) uniform sampler2D t1;
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec2 vUv0;
layout(location = 2) in vec2 vUv1;
layout(location = 0) out vec4 fragColor;
vec4 stageArg(int a, vec4 diffuse, vec4 current, vec4 tex, vec4 tf) {
    int base = a & 0xf;
    vec4 v = base == 0 ? diffuse : (base == 1 ? current : (base == 2 ? tex : tf));
    if ((a & 0x10) != 0) v = 1.0 - v;
    if ((a & 0x20) != 0) v = vec4(v.a);
    return v;
}
vec4 stageOp(int op, vec4 a1, vec4 a2, vec4 current, vec4 diffuse, vec4 tex, vec4 tf) {
    vec4 r;
    switch (op) {
    case 2: r = a1; break;
    case 3: r = a2; break;
    case 4: r = a1 * a2; break;
    case 5: r = a1 * a2 * 2.0; break;
    case 6: r = a1 * a2 * 4.0; break;
    case 7: r = a1 + a2; break;
    case 8: r = a1 + a2 - 0.5; break;
    case 9: r = (a1 + a2 - 0.5) * 2.0; break;
    case 12: r = a1 * diffuse.a + a2 * (1.0 - diffuse.a); break;
    case 13: r = a1 * tex.a + a2 * (1.0 - tex.a); break;
    case 14: r = a1 * tf.a + a2 * (1.0 - tf.a); break;
    case 16: r = a1 * current.a + a2 * (1.0 - current.a); break;
    case 24: r = vec4(4.0 * dot(a1.rgb - 0.5, a2.rgb - 0.5)); break;
    default: r = current; break;
    }
    return clamp(r, 0.0, 1.0);
}
vec4 runStage(int cop, int ca1, int ca2, int aop, int aa1, int aa2, vec4 diffuse, vec4 current, vec4 tex, vec4 tf) {
    vec4 o = current;
    if (cop > 1) o.rgb = stageOp(cop, stageArg(ca1, diffuse, current, tex, tf), stageArg(ca2, diffuse, current, tex, tf), current, diffuse, tex, tf).rgb;
    if (cop > 1 && aop > 1) o.a = stageOp(aop, stageArg(aa1, diffuse, current, tex, tf), stageArg(aa2, diffuse, current, tex, tf), current, diffuse, tex, tf).a;
    return o;
}
// The two stages over their textures' texels.
vec4 shade(vec4 diffuse, vec4 texel0, vec4 texel1) {
    vec4 color = diffuse;
    if (STAGE0 != 0) color = runStage(S0_COP, S0_CA1, S0_CA2, S0_AOP, S0_AA1, S0_AA2, diffuse, color, texel0, c.textureFactor);
    if (STAGE1 != 0) color = runStage(S1_COP, S1_CA1, S1_CA2, S1_AOP, S1_AA1, S1_AA2, diffuse, color, texel1, c.textureFactor);
    return color;
}
bool alphaPasses(float alpha) {
    uint a = uint(round(alpha * 255.0));
    switch (ALPHA_FUNC) {
    case 0: return false;
    case 1: return a <  c.alphaRef;
    case 2: return a == c.alphaRef;
    case 3: return a <= c.alphaRef;
    case 4: return a >  c.alphaRef;
    case 5: return a != c.alphaRef;
    case 6: return a >= c.alphaRef;
    default: return true;
    }
}
#ifdef GD_MULTISAMPLE
#include "../../shaders/multisample.glsl"
#endif
void main() {
    vec4 texel0 = STAGE0 != 0 ? texture(t0, vUv0) : vec4(0.0), texel1 = STAGE1 != 0 ? texture(t1, vUv1) : vec4(0.0);
    vec4 color = shade(vColor, texel0, texel1);
#ifdef GD_MULTISAMPLE
    if (!multisampled(color)) discard;
#else
    if (ALPHA_TEST != 0 && !alphaPasses(color.a)) discard;
#endif
    if ((c.texMode & 0x100u) != 0u) { fragColor = vec4(1.0, 0.0, 0.0, 1.0); return; }   // debug: geometry in red
    if ((c.texMode & 0x200u) != 0u) { fragColor = vec4(vColor.rgb, 1.0); return; }        // debug: the vertex colour only
    if ((c.texMode & 0x400u) != 0u) { fragColor = vec4(texture(t0, vUv0).rgb, 1.0); return; }   // debug: the first texture only
    if ((c.texMode & 0x800u) != 0u) { fragColor = vec4(fract(vUv0), 0.0, 1.0); return; }  // debug: the first coordinate set
    fragColor = vec4(color.rgb, MARK == 0 ? color.a : MARK == 1 ? 0.0 : MARK == 3 ? 176.0 / 255.0 : 1.0);
}
