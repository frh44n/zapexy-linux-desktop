#version 450

layout(push_constant) uniform PushConstants {
    vec2 resolution;
    float timeSec;
    float workloadFactor;
    uint instanceCount;
    uint preTransformMode;
    vec2 reserved;
} pc;

layout(location = 0) in vec2 vLocalUv;
layout(location = 1) in vec2 vRectSize;
layout(location = 2) flat in uint vInstanceId;
layout(location = 3) in vec2 vScreenPx;

layout(location = 0) out vec4 outColor;

float roundedBoxSdf(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    if (vInstanceId == 0u) {
        // Desktop wallpaper gradient + shader ALU workload + 1px physical grid verification
        vec2 uv = vScreenPx / pc.resolution;
        float t = pc.timeSec * 0.35;

        // Subtle plasma-style multi-wave backdrop
        vec3 baseA = vec3(0.045, 0.068, 0.115);
        vec3 baseB = vec3(0.075, 0.155, 0.245);
        vec3 accent = vec3(0.11, 0.42, 0.62);

        float wave = 0.0;
        int octaves = clamp(int(pc.workloadFactor), 2, 16);
        vec2 p = uv * 3.5;
        for (int i = 0; i < octaves; ++i) {
            float fi = float(i + 1);
            wave += sin(p.x * fi + t * (0.7 + fi * 0.13)) * cos(p.y * fi - t * 0.5) / fi;
        }
        wave = 0.5 + 0.35 * wave;

        vec3 col = mix(baseA, baseB, uv.y * 0.8 + 0.2 * uv.x);
        col = mix(col, accent, clamp(wave * 0.45, 0.0, 0.55));

        // 64px major grid & 16px minor grid for physical pixel sharpness inspection
        vec2 mod64 = mod(vScreenPx, 64.0);
        vec2 mod16 = mod(vScreenPx, 16.0);
        if (mod64.x < 1.0 || mod64.y < 1.0) {
            col = mix(col, vec3(0.28, 0.62, 0.88), 0.38);
        } else if (mod16.x < 1.0 || mod16.y < 1.0) {
            col = mix(col, vec3(0.18, 0.30, 0.44), 0.20);
        }

        // 2px border frame to validate exact viewport bounds & zero clipping
        float edgeDist = min(min(vScreenPx.x, pc.resolution.x - vScreenPx.x),
                             min(vScreenPx.y, pc.resolution.y - vScreenPx.y));
        if (edgeDist < 3.0) {
            col = vec3(0.18, 0.88, 0.68);
        }

        outColor = vec4(col, 1.0);
        return;
    }

    // Simulated KDE/Wayland application window with rounded corners & shadow
    vec2 centerPx = vLocalUv * vRectSize - 0.5 * vRectSize;
    float shadowMargin = 14.0;
    vec2 innerHalf = max(vec2(16.0), 0.5 * vRectSize - vec2(shadowMargin));
    float d = roundedBoxSdf(centerPx, innerHalf, 14.0);

    if (d > shadowMargin) {
        discard;
    }

    float fid = float(vInstanceId);
    vec3 titleTint = 0.5 + 0.45 * cos(vec3(0.0, 2.1, 4.2) + fid * 0.85 + pc.timeSec * 0.2);

    if (d > 0.0) {
        // Soft drop shadow alpha
        float shadowAlpha = exp(-0.26 * d) * 0.55;
        outColor = vec4(0.0, 0.0, 0.0, shadowAlpha);
        return;
    }

    // Inside window client area
    float localY = vLocalUv.y * vRectSize.y - shadowMargin;
    bool inTitlebar = localY < 38.0;

    vec3 bodyColor;
    if (inTitlebar) {
        bodyColor = mix(vec3(0.13, 0.16, 0.22), titleTint, 0.32);
    } else {
        vec2 clientUv = vLocalUv;
        float pattern = 0.5 + 0.5 * sin(clientUv.x * 14.0 + pc.timeSec * 1.4 + fid)
                              * cos(clientUv.y * 10.0 - pc.timeSec * 1.1);
        bodyColor = mix(vec3(0.09, 0.11, 0.15), titleTint * 0.45, 0.22 + 0.28 * pattern);
    }

    // Crisp 1.5px window outline
    float border = smoothstep(-2.0, -0.3, d);
    bodyColor = mix(bodyColor, mix(titleTint, vec3(0.92), 0.35), border * 0.85);

    outColor = vec4(bodyColor, 0.90);
}
