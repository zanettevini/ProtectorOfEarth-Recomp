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

vec4 fetchTexel(vec2 texel)
{
    uint wms = (pc.flags >> FLAG_WMS_SHIFT) & 3u;
    uint wmt = (pc.flags >> FLAG_WMT_SHIFT) & 3u;
    vec2 t = vec2(wrapCoord(texel.x, wms, pc.textureSize.x, pc.regionMin.x, pc.regionMax.x),
                  wrapCoord(texel.y, wmt, pc.textureSize.y, pc.regionMin.y, pc.regionMax.y));
    // A decoded texture is stored at 1 pixel per texel; a render target
    // sampled as a texture at the renderer's scale, from its row offset.
    ivec2 size = textureSize(uTexture, 0);
    ivec2 at = ivec2(floor((t + pc.sourceOffset) * pc.sourceScale + 0.5 * (pc.sourceScale - 1.0)));
    return texelFetch(uTexture, clamp(at, ivec2(0), size - 1), 0);
}

vec4 sampleTexture()
{
    // Texel coordinates: UV directly, or S/Q, T/Q times the texture size.
    vec2 texel = ((pc.flags & FLAG_FST) != 0u) ? vUV : (vSTQ.xy / vSTQ.z) * pc.textureSize;
    vec4 c;
    if ((pc.flags & FLAG_LINEAR) != 0u)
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
    // The GS's colours are integers: Gouraud values are floor(value + 1/256)
    // (findings/30 s.4).
    vec4 color = floor(vColor + 1.0 / 256.0);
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
    float storedAlpha = color.a;
    oColor = vec4(color.rgb / 255.0, storedAlpha / 128.0);
}
