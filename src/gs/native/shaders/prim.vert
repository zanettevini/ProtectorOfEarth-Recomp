// prim.vert: the native renderer's vertex shader (decision D19).
//
// Vertices arrive in PS2 screen pixels (native_frame.h): XYOFFSET already
// subtracted, 1/16-pixel precision. The GS covers a pixel when its integer
// position lies inside the primitive (findings/27 s.7); Vulkan covers a
// pixel when its centre does. Triangles: half a PS2 pixel is added before
// scaling, so the two agree at 1x and PS2 pixel centres stay on the
// centres of their blocks of target pixels at any scale (3D edges are
// placed as the PS2 samples them).
//
// Sprites (FLAG_SPRITE): half a target pixel is added after scaling
// instead. At 1x it is the same; above 1x an edge at a whole PS2 pixel
// lands on the boundary of that pixel's block, so a sprite covering PS2
// pixels a..b covers exactly their blocks. With the triangles' rule a
// sprite from x = 0 (the game's full-screen copies) left the first
// 0.5 x scale target columns and rows undrawn: a thin bar on the left and
// the top of the picture (findings/43). prim.frag moves the interpolated
// values back so that every target pixel samples where it did.
//
// S, T, Q, U, V and the colour are interpolated linearly in screen space
// (noperspective): the GS interpolates them that way and divides S/Q,
// T/Q per pixel, which prim.frag does.
#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 aPosition;  // PS2 pixels
layout(location = 1) in float aDepth;    // Z * 2^-32
layout(location = 2) in vec4 aColor;     // RGBA8 as 0-1
layout(location = 3) in vec3 aSTQ;
layout(location = 4) in vec2 aUV;        // texels

#include "prim_constants.glsl"

layout(location = 0) noperspective out vec4 vColor;   // 0-255
layout(location = 1) noperspective out vec3 vSTQ;
layout(location = 2) noperspective out vec2 vUV;

void main()
{
    vec2 pixel = ((pc.flags & FLAG_SPRITE) != 0u) ? (aPosition + vec2(0.0, pc.rowOffset)) * pc.scale + 0.5
                                                  : (aPosition + vec2(0.5, 0.5 + pc.rowOffset)) * pc.scale;
    gl_Position = vec4(pixel * pc.invTargetSize * 2.0 - 1.0, aDepth, 1.0);
    vColor = aColor * 255.0;
    vSTQ = aSTQ;
    vUV = aUV;
}
