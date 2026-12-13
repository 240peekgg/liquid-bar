#version 450

layout(push_constant) uniform PushConstants {
    vec4 uRect;          // x, y, w, h in top-down surface px
    vec2 uSurfaceSize;   // surface w, h
    float uRadius;
    float uRange;
    float uStrength;
    float uFrost;
    float uDispersion;
    float uRimIntensity;
    vec4 uTint;          // rgb + alpha
    float uOpacity;
    float uSnowAmount;
    float uBlurRadius;
    int uHorizontal;
} pc;

layout(location = 0) out vec2 vTc;

void main() {
    const vec2 pos[6] = vec2[](
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
        vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
    );
    vec2 aPos = pos[gl_VertexIndex];
    vTc = aPos;
    vec2 px = pc.uRect.xy + aPos * pc.uRect.zw;
    // Vulkan NDC: y = -1 is TOP, y = +1 is BOTTOM (exact match to top-down pixel coords!)
    vec2 ndc = (px / pc.uSurfaceSize) * 2.0 - 1.0;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
