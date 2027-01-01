// Anti-aliasing (multisample.glsl): the geometry shader's body, shared by both drivers. It hands a triangle on as it is and adds the part of
// the first texture that the triangle shows. The includer declares the vertex shader's outputs as gColor, gUv0 and gUv1.
void main() {
    vec4 bounds = vec4(min(min(gUv0[0], gUv0[1]), gUv0[2]), max(max(gUv0[0], gUv0[1]), gUv0[2]));
    for (int i = 0; i < 3; ++i) {
        gl_Position = gl_in[i].gl_Position;
        vColor = gColor[i];
        vUv0 = gUv0[i];
        vUv1 = gUv1[i];
        vBounds = bounds;
        EmitVertex();
    }
    EndPrimitive();
}
