#version 450

layout(location = 0) out vec2 vTc;

void main() {
    // Fullscreen quad from 6 vertices (no vertex buffer needed)
    const vec2 pos[6] = vec2[](
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
        vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
    );
    vec2 p = pos[gl_VertexIndex];
    vTc = p;
    // Vulkan NDC: top-left is (-1, -1), bottom-right is (+1, +1)
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
