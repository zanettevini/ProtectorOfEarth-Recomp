// blit.vert: one triangle over the viewport for the window's picture
// (vk_presenter.cpp, blit.frag). The viewport places the picture (its
// aspect ratio, centred, black around it).
#version 450

layout(location = 0) out vec2 vUV;

void main()
{
    // Vertices (0,0), (2,0), (0,2) in UV: one triangle covering the
    // viewport; UV (0,0) is the picture's top-left pixel.
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    vUV = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
