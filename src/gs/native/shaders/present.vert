// present.vert: a triangle covering the output picture (native renderer,
// presentation of the CRT circuits; present.frag).
#version 450

void main()
{
    // Vertices (-1,-1), (3,-1), (-1,3): one triangle over the whole target.
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
