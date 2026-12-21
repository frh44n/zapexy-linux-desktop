#version 450

layout(push_constant) uniform SurfacePush {
    vec4 rectNdc;       // x=left, y=top, z=right, w=bottom in NDC [-1, 1]
    uint swizzleBgra;   // 1 = swap R/B for WL_SHM ARGB8888/XRGB8888 on little-endian
    uint hasAlpha;      // 1 = blend alpha, 0 = force opaque
    float pad[2];
} pc;

layout(location = 0) out vec2 vUv;

void main() {
    // 2 triangles covering the quad [0, 1]^2
    const vec2 corners[6] = vec2[](
        vec2(0.0, 0.0),
        vec2(1.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 1.0)
    );
    vec2 uv = corners[gl_VertexIndex];
    vUv = uv;
    float x = mix(pc.rectNdc.x, pc.rectNdc.z, uv.x);
    float y = mix(pc.rectNdc.y, pc.rectNdc.w, uv.y);
    gl_Position = vec4(x, y, 0.0, 1.0);
}
