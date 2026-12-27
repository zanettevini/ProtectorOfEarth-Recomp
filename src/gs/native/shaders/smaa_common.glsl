// smaa_common.glsl: SMAA as smaa.vert and smaa.frag use it. SMAA.hlsl comes
// with Granite (assets/shaders/post).
//
// The steps, diagonals and corners are those of SMAA's HIGH preset; the
// threshold (the smallest jump of a colour channel, of 1, that is an edge)
// is ULTRA's: many of the game's scenes are dark.

layout(push_constant, std430) uniform Metrics
{
    vec4 size; // 1 / width, 1 / height, width, height
} pc;

#define SMAA_RT_METRICS pc.size
#define SMAA_GLSL_4
#define SMAA_THRESHOLD 0.05
#define SMAA_MAX_SEARCH_STEPS 16
#define SMAA_MAX_SEARCH_STEPS_DIAG 8
#define SMAA_CORNER_ROUNDING 25
#include "SMAA.hlsl"
