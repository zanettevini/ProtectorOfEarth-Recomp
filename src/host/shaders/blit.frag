// blit.frag: the picture, scaled by the sampler (nearest or bilinear,
// PS2Runtime::setPresentationFilter), opaque (the window's alpha is not
// the picture's).
#version 450

layout(set = 0, binding = 0) uniform sampler2D uPicture;

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 oColor;

void main()
{
    oColor = vec4(texture(uPicture, vUV).rgb, 1.0);
}
