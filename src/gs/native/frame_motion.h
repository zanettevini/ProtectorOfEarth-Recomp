// frame_motion.h: where each vertex of a game frame was one frame before (findings/82).
//
// WHAT IT IS FOR
//   Smooth Motion draws pictures between the game's frames: the game's
//   logic keeps its own rate and the renderer moves every vertex from its
//   place in the last frame to its place in this one. The two frames are
//   only lists of triangles in screen space, so this finds, for each
//   triangle of the new frame, the same triangle of the old one.
//
// HOW
//   - A triangle is recognised by what does not move: its draw state (a
//     number the caller gives, the same for the same state in both frames)
//     and its texture coordinates. The PS2 sends S, T and Q already divided
//     by the vertex's distance; S/Q and T/Q are the model's own coordinates
//     again. They are multiples of 1/4096 there, so rounding to 1/4096
//     hides the division's last bit. Triangles without a texture are told
//     apart by their colours.
//   - Several old triangles can look the same (a model drawn twice, the
//     particles of an effect). The one after the previous triangle's match
//     is tried first: a mesh keeps its order. It is taken when it moved as
//     the previous one did; otherwise the nearest one of the same looks,
//     counting from where the previous motion would have put it.
//   - One motion per point: the first match that has a vertex at a place
//     decides for every triangle with a vertex exactly there, so
//     neighbours stay joined, and a surface drawn twice (a light over a
//     wall) moves as one.
//   - What has no match (culled a frame ago, cut by the screen's edge)
//     follows the points it shares, or else the rest of its triangle or of
//     its mesh; failing that it stays where it is now.
//   - A cut: when most of the picture has no match, nothing moves (the
//     caller shows the new frame as it is).
//
// No Vulkan and no game types, so tests/runtime/test_frame_motion.cpp can
// use it alone. One Matcher per thread; its memory is reused.

#pragma once

