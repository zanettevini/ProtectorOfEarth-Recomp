// prim.frag: the native renderer's fragment shader (decision D19).
//
// Colours are carried in the GS's 0-255 scale. The output is written to
// float render targets as RGB / 255 and alpha / 128: alpha 128 is 1.0, so
// the GS blend factor As (128 = 1.0) is the standard SRC_ALPHA factor and
// the stored alpha still keeps the GS value (0-255 as 0-1.99).
//
// TEXTURED (a compile-time define, two programs): sampling, the texture
// function (TEX0 TFX) and clamping (CLAMP). Without it the vertex colour
// is the colour (untextured primitives).
#version 450
#extension GL_GOOGLE_include_directive : require

#include "prim_constants.glsl"

layout(location = 0) noperspective in vec4 vColor;
layout(location = 1) noperspective in vec3 vSTQ;
layout(location = 2) noperspective in vec2 vUV;

// The interpolated values where this pixel samples them (main). Sprites:
// above 1x prim.vert places their edges on block boundaries; the values
// are moved by -(scale - 1) / 2 target pixels, to where the triangles' rule
// puts them (the PS2 pixel's centre on its block's centre, findings/43),
// so textures and colours are sampled as before. Exact: the values are
// linear in screen space.
vec2 gUV;
vec3 gSTQ;

layout(location = 0) out vec4 oColor;

#ifdef TEXTURED
layout(set = 0, binding = 0) uniform sampler2D uTexture;

// GS clamp modes along one axis: 0 REPEAT, 1 CLAMP, 2 REGION_CLAMP,
// 3 REGION_REPEAT (MIN/MAX as mask and fix, GS manual 7.2).
float wrapCoord(float texel, uint mode, float size, float lo, float hi)
{
    if (mode == 1u)
        return clamp(texel, 0.0, size - 1.0);
    if (mode == 2u)
        return clamp(texel, lo, hi);
    if (mode == 3u)
        return float((uint(texel) & uint(lo)) | uint(hi));
    return texel - size * floor(texel / size);
}

// The mip level read (0 without mipmaps) and its size and region bounds
// in that level's texels.
int gLevel = 0;
vec2 gLevelSize;
vec2 gRegionMin;
vec2 gRegionMax;

vec4 fetchTexel(vec2 texel)
{
    uint wms = (pc.flags >> FLAG_WMS_SHIFT) & 3u;
    uint wmt = (pc.flags >> FLAG_WMT_SHIFT) & 3u;
    vec2 t = vec2(wrapCoord(texel.x, wms, gLevelSize.x, gRegionMin.x, gRegionMax.x),
                  wrapCoord(texel.y, wmt, gLevelSize.y, gRegionMin.y, gRegionMax.y));
    // A decoded texture is stored at 1 pixel per texel; a render target
    // sampled as a texture at the renderer's scale, from its row offset.
    ivec2 size = textureSize(uTexture, gLevel);
    ivec2 at = ivec2(floor((t + pc.sourceOffset) * sourceScale2() + 0.5 * (sourceScale2() - 1.0)));
    return texelFetch(uTexture, clamp(at, ivec2(0), size - 1), gLevel);
}

// A render target sampled as a texture (the game's copies, findings/33
// s.4): it is stored at the renderer's scale, so it is read at that
// resolution, not on the PS2's texel grid (which would undo the scale).
// One axis of a render-target texel position, in the surface's pixels,
// wrapped as the GS wraps that axis (CLAMP's WMS/WMT, GS manual 7.2):
// REPEAT tiles the texture (a texture drawn by the game and tiled over a
// model: Heatblast's fire, findings/34 s.6), CLAMP and REGION_CLAMP keep
// to their edges. REGION_REPEAT is treated as REGION_CLAMP.
int wrapAxis(int pixel, uint mode, float size, float regionMin, float regionMax, float offset, float scale)
{
    if (mode == 0u)
    {
        int base = int(floor(offset * scale + 0.5));
        int period = max(1, int(floor(size * scale + 0.5)));
        int d = pixel - base; // GLSL's % is undefined for negative operands
        return base + d - period * int(floor(float(d) / float(period)));
    }
    float lo = mode >= 2u ? regionMin : 0.0;
    float hi = mode >= 2u ? regionMax + 1.0 : size;
    return clamp(pixel, int((lo + offset) * scale), int((hi + offset) * scale) - 1);
}

