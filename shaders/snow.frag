#version 450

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
    float w = pc.uRect.z;
    float h = pc.uRect.w;
    float px = (vTc.x - 0.5) * w;
    float py = vTc.y * h;
    float rimY = h - 1.0;

    float halfW = w * 0.5;
    float usableHalf = max(halfW - pc.uRadius * 0.62, 12.0);
    float absX = abs(px);
    float endTaper = 1.0 - smoothstep(usableHalf - 26.0, usableHalf + 2.0, absX);
    if (endTaper <= 0.001) discard;

    float s = px * 0.028;
    float h1 = 0.5 + 0.5 * sin(s * 1.10 + 0.5);
    float h2 = 0.5 + 0.5 * sin(s * 2.35 - 1.4);
    float h3 = 0.5 + 0.5 * sin(s * 4.20 + 2.1);
    float h4 = 0.5 + 0.5 * sin(s * 0.55 + 1.9);
    float crestHeight = (3.0 + 5.0 * pow(h1, 1.35) + 2.5 * h2 + 1.1 * h3 + 1.5 * h4) * endTaper * pc.uSnowAmount;

    float topEdge = rimY - crestHeight;
    float botEdge = rimY;

    float topCov = smoothstep(topEdge - 1.1, topEdge + 1.0, py);
    float botCov = 1.0 - smoothstep(botEdge - 0.6, botEdge + 0.6, py);
    float snowAlpha = topCov * botCov * endTaper * pc.uOpacity;
    if (snowAlpha <= 0.001) discard;

    float vFrac = clamp((py - topEdge) / max(botEdge - topEdge, 0.001), 0.0, 1.0);
    float slope = cos(s * 1.10 + 0.5) * 0.5 + cos(s * 2.35 - 1.4) * 0.35;
    vec3 sunlitTop = vec3(0.985, 0.995, 1.00);
    vec3 coolMid   = vec3(0.89, 0.94, 0.99);
    vec3 iceBase   = vec3(0.78, 0.86, 0.95);

    vec3 snowCol = mix(sunlitTop, coolMid, smoothstep(0.10, 0.65, vFrac));
    snowCol = mix(snowCol, iceBase, smoothstep(0.60, 1.0, vFrac));
    snowCol += vec3(0.03 * clamp(slope, -1.0, 1.0)) * (1.0 - vFrac * 0.6);

    float rimHighlight = (1.0 - smoothstep(0.0, 2.0, py - topEdge)) * 0.10;
    vec2 cell = floor((pc.uRect.xy + vec2(vTc.x * w, py)) * 0.7);
    float rnd = fract(sin(dot(cell, vec2(127.1, 311.7))) * 43758.5453);
    float sparkle = step(0.962, rnd) * (1.0 - vFrac * 0.65) * 0.22;
    snowCol = clamp(snowCol + vec3(rimHighlight + sparkle), 0.0, 1.0);

    fragColor = vec4(snowCol * snowAlpha, snowAlpha);
}
