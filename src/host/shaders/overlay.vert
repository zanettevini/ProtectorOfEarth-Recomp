// overlay.vert: Dear ImGui's triangles for the PC Settings menu
// (src/host/pc_settings.cpp, overlay.frag). Positions are in the menu's
// pixels (points); the push constants map them to clip space.
#version 450

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor; // R8G8B8A8_UNORM

layout(push_constant) uniform Transform
{
    vec2 scale;     // 2 / display size
    vec2 translate; // -1 - display origin * scale
} uTransform;

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main()
{
    vUV = aUV;
    vColor = aColor;
    gl_Position = vec4(aPos * uTransform.scale + uTransform.translate, 0.0, 1.0);
}