ivec2 wrapRenderTarget(ivec2 pixel, uint wms, uint wmt, ivec2 size)
{
    ivec2 w = ivec2(wrapAxis(pixel.x, wms, pc.textureSize.x, pc.regionMin.x, pc.regionMax.x, pc.sourceOffset.x, pc.sourceScale),
                    wrapAxis(pixel.y, wmt, pc.textureSize.y, pc.regionMin.y, pc.regionMax.y, pc.sourceOffset.y, pc.sourceScaleY));
    return clamp(w, ivec2(0), size - 1);
}

vec4 sampleRenderTarget(vec2 texel)
{
    ivec2 size = textureSize(uTexture, 0);
    uint wms = (pc.flags >> FLAG_WMS_SHIFT) & 3u;
    uint wmt = (pc.flags >> FLAG_WMT_SHIFT) & 3u;
    vec2 p = (texel + pc.sourceOffset) * sourceScale2();
    if ((pc.flags & FLAG_LINEAR) == 0u)
        return texelFetch(uTexture, wrapRenderTarget(ivec2(floor(p)), wms, wmt, size), 0);
    vec2 q = p - 0.5;
    vec2 f = fract(q);
    ivec2 b = ivec2(floor(q));
    vec4 c00 = texelFetch(uTexture, wrapRenderTarget(b, wms, wmt, size), 0);
    vec4 c10 = texelFetch(uTexture, wrapRenderTarget(b + ivec2(1, 0), wms, wmt, size), 0);
    vec4 c01 = texelFetch(uTexture, wrapRenderTarget(b + ivec2(0, 1), wms, wmt, size), 0);
    vec4 c11 = texelFetch(uTexture, wrapRenderTarget(b + ivec2(1, 1), wms, wmt, size), 0);
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}

vec4 sampleTexture()
{
    // Texel coordinates: UV directly, or S/Q, T/Q times the texture size.
    vec2 texel = ((pc.flags & FLAG_FST) != 0u) ? gUV : (gSTQ.xy / gSTQ.z) * pc.textureSize;
    if ((pc.flags & FLAG_SOURCE_RT) != 0u && (pc.sourceScale != 1.0 || pc.sourceScaleY != 1.0))
    {
        vec4 rt = sampleRenderTarget(texel);
        return vec4(rt.rgb * 255.0, rt.a * 128.0);
    }
    // Mipmaps (TEX1, GS manual 7.2): the GS's level of detail comes from Q,
    // not from screen-space derivatives: LOD = K + 2^L * log2(1 / Q) (LCM
    // 0) or K (LCM 1), in 1/16 steps rounded up; minifying when it is
    // above 0, then MMIN's filter on the nearest level (the CPU GS's and
    // paraLLEl-GS's rule, findings/30 s.8).
    gLevelSize = pc.textureSize;
    gRegionMin = pc.regionMin;
    gRegionMax = pc.regionMax;
    bool linear = (pc.flags & FLAG_LINEAR) != 0u;
    uint mxl = pc.mipInfo & 7u;
    if (mxl > 0u && (pc.flags & FLAG_FST) == 0u)
    {
        uint mmin = (pc.mipInfo >> 3) & 7u;
        bool lcm = ((pc.mipInfo >> 6) & 1u) != 0u;
        float f = lcm ? pc.lodK : pc.lodK - pc.lodScale * log2(abs(gSTQ.z));
        float lod = ceil(f) * 0.0625 + pc.lodBias;
        bool minifying = lcm ? (pc.lodK * 0.0625 > 0.0) : (f > 0.0);
        linear = minifying ? (mmin == 4u || mmin == 5u) : (((pc.mipInfo >> 7) & 1u) != 0u);
        gLevel = int(clamp(lod, 0.0, float(mxl)) + 0.5);
        if (gLevel > 0)
        {
            float k = exp2(-float(gLevel));
            texel *= k;
            gLevelSize = max(vec2(1.0), floor(pc.textureSize * k));
            gRegionMin = floor(pc.regionMin * k);
            gRegionMax = floor(pc.regionMax * k);
        }
    }
    vec4 c;
    if (linear)
    {
        // Bilinear between the four texels around the sample, the GS's
        // way: weights from the position minus half a texel.
        vec2 p = texel - 0.5;
        vec2 f = fract(p);
        vec2 b = floor(p);
        vec4 c00 = fetchTexel(b);
        vec4 c10 = fetchTexel(b + vec2(1.0, 0.0));
        vec4 c01 = fetchTexel(b + vec2(0.0, 1.0));
        vec4 c11 = fetchTexel(b + vec2(1.0, 1.0));
        c = mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
    }
    else
    {
        c = fetchTexel(floor(texel));
    }
    // Decoded textures hold the GS's 0-255 values as 0-1; render targets
    // hold RGB / 255 and alpha / 128.
    if ((pc.flags & FLAG_SOURCE_RT) != 0u)
        return vec4(c.rgb * 255.0, c.a * 128.0);
    return c * 255.0;
}
#endif

