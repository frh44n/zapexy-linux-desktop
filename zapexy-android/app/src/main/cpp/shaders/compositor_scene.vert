#version 450

layout(push_constant) uniform PushConstants {
    vec2 resolution;
    float timeSec;
    float workloadFactor;
    uint instanceCount;
    uint preTransformMode; // 0 = 0 deg, 1 = 90 deg, 2 = 180 deg, 3 = 270 deg
    vec2 reserved;
} pc;

layout(location = 0) out vec2 vLocalUv;
layout(location = 1) out vec2 vRectSize;
layout(location = 2) flat out uint vInstanceId;
layout(location = 3) out vec2 vScreenPx;

vec2 rotateNdc(vec2 ndc, uint mode) {
    if (mode == 1u) {
        return vec2(-ndc.y, ndc.x);
    } else if (mode == 2u) {
        return vec2(-ndc.x, -ndc.y);
    } else if (mode == 3u) {
        return vec2(ndc.y, -ndc.x);
    }
    return ndc;
}

void main() {
    // Two triangles forming a quad (6 vertices)
    const vec2 corners[6] = vec2[6](
        vec2(0.0, 0.0),
        vec2(1.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 1.0)
    );

    vec2 uv = corners[gl_VertexIndex];
    uint id = uint(gl_InstanceIndex);
    vInstanceId = id;
    vLocalUv = uv;

    vec2 posPx;
    vec2 sizePx;

    if (id == 0u) {
        // Full-viewport desktop backdrop + pixel calibration grid
        posPx = vec2(0.0, 0.0);
        sizePx = pc.resolution;
    } else {
        // Simulated desktop compositor surfaces (animated layered windows)
        float fid = float(id);
        float total = max(1.0, float(pc.instanceCount - 1u));
        float phase = pc.timeSec * (0.55 + 0.17 * mod(fid, 5.0)) + fid * 1.137;

        float normW = 0.24 + 0.14 * sin(fid * 2.17);
        float normH = 0.28 + 0.14 * cos(fid * 1.63);
        sizePx = clamp(vec2(normW, normH) * pc.resolution, vec2(220.0, 160.0), pc.resolution * 0.72);

        vec2 travel = max(vec2(16.0), pc.resolution - sizePx - vec2(32.0));
        float fracX = 0.5 + 0.45 * sin(phase * 0.8 + fid / total * 6.28318);
        float fracY = 0.5 + 0.45 * cos(phase * 0.65 + fid * 0.91);
        posPx = vec2(16.0) + travel * vec2(fracX, fracY);
    }

    vRectSize = sizePx;
    vScreenPx = posPx + uv * sizePx;

    vec2 ndc = (vScreenPx / pc.resolution) * 2.0 - 1.0;
    vec2 finalNdc = rotateNdc(ndc, pc.preTransformMode);
    gl_Position = vec4(finalNdc, 0.0, 1.0);
}
