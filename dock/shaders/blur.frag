#version 450

layout(set = 0, binding = 0) uniform sampler2D uInputSampler;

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

vec3 glassLinearTexel(ivec2 p, ivec2 bounds) {
    return glassSrgbToLinear(texelFetch(uInputSampler, clamp(p, ivec2(0), bounds - 1), 0).rgb);
}

// Exact port of almazium-ddnet/data/almazium/shader/glass.glsl -> clickGuiGaussian
vec3 clickGuiGaussian(float radius, bool horizontal) {
    ivec2 size = textureSize(uInputSampler, 0);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec2 uv = gl_FragCoord.xy / vec2(size);
    if (radius <= 0.5) {
        return horizontal ? glassLinearTexel(pixel, size) : textureLod(uInputSampler, uv, 0.0).rgb;
    }
    float inverseSigma = 1.0 / (0.4 * radius);
    float weightSum = 1.0;
    vec3 sum = horizontal ? glassLinearTexel(pixel, size) : textureLod(uInputSampler, uv, 0.0).rgb;
    for (int i = 1; i <= 26; i += 2) {
        float offset = float(i);
        if (offset >= radius) break;
        vec2 units = vec2(offset, offset + 1.0) * inverseSigma;
        vec2 weights = exp(-0.5 * units * units) * clamp(radius - vec2(offset, offset + 1.0), 0.0, 1.0);
        float combined = weights.x + weights.y;
        if (horizontal) {
            ivec2 stepX = ivec2(i, 0);
            sum += (glassLinearTexel(pixel - stepX, size) + glassLinearTexel(pixel + stepX, size)) * weights.x;
            if (weights.y > 0.0) {
                stepX.x++;
                sum += (glassLinearTexel(pixel - stepX, size) + glassLinearTexel(pixel + stepX, size)) * weights.y;
            }
        } else {
            vec2 tap = vec2(0.0, (offset + weights.y / combined) / float(size.y));
            sum += (textureLod(uInputSampler, uv - tap, 0.0).rgb + textureLod(uInputSampler, uv + tap, 0.0).rgb) * combined;
        }
        weightSum += 2.0 * combined;
    }
    return sum / weightSum;
}

void main() {
    fragColor = vec4(clickGuiGaussian(pc.uBlurRadius, pc.uHorizontal != 0), 1.0);
}