bool alphaPasses(float a)
{
    uint atst = pc.flags & FLAG_ATST_MASK;
    float ref = pc.alphaRef;
    if (atst == 0u) return false;
    if (atst == 1u) return true;
    if (atst == 2u) return a < ref;
    if (atst == 3u) return a <= ref;
    if (atst == 4u) return a == ref;
    if (atst == 5u) return a >= ref;
    if (atst == 6u) return a > ref;
    return a != ref;
}

void main()
{
    // See gUV above (0 at 1x).
    vec2 shift = ((pc.flags & FLAG_SPRITE) != 0u) ? -0.5 * (pc.scale - 1.0) : vec2(0.0);
    gUV = vUV + shift.x * dFdx(vUV) + shift.y * dFdy(vUV);
    gSTQ = vSTQ + shift.x * dFdx(vSTQ) + shift.y * dFdy(vSTQ);
    vec4 shade = vColor + shift.x * dFdx(vColor) + shift.y * dFdy(vColor);
    // The GS's colours are integers: Gouraud values are floor(value + 1/256)
    // (findings/30 s.4).
    vec4 color = floor(shade + 1.0 / 256.0);
#ifdef TEXTURED
    vec4 tex = sampleTexture();
    uint tfx = (pc.flags >> FLAG_TFX_SHIFT) & 3u;
    bool tcc = (pc.flags & FLAG_TCC) != 0u;
    vec3 rgb;
    float a;
    // TEX0 TFX (GS manual 7.2 "Texture function"): MODULATE, DECAL,
    // HIGHLIGHT, HIGHLIGHT2; the products are in the GS's 128 = 1.0 scale.
    if (tfx == 0u)
    {
        rgb = floor(tex.rgb * color.rgb / 128.0);
        a = tcc ? floor(tex.a * color.a / 128.0) : color.a;
    }
    else if (tfx == 1u)
    {
        rgb = tex.rgb;
        a = tcc ? tex.a : color.a;
    }
    else if (tfx == 2u)
    {
        rgb = floor(tex.rgb * color.rgb / 128.0) + color.a;
        a = tcc ? tex.a + color.a : color.a;
    }
    else
    {
        rgb = floor(tex.rgb * color.rgb / 128.0) + color.a;
        a = tcc ? tex.a : color.a;
    }
    color = vec4(min(rgb, vec3(255.0)), min(a, 255.0));
#endif
    if ((pc.flags & FLAG_ATE) != 0u)
    {
        bool pass = alphaPasses(color.a);
        if ((pc.flags & FLAG_ATST_INVERT) != 0u)
            pass = !pass;
        if (!pass)
            discard;
    }
    if ((pc.flags & FLAG_FBA) != 0u)
        color.a = max(color.a, 128.0);
    if ((pc.flags & FLAG_DEST16) != 0u)
    {
        // A 16-bit buffer keeps 5 bits per channel and 1 of alpha. With
        // DTHE, DIMX's entry for the pixel's position (in PS2 pixels) is
        // added first (GS manual 7.2 "DIMX"), clamped as COLCLAMP does.
        if ((pc.flags & FLAG_DITHER) != 0u)
        {
            ivec2 p = ivec2(floor(gl_FragCoord.xy / pc.scale - vec2(0.0, pc.rowOffset))) & 3;
            uint bit = uint(4 * (4 * p.y + p.x));
            uint word = bit < 32u ? pc.dimx.x : pc.dimx.y;
            int entry = int((word >> (bit & 31u)) & 7u);
            if (entry >= 4)
                entry -= 8;
            color.rgb = clamp(color.rgb + float(entry), 0.0, 255.0);
        }
        color.rgb = floor(color.rgb / 8.0) * 8.0;
        color.a = color.a >= 128.0 ? 128.0 : 0.0;
    }
    oColor = vec4(color.rgb / 255.0, color.a / 128.0);
}
