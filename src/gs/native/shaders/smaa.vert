// smaa.vert: the triangle over the whole picture for SMAA's three passes
// (edge_smoother.h), with the coordinates each one's pixel shader wants.
// SMAA_PASS: 0 edges, 1 weights, 2 blending.
#version 450
#extension GL_GOOGLE_include_directive : require

#define SMAA_INCLUDE_VS 1
#define SMAA_INCLUDE_PS 0
#include "smaa_common.glsl"

layout(location = 0) out vec2 oAt;
#if SMAA_PASS == 2
layout(location = 1) out vec4 oOffset;
#else
layout(location = 1) out vec4 oOffset[3];
#endif
#if SMAA_PASS == 1
layout(location = 4) out vec2 oPixel;
#endif

void main()
{
    vec2 at = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);
    oAt = at;
#if SMAA_PASS == 0
    SMAAEdgeDetectionVS(at, oOffset);
#elif SMAA_PASS == 1
    SMAABlendingWeightCalculationVS(at, oPixel, oOffset);
#else
    SMAANeighborhoodBlendingVS(at, oOffset);
#endif
}
