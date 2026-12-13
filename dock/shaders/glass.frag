#version 450

layout(set = 0, binding = 0) uniform sampler2D uSceneSampler;
layout(set = 0, binding = 1) uniform sampler2D uBlurSampler;

layout(push_constant) uniform PushConstants {
    vec4 uRect;
    vec2 uSurfaceSize;
    float uRadius;
    float uRange;
    float uStrength;
    float uFrost;
    float uDispersion;
    float uRimIntensity;
    vec4 uTint;
    float uOpacity;
    float uSnowAmount;
    float uBlurRadius;
    int uHorizontal;
} pc;

layout(location = 0) in vec2 vTc;
layout(location = 0) out vec4 fragColor;

vec3 glassSrgbToLinear(vec3 rgb) {
    return mix(rgb / 12.92, pow((rgb + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), rgb));
}

vec3 glassLinearToSrgb(vec3 rgb) {
    return mix(rgb * 12.92, 1.055 * pow(max(rgb, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), rgb));
}

vec2 glassUnit(vec2 v, vec2 fallback) {
    float squaredLength = dot(v, v);
    return squaredLength > 1e-8 ? v * inversesqrt(squaredLength) : fallback;
}

float glassRimLight(vec2 local, vec2 normal, float span, float angle, float lengthFactor) {
    vec2 light = vec2(sin(angle), -cos(angle)) * (span * (0.5 + 0.5 * lengthFactor));
    return max(dot(normal, glassUnit(light - local, vec2(0.0))), 0.0);
}

vec3 glassBackdrop(vec2 uv, float frost) {
    vec2 clamped = clamp(uv, vec2(0.5) / pc.uSurfaceSize, vec2(1.0) - vec2(0.5) / pc.uSurfaceSize);
    vec3 sharp = clamp(textureLod(uSceneSampler, clamped, 0.0).rgb, 0.0, 1.0);
    if (frost <= 0.001) return sharp;
    return glassLinearToSrgb(mix(glassSrgbToLinear(sharp), textureLod(uBlurSampler, clamped, 0.0).rgb, frost));
}

vec3 glassSpectrum(vec2 uv, vec2 split, float frost) {
    vec3 red    = glassBackdrop(uv - split, frost);
    vec3 orange = glassBackdrop(uv - split * (2.0 / 3.0), frost);
    vec3 yellow = glassBackdrop(uv - split * (1.0 / 3.0), frost);
    vec3 green  = glassBackdrop(uv, frost);
    vec3 cyan   = glassBackdrop(uv + split * (1.0 / 3.0), frost);
    vec3 blue   = glassBackdrop(uv + split * (2.0 / 3.0), frost);
    vec3 violet = glassBackdrop(uv + split, frost);
    return vec3(
        red.r * 0.45 + orange.r * 0.35 + yellow.r * 0.20,
        orange.g * 0.12 + yellow.g * 0.26 + green.g * 0.34 + cyan.g * 0.22 + blue.g * 0.06,
        cyan.b * 0.20 + blue.b * 0.38 + violet.b * 0.42
    );
}

// Exact port of almazium-ddnet/data/almazium/shader/glass.glsl -> shadeGlass
void main() {
    vec2 halfSize = pc.uRect.zw * 0.5;
    float shortHalf = min(halfSize.x, halfSize.y);
    float radius = clamp(pc.uRadius, 0.0, shortHalf);
    float range = clamp(pc.uRange, 0.0, shortHalf * 0.62);

    vec2 p = pc.uRect.xy + vTc * pc.uRect.zw;
    vec2 local = (vTc - 0.5) * pc.uRect.zw;

    vec2 q = abs(local) - halfSize + radius;
    vec2 outer = max(q, 0.0);
    float arc = length(outer);
    float dist = min(max(q.x, q.y), 0.0) + arc - radius;
    float feather = min(1.17, shortHalf);
    float coverage = 1.0 - smoothstep(-0.5 * feather, 0.5 * feather, dist);
    float a = coverage * pc.uOpacity;
    if (a <= 0.0005) discard;

    vec2 side = 2.0 * step(vec2(0.0), local) - 1.0;
    vec2 rimNormal = side * (arc > 0.0 ? outer / arc : (q.x >= q.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0)));

    vec2 wall = halfSize - abs(local);
    float smoothScale = max(max(radius * 0.42256, range * 0.22), 1.0);
    float minWall = min(wall.x, wall.y);
    vec2 expWall = exp(-(wall - minWall) / smoothScale);
    float expSum = expWall.x + expWall.y;
    float uSmooth = minWall - smoothScale * log(expSum);
    float cornerWeight = 4.0 * expWall.x * expWall.y / (expSum * expSum);
    float cornerBias = max(0.0, smoothScale * 0.6931472 - radius * 0.2928932);
    float uAligned = max(uSmooth + cornerWeight * cornerBias, 0.0);
    vec2 optGrad = side * (expWall / expSum);

    float inset = uAligned + 1.0;
    float edge = clamp(1.0 - inset / max(range, 0.001), 0.0, 1.0);
    float profile = edge * edge * edge * (0.48 + 0.14 * edge);
    float strength = clamp(pc.uStrength, 0.0, 1.0);
    float displacement = -profile * range * strength;
    vec2 dispVec = optGrad * displacement;

    vec2 uv = (p + dispVec) / pc.uSurfaceSize;
    vec3 glass;
    float dispLen = length(dispVec);
    if (dispLen > 0.001 && pc.uDispersion > 0.001) {
        float splitPx = min(dispLen * 0.22, 5.5) * pc.uDispersion * (0.35 + 0.65 * edge * edge);
        vec2 split = (dispVec / dispLen) * splitPx / pc.uSurfaceSize;
        glass = glassSpectrum(uv, split, pc.uFrost);
    } else {
        glass = glassBackdrop(uv, pc.uFrost);
    }

    if (pc.uTint.a > 0.0) {
        vec3 tint = max(glassSrgbToLinear(clamp(pc.uTint.rgb, 0.0, 1.0)), vec3(0.01));
        vec3 transmission = pow(tint, vec3(clamp(pc.uTint.a, 0.0, 1.0)));
        glass = glassLinearToSrgb(glassSrgbToLinear(glass) * transmission);
    }

    float rimInset = max(-dist, 0.0) + 1.0;
    float rimEdge = clamp(1.0 - rimInset / max(range, 0.001), 0.0, 1.0);
    if (rimEdge > 0.0 && rimInset < 3.65 && pc.uRimIntensity > 0.001) {
        float span = 2.0 * max(halfSize.x, halfSize.y) * 1.41421356;
        float light = glassRimLight(local, rimNormal, span, -0.49, 0.76)
                    + glassRimLight(local, rimNormal, span, 2.65159265, 0.88);
        float rim = max(1.0 - rimInset / 3.65, 0.0) * light;
        glass += vec3(0.85 * 0.64 * rim * rim) * pc.uRimIntensity;
        light = glassRimLight(local, rimNormal, span, 2.76, 0.88);
        rim = max(1.0 - rimInset / 2.55, 0.0) * light;
        glass += vec3(0.85 * 0.24 * rim * rim) * pc.uRimIntensity;
    }

    fragColor = vec4(clamp(glass, 0.0, 1.0) * a, a);
}
