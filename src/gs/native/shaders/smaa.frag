// smaa.frag: SMAA's three passes (edge_smoother.h): where the colour of the
// picture jumps, how much of each neighbour the pixels beside such an edge
// get, and the picture blended so. SMAA_PASS as in smaa.vert.
#version 450
#extension GL_GOOGLE_include_directive : require

#define SMAA_INCLUDE_VS 0
#define SMAA_INCLUDE_PS 1
#include "smaa_common.glsl"

layout(location = 0) in vec2 iAt;

#if SMAA_PASS == 0
layout(set = 0, binding = 0) uniform sampler2D uPicture;
layout(location = 1) in vec4 iOffset[3];
layout(location = 0) out vec2 oEdges;
void main()
{
    oEdges = SMAAColorEdgeDetectionPS(iAt, iOffset, uPicture);
}
#elif SMAA_PASS == 1
layout(set = 0, binding = 0) uniform sampler2D uEdges;
layout(set = 0, binding = 1) uniform sampler2D uArea;
layout(set = 0, binding = 2) uniform sampler2D uSearch;
layout(location = 1) in vec4 iOffset[3];
layout(location = 4) in vec2 iPixel;
layout(location = 0) out vec4 oWeights;
void main()
{
    oWeights = SMAABlendingWeightCalculationPS(iAt, iPixel, iOffset, uEdges, uArea, uSearch, vec4(0.0));
}
#else
layout(set = 0, binding = 0) uniform sampler2D uPicture;
layout(set = 0, binding = 1) uniform sampler2D uWeights;
layout(location = 1) in vec4 iOffset;
layout(location = 0) out vec4 oColor;
void main()
{
    oColor = vec4(SMAANeighborhoodBlendingPS(iAt, iOffset, uPicture, uWeights).rgb, 1.0);
}
#endif
