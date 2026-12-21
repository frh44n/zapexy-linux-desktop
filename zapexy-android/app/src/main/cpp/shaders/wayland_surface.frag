#version 450

layout(binding = 0) uniform sampler2D uSurfaceTex;

layout(push_constant) uniform SurfacePush {
    vec4 rectNdc;
    uint swizzleBgra;
    uint hasAlpha;
    float pad[2];
} pc;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

void main() {
    vec4 c = texture(uSurfaceTex, vUv);
    if (pc.swizzleBgra != 0u) {
        c = c.bgra;
    }
    if (pc.hasAlpha == 0u) {
        c.a = 1.0;
    }
    outColor = c;
}