#include "native_frame.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ben10::native
{
    // Consecutive vertices of a frame (triangle list) with one draw state.
    struct MotionRun
    {
        uint32_t first = 0;
        uint32_t count = 0;
        uint64_t state = 0;    // equal states: equal numbers, in both frames
        bool textured = false;
        bool fixed = false;    // never moves (clears, the copy to the display)
    };

    struct MotionStats
    {
        uint32_t triangles = 0; // that could move
        uint32_t matched = 0;
        uint32_t followed = 0;  // no match, moved with a neighbour
        uint32_t still = 0;     // no match, not moved
        bool cut = false;       // too little matched: nothing moves
        float largest = 0.0f;   // the longest way of a vertex, PS2 pixels
    };

    class MotionMatcher
    {
    public:
        // `from` becomes, for each vertex of `now`, the vertex to start
        // from: position, colour and texture coordinates one frame ago.
        // `farthest`: how far (PS2 pixels) a vertex may have come in this
        // time.
        MotionStats find(const std::vector<Vertex> &before, const std::vector<MotionRun> &runsBefore,
                         const std::vector<Vertex> &now, const std::vector<MotionRun> &runsNow, float farthest,
                         std::vector<Vertex> &from)
        {
            MotionStats stats;
            from.assign(now.begin(), now.end());
            index(before, runsBefore);
            openPoints(now.size());
            m_open.clear();
            m_match.assign(now.size() / 3u, kNone);

            int64_t last = -1; // the previous triangle's match
            float lastX = 0.0f, lastY = 0.0f;
            uint64_t lastState = 0;
            for (const MotionRun &run : runsNow)
            {
                if (run.fixed)
                    continue;
                if (run.state != lastState)
                {
                    lastState = run.state;
                    last = -1;
                }
                for (uint32_t i = run.first; i + 3u <= run.first + run.count; i += 3u)
                {
                    ++stats.triangles;
                    const uint64_t looks = signature(&now[i], run);
                    const uint32_t j = choose(before, &now[i], looks, last, lastX, lastY, farthest);
                    if (j == kNone)
                    {
                        last = -1;
                        continue;
                    }
                    ++stats.matched;
                    m_used[j] = 1u;
                    m_match[i / 3u] = j;
                    last = j;
                    centreMotion(&before[size_t(m_triangles[j].vertex)], &now[i], lastX, lastY);
                }
            }
            // Mostly new: another camera, another room, a menu.
            if (stats.matched * 5u < stats.triangles * 2u)
            {
                stats.cut = true;
                stats.still = stats.triangles;
                return stats;
            }
            for (size_t t = 0; t < m_match.size(); ++t)
            {
                if (m_match[t] == kNone)
                    continue;
                const Vertex *old = &before[size_t(m_triangles[m_match[t]].vertex)];
                for (uint32_t v = 0; v < 3u; ++v)
                {
                    const Vertex &here = now[t * 3u + v];
                    Vertex &out = from[t * 3u + v];
                    Point &p = point(here);
                    if (!p.known)
                    {
                        p.known = true;
                        p.dx = old[v].x - here.x;
                        p.dy = old[v].y - here.y;
                        p.dz = old[v].depth - here.depth;
                        stats.largest = std::max(stats.largest, std::max(std::fabs(p.dx), std::fabs(p.dy)));
                    }
                    out = old[v];
                    out.x = here.x + p.dx;
                    out.y = here.y + p.dy;
                    out.depth = here.depth + p.dz;
                }
            }
            for (const MotionRun &run : runsNow)
            {
                if (run.fixed)
                    continue;
                // The motion of the mesh's nearest triangle that has one,
                // before or after, for those that share no point with any.
                m_open.clear();
                bool have = false;
                Point mesh{};
                for (uint32_t i = run.first; i + 3u <= run.first + run.count; i += 3u)
                {
                    if (m_match[i / 3u] != kNone)
                    {
                        mesh = point(now[i]);
                        if (!have)
                            for (const uint32_t waiting : m_open)
                                follow(now, from, waiting, mesh);
                        have = true;
                        continue;
                    }
                    const Point *known = nullptr;
                    uint32_t missing = 0;
                    for (uint32_t v = 0; v < 3u; ++v)
                        if (const Point &p = point(now[i + v]); p.known)
                            known = &p;
                        else
                            ++missing;
                    if (known || have)
                    {
                        const Point motion = known ? *known : mesh;
                        follow(now, from, i, motion);
                        ++stats.followed;
                    }
                    else
                        m_open.push_back(i);
                }
                if (have)
                    stats.followed += uint32_t(m_open.size());
                else
                    stats.still += uint32_t(m_open.size());
            }
            return stats;
        }

    private:
        static constexpr uint32_t kNone = 0xFFFFFFFFu;
        static constexpr uint32_t kMostLooked = 48u; // old triangles of the same looks compared at most

        struct Triangle
        {
            uint64_t looks = 0;
            uint32_t vertex = 0;
            uint32_t next = kNone; // the next one with the same slot
        };

        struct Point
        {
            uint32_t x = 0, y = 0, z = 0;
            uint32_t stamp = 0;
            bool known = false;
            float dx = 0.0f, dy = 0.0f, dz = 0.0f;
        };

        static uint64_t mix(uint64_t hash, uint64_t v)
        {
            hash = (hash ^ v) * 0x9FB21C651E98DF25ull;
            return hash ^ (hash >> 32);
        }

        static uint64_t signature(const Vertex *v, const MotionRun &run)
        {
            uint64_t hash = run.state ^ 0xA0761D6478BD642Full;
            for (uint32_t i = 0; i < 3u; ++i)
            {
                if (!run.textured)
                {
                    hash = mix(hash, v[i].rgba);
                    continue;
                }
                // UV draws keep Q at 1 and S, T at 0 (and the other way
                // round for STQ), so both together tell either kind.
                const float inverse = v[i].q != 0.0f ? 4096.0f / v[i].q : 0.0f;
                hash = mix(hash, (uint64_t(uint32_t(round(v[i].s * inverse))) << 32) | uint32_t(round(v[i].t * inverse)));
                hash = mix(hash, (uint64_t(uint32_t(round(v[i].u * 16.0f))) << 32) | uint32_t(round(v[i].v * 16.0f)));
            }
            return hash;
        }

        static int32_t round(float v)
        {
            v = std::clamp(v, -2.0e9f, 2.0e9f); // also a NaN to a number below
            return v == v ? int32_t(std::lrintf(v)) : 0;
        }

        // The old frame's triangles by looks.
        void index(const std::vector<Vertex> &before, const std::vector<MotionRun> &runs)
        {
            m_triangles.clear();
            for (const MotionRun &run : runs)
            {
                if (run.fixed)
                    continue;
                for (uint32_t i = run.first; i + 3u <= run.first + run.count; i += 3u)
                    m_triangles.push_back({signature(&before[i], run), i, kNone});
            }
            const size_t slots = std::bit_ceil(std::max<size_t>(64u, m_triangles.size() * 2u));
            m_heads.assign(slots, kNone);
            m_used.assign(m_triangles.size(), 0u);
            for (size_t t = m_triangles.size(); t-- > 0;) // backwards: each list in the frame's order
            {
                uint32_t &head = m_heads[slot(m_triangles[t].looks)];
                m_triangles[t].next = head;
                head = uint32_t(t);
            }
        }

        size_t slot(uint64_t hash) const { return size_t(hash ^ (hash >> 29)) & (m_heads.size() - 1u); }

        static void centreMotion(const Vertex *before, const Vertex *now, float &dx, float &dy)
        {
            dx = (before[0].x + before[1].x + before[2].x - now[0].x - now[1].x - now[2].x) * (1.0f / 3.0f);
            dy = (before[0].y + before[1].y + before[2].y - now[0].y - now[1].y - now[2].y) * (1.0f / 3.0f);
        }

        // Whether every vertex came from within `farthest`.
        static bool within(const Vertex *before, const Vertex *now, float farthest)
        {
            for (uint32_t v = 0; v < 3u; ++v)
                if (!(std::fabs(before[v].x - now[v].x) <= farthest && std::fabs(before[v].y - now[v].y) <= farthest))
                    return false;
            return true;
        }

        uint32_t choose(const std::vector<Vertex> &before, const Vertex *now, uint64_t looks, int64_t last, float lastX,
                        float lastY, float farthest) const
        {
            // The one after the previous match, moved alike.
            if (last >= 0 && size_t(last) + 1u < m_triangles.size())
            {
                const uint32_t next = uint32_t(last) + 1u;
                if (m_triangles[next].looks == looks && !m_used[next])
                {
                    const Vertex *old = &before[size_t(m_triangles[next].vertex)];
                    float dx = 0.0f, dy = 0.0f;
                    centreMotion(old, now, dx, dy);
                    const float slack = 2.0f + 0.25f * (std::fabs(lastX) + std::fabs(lastY));
                    if (std::fabs(dx - lastX) <= slack && std::fabs(dy - lastY) <= slack && within(old, now, farthest))
                        return next;
                }
            }
            uint32_t best = kNone;
            float bestCost = 0.0f;
            uint32_t looked = 0;
            for (uint32_t t = m_heads[slot(looks)]; t != kNone && looked < kMostLooked; t = m_triangles[t].next)
            {
                if (m_triangles[t].looks != looks || m_used[t])
                    continue;
                ++looked;
                const Vertex *old = &before[size_t(m_triangles[t].vertex)];
                if (!within(old, now, farthest))
                    continue;
                // How far it came, how much its shape changed, and how far
                // that is from what the triangle before it did.
                float cost = 0.0f, dx = 0.0f, dy = 0.0f;
                centreMotion(old, now, dx, dy);
                for (uint32_t v = 0; v < 3u; ++v)
                    cost += std::fabs(old[v].x - now[v].x) + std::fabs(old[v].y - now[v].y) +
                            2.0f * (std::fabs(old[v].x - now[v].x - dx) + std::fabs(old[v].y - now[v].y - dy));
                if (last >= 0)
                    cost = 0.5f * cost + 1.5f * (std::fabs(dx - lastX) + std::fabs(dy - lastY));
                if (best == kNone || cost < bestCost)
                {
                    best = t;
                    bestCost = cost;
                }
            }
            return best;
        }

        // ---- one motion per point --------------------------------------

        void openPoints(size_t vertices)
        {
            const size_t slots = std::bit_ceil(std::max<size_t>(64u, vertices * 2u));
            if (m_points.size() < slots)
            {
                m_points.assign(slots, Point{});
                m_stamp = 0;
            }
            if (++m_stamp == 0u)
            {
                std::fill(m_points.begin(), m_points.end(), Point{});
                m_stamp = 1u;
            }
        }

        Point &point(const Vertex &v)
        {
            const uint32_t x = std::bit_cast<uint32_t>(v.x), y = std::bit_cast<uint32_t>(v.y),
                           z = std::bit_cast<uint32_t>(v.depth);
            uint64_t hash = mix(mix(0x2545F4914F6CDD1Dull, (uint64_t(x) << 32) | y), z);
            for (size_t at = size_t(hash);; ++at)
            {
                Point &p = m_points[at & (m_points.size() - 1u)];
                if (p.stamp != m_stamp)
                {
                    p = Point{x, y, z, m_stamp, false, 0.0f, 0.0f, 0.0f};
                    return p;
                }
                if (p.x == x && p.y == y && p.z == z)
                    return p;
            }
        }

        // An unmatched triangle at vertex `i`: each point's own motion, or
        // `motion` where it has none (its neighbours' then too).
        void follow(const std::vector<Vertex> &now, std::vector<Vertex> &from, uint32_t i, Point motion)
        {
            for (uint32_t v = 0; v < 3u; ++v)
            {
                Point &p = point(now[i + v]);
                if (!p.known)
                {
                    p.known = true;
                    p.dx = motion.dx;
                    p.dy = motion.dy;
                    p.dz = motion.dz;
                }
                from[i + v].x = now[i + v].x + p.dx;
                from[i + v].y = now[i + v].y + p.dy;
                from[i + v].depth = now[i + v].depth + p.dz;
            }
        }

        std::vector<Triangle> m_triangles; // the old frame's
        std::vector<uint32_t> m_heads;
        std::vector<uint8_t> m_used;
        std::vector<uint32_t> m_match;     // per triangle of the new frame
        std::vector<uint32_t> m_open;
        std::vector<Point> m_points;
        uint32_t m_stamp = 0;
    };

    // The vertices `share` of the way (0-1) from `from` to `now`. `out` may be
    // GPU memory mapped write-combined: written once, in order, never read.
    inline void between(const Vertex *from, const Vertex *now, size_t count, float share, Vertex *out)
    {
        const float rest = 1.0f - share;
        const uint32_t weight = uint32_t(std::lround(std::clamp(share, 0.0f, 1.0f) * 256.0f));
        for (size_t i = 0; i < count; ++i)
        {
            const Vertex &a = from[i];
            const Vertex &b = now[i];
            Vertex v;
            v.x = a.x * rest + b.x * share;
            v.y = a.y * rest + b.y * share;
            v.depth = a.depth * rest + b.depth * share;
            if (a.rgba == b.rgba)
                v.rgba = b.rgba;
            else
            {
                // Two channels at a time, 8 bits of room each.
                const uint32_t even = (((a.rgba & 0x00FF00FFu) * (256u - weight) + (b.rgba & 0x00FF00FFu) * weight) >> 8) & 0x00FF00FFu;
                const uint32_t odd = (((a.rgba >> 8) & 0x00FF00FFu) * (256u - weight) + ((b.rgba >> 8) & 0x00FF00FFu) * weight) & 0xFF00FF00u;
                v.rgba = even | odd;
            }
            v.s = a.s * rest + b.s * share;
            v.t = a.t * rest + b.t * share;
            v.q = a.q * rest + b.q * share;
            v.u = a.u * rest + b.u * share;
            v.v = a.v * rest + b.v * share;
            out[i] = v;
        }
    }
}
