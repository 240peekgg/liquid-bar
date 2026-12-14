#version 450

layout(set = 0, binding = 0) uniform sampler2D uUiSampler;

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

void main() {
    // Cairo ARGB32 (little-endian BGRA premultiplied) uploaded as R8G8B8A8 -> swizzle B and R
    vec4 c = texture(uUiSampler, vTc);
    fragColor = vec4(c.b, c.g, c.r, c.a) * pc.uOpacity;
}
