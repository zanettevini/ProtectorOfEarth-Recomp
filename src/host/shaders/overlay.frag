// overlay.frag: a Dear ImGui triangle, its colour times its texture (the
// font atlas or a white pixel), blended over the game's picture.
#version 450

layout(set = 0, binding = 0) uniform sampler2D uTexture;

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 oColor;

void main()
{
    oColor = vColor * texture(uTexture, vUV);
}
