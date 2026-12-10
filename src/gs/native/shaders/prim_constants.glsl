// prim_constants.glsl: the push constants shared by prim.vert and
// prim.frag (native_renderer.cpp, struct PushConstants, same layout).
layout(push_constant, std430) uniform PushConstants
{
    vec2 scale;          // target pixels per PS2 pixel
    vec2 invTargetSize;  // 1 / target size in pixels
    float rowOffset;     // PS2 lines added to y (a buffer inside a larger one)
    uint flags;          // FLAG_* below
    float alphaRef;      // TEST AREF
    float sourceScale;   // image pixels per texel of the sampled texture, across (sourceScaleY: down)
    vec2 textureSize;    // texels (TW, TH as sizes)
    vec2 regionMin;      // REGION_CLAMP / REGION_REPEAT bounds, texels
    vec2 regionMax;
    vec2 sourceOffset;   // a render target sampled as texture: its row offset, texels
    uvec2 dimx;          // DIMX: 16 signed 3-bit entries, entry (x, y) at bit 4 * (4 * y + x)
    float lodK;          // TEX1 K (in 1/16)
    float lodScale;      // 2^(TEX1 L + 4)
    uint mipInfo;        // bits 0-2 MXL (levels in the image - 1), 3-5 MMIN, 6 LCM, 7 MMAG
    float lodBias;       // levels added to the GS's choice (an option: negative is sharper)
    float sourceScaleY;  // image pixels per texel down (differs from sourceScale for a picture of an exact size)
} pc;

// Image pixels per texel of a render target sampled as a texture.
vec2 sourceScale2() { return vec2(pc.sourceScale, pc.sourceScaleY); }

// flags
const uint FLAG_ATST_MASK    = 7u;        // TEST ATST (0 never ... 7 notequal)
const uint FLAG_ATE          = 1u << 3;   // alpha test on
const uint FLAG_ATST_INVERT  = 1u << 4;   // draw the pixels that fail instead
const uint FLAG_TFX_SHIFT    = 5u;        // TEX0 TFX (2 bits)
const uint FLAG_TCC          = 1u << 7;   // TEX0 TCC
const uint FLAG_FST          = 1u << 8;   // UV instead of STQ
const uint FLAG_WMS_SHIFT    = 9u;        // CLAMP WMS (2 bits)
const uint FLAG_WMT_SHIFT    = 11u;       // CLAMP WMT (2 bits)
const uint FLAG_LINEAR       = 1u << 13;  // bilinear filtering
const uint FLAG_SOURCE_RT    = 1u << 14;  // the texture is a render target (colour in 0-1, alpha 1.0 = 128)
const uint FLAG_FBA          = 1u << 15;  // FBA: alpha MSB set on write
const uint FLAG_DEST16       = 1u << 16;  // the target is a 16-bit buffer: 5 bits per channel
const uint FLAG_DITHER       = 1u << 17;  // DTHE with a 16-bit target: DIMX added first
const uint FLAG_SPRITE       = 1u << 18;  // sprites: edges on target block boundaries (prim.vert)
