// present.frag: the GS's CRT output for the native renderer (decision D19).
//
// Each enabled circuit reads its display buffer (DISPFB: FBP, FBW, DBX,
// DBY) as a rectangle of the output; PMODE merges them (GS manual 7.2
// "PMODE"): circuit 1 over circuit 2 with ALP (MMOD 1) or circuit 1's own
// alpha (MMOD 0), circuit 2 or BGCOLOR underneath (SLBG). The game shows the
// same buffer through both circuits one line apart, merged 50% (the
// anti-flicker blend of findings/28).
#version 450

layout(set = 0, binding = 0) uniform sampler2D uCircuit1;
layout(set = 0, binding = 1) uniform sampler2D uCircuit2;

layout(push_constant, std430) uniform PresentConstants
{
    vec2 offset1;      // circuit 1: image pixel of the output's top-left
    vec2 offset2;
    vec2 scale1;       // image pixels per output pixel (across, down)
    vec2 scale2;
    uint flags;        // bit 0 EN1, 1 EN2, 2 MMOD, 3 SLBG, 4 circuit 1 alpha is GS-scaled (render target)
    float alp;         // PMODE ALP / 255
    vec2 pad;
    vec4 background;   // BGCOLOR, 0-1
} pc;

layout(location = 0) out vec4 oColor;

// `scale` image pixels per output pixel. Above 1 (super-sampling, an
// option of the native renderer) the output pixel is the mean of the
// scale x scale image pixels it covers: the anti-aliasing.
vec4 readCircuit(sampler2D image, vec2 offset, vec2 scale)
{
    ivec2 size = textureSize(image, 0);
    if (max(scale.x, scale.y) < 1.5)
    {
        ivec2 at = ivec2(floor(offset + gl_FragCoord.xy * scale));
        if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, size)))
            return vec4(0.0);
        return texelFetch(image, at, 0);
    }
    int n = int(scale.x + 0.5); // super-sampling: the same factor both ways
    ivec2 base = ivec2(floor(offset)) + ivec2(floor(gl_FragCoord.xy)) * n;
    vec4 sum = vec4(0.0);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
            sum += texelFetch(image, clamp(base + ivec2(x, y), ivec2(0), size - 1), 0);
    return sum / float(n * n);
}

void main()
{
    bool en1 = (pc.flags & 1u) != 0u;
    bool en2 = (pc.flags & 2u) != 0u;
    vec4 c2 = ((pc.flags & 8u) != 0u) ? pc.background : (en2 ? readCircuit(uCircuit2, pc.offset2, pc.scale2) : vec4(0.0));
    if (!en1)
    {
        oColor = vec4(c2.rgb, 1.0);
        return;
    }
    vec4 c1 = readCircuit(uCircuit1, pc.offset1, pc.scale1);
    // MMOD 1: ALP; MMOD 0: circuit 1's alpha (stored as A / 128 in render
    // targets, so A / 255 is that times 128 / 255).
    float a = ((pc.flags & 4u) != 0u) ? pc.alp : clamp(c1.a * (((pc.flags & 16u) != 0u) ? 128.0 / 255.0 : 1.0), 0.0, 1.0);
    vec3 rgb = (en2 || (pc.flags & 8u) != 0u) ? mix(c2.rgb, c1.rgb, a) : c1.rgb * a;
    oColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
