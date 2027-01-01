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
//   - Most of the picture is models the game keeps in one place, and the
//     runtime says which one each triangle is from, and its number in it
//     (TriangleName, findings/85). Those are matched first, by name; of
//     several objects with one model each goes with the one it is most like.
//     What follows is for the rest: the packets the game writes anew every
//     frame (particles, the HUD).
//   - A triangle is recognised by what does not move: its draw state (a
//     number the caller gives, the same for the same state in both frames)
//     and its texture coordinates. The PS2 sends S, T and Q already divided
//     by the vertex's distance; S/Q and T/Q are the model's own coordinates
//     again. They are multiples of 1/4096 there, so rounding to 1/4096
//     hides the division's last bit. Triangles without a texture are told
//     apart by their colours.
//   - Many look the same: tiled ground, black outlines, the particles of an
//     effect. So the sure ones go first (steps 1-2) and guide the rest:
//     1. triangles whose looks are there once in each frame, and pieces of
//        many alike (an outline) that are as long in both and move as one;
//     2. from those, along the order of drawing, forwards and backwards: a
//        mesh is drawn in the same order every frame, but for the triangles
//        that turned away or came into view;
//     3. the sure ones say how the picture around a place moves at some
//        depth (MotionField: the camera, mostly);
//     4. what is left takes the triangle of its looks that fits this best,
//        and its followers in the order again. When nothing fits, or two fit
//        alike, it has no match.
//   - One motion per point: what most of the triangles with a vertex
//     exactly there say, so neighbours stay joined, and a surface drawn
//     twice (a light over a wall) moves as one. A triangle whose corners
//     would then come from two different things (two enemies of one model)
//     goes its own way: never a sheet across the picture.
//   - What has no match (it faced away a frame ago, or was cut by the
//     screen's edge) follows the points it shares, else what was drawn just
//     before or after it beside it, else the picture around it. Things
//     drawn flat on the screen (the HUD) stay where they are.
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
#include <utility>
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
        bool flat = false;     // drawn on the screen, not in the world (the HUD): the camera does not move it
    };

    struct MotionStats
    {
        uint32_t triangles = 0; // that could move
        uint32_t matched = 0;
        uint32_t followed = 0;  // no match, moved with a neighbour
        uint32_t still = 0;     // no match, not moved
        bool cut = false;       // too little matched: nothing moves
        float largest = 0.0f;   // the longest way of a vertex, PS2 pixels
        // Names (TriangleName, findings/85), in triangles:
        uint32_t named = 0;     // that have one
        uint32_t byName = 0;    // matched by it
        uint32_t newNames = 0;  // whose mesh was not in the frame before
        uint32_t refused = 0;   // whose mesh was, but too far or of another shape
    };

    // How the picture moves around a place, from the triangles that are sure:
    // a grid over the screen with a few of them in each cell. What is near
    // the camera moves more than what is far behind it, so those of about
    // the same depth count most.
    class MotionField
    {
    public:
        void clear()
        {
            m_cells.assign(size_t(kAcross) * kDown, Cell{});
            m_any = false;
        }

        // `ratio`: the old depth by the new one. Depth goes with one over
        // the distance, so a thing twice as far moves half as much in it.
        void add(const Vertex &at, float dx, float dy, float ratio)
        {
            Cell &cell = m_cells[cellOf(at.x, at.y)];
            m_any = true;
            // The first few, then in turn over them: a spread of the cell's.
            cell.samples[cell.count++ % kSamples] = {at.x, at.y, at.depth, dx, dy, ratio};
        }

        bool any() const { return m_any; }

        // The motion at a place; false when nothing sure is near.
        bool at(const Vertex &v, float &dx, float &dy, float &dz) const
        {
            if (!m_any)
                return false;
            const int cx = column(v.x), cy = row(v.y);
            float weight = 0.0f;
            dx = dy = dz = 0.0f;
            for (int reach = 1; reach <= 4 && weight == 0.0f; reach += 3)
                for (int y = std::max(0, cy - reach); y <= std::min(kDown - 1, cy + reach); ++y)
                    for (int x = std::max(0, cx - reach); x <= std::min(kAcross - 1, cx + reach); ++x)
                    {
                        const Cell &cell = m_cells[size_t(y) * kAcross + size_t(x)];
                        for (uint32_t i = 0; i < std::min(cell.count, kSamples); ++i)
                        {
                            const Sample &s = cell.samples[i];
                            const float ax = s.x - v.x, ay = s.y - v.y;
                            const float larger = std::max(std::max(s.depth, v.depth), 1.0e-9f);
                            const float az = (s.depth - v.depth) / larger; // depth goes with 1 / distance
                            const float w = 1.0f / (1.0f + (ax * ax + ay * ay) * (1.0f / 900.0f) + az * az * 60.0f);
                            const float ww = w * w;
                            weight += ww;
                            dx += ww * s.dx;
                            dy += ww * s.dy;
                            dz += ww * s.ratio;
                        }
                    }
            if (weight == 0.0f)
                return false;
            dx /= weight;
            dy /= weight;
            dz = v.depth * (std::clamp(dz / weight, 0.25f, 4.0f) - 1.0f);
            return true;
        }

    private:
        static constexpr int kAcross = 24, kDown = 18; // cells of 32 x 32 from (-64, -64)
        static constexpr uint32_t kSamples = 6;
        struct Sample
        {
            float x, y, depth, dx, dy, ratio;
        };
        struct Cell
        {
            uint32_t count = 0;
            Sample samples[kSamples];
        };
        static int column(float x) { return x == x ? int(std::clamp((x + 64.0f) * (1.0f / 32.0f), 0.0f, float(kAcross - 1))) : 0; }
        static int row(float y) { return y == y ? int(std::clamp((y + 64.0f) * (1.0f / 32.0f), 0.0f, float(kDown - 1))) : 0; }
        static size_t cellOf(float x, float y) { return size_t(row(y)) * kAcross + size_t(column(x)); }

        std::vector<Cell> m_cells;
        bool m_any = false;
    };

    class MotionMatcher
    {
    public:
        // `from` becomes, for each vertex of `now`, the vertex to start
        // from: position, colour and texture coordinates one frame ago.
        // `farthest`: how far (PS2 pixels) a vertex may have come in this
        // time. The names of both frames' triangles, when there are any: one
        // for every three vertices.
        MotionStats find(const std::vector<Vertex> &before, const std::vector<MotionRun> &runsBefore,
                         const std::vector<Vertex> &now, const std::vector<MotionRun> &runsNow, float farthest,
                         std::vector<Vertex> &from, const std::vector<TriangleName> *namesBefore = nullptr,
                         const std::vector<TriangleName> *namesNow = nullptr)
        {
            MotionStats stats;
            from.assign(now.begin(), now.end());
            m_before = before.data();
            m_now = now.data();
            m_farthest = farthest;
            list(before, runsBefore, m_old);
            list(now, runsNow, m_new);
            stats.triangles = uint32_t(m_new.size());
            m_match.assign(m_new.size(), kNone);
            m_used.assign(m_old.size(), 0u);
            bool named = false;

            // 0: the meshes the game names.
            if (namesBefore && namesNow && namesBefore->size() * 3u == before.size() && namesNow->size() * 3u == now.size())
            {
                m_namesBefore = namesBefore->data();
                m_namesNow = namesNow->data();
                named = true;
                nameParts(stats);
                // The same meshes, seen from somewhere else.
                if (stats.refused > 64u && stats.refused > stats.byName && stats.refused * 4u > stats.triangles)
                {
                    stats.cut = true;
                    stats.still = stats.triangles;
                    return stats;
                }
            }
            index();

            // 1: once in each frame.
            for (size_t i = 0; i < m_new.size(); ++i)
            {
                const uint32_t head = m_new[i].head;
                if (m_match[i] != kNone || head == kNone || m_old[head].seen != 1u || m_old[head].copies != 1u || m_used[head])
                    continue;
                if (within(head, i, 2.0f * farthest))
                    take(i, head);
            }
            blocks();
            // 2: along the order.
            along(false);
            along(true);
            // 3: how the picture moves.
            m_field.clear();
            for (size_t i = 0; i < m_new.size(); ++i)
                if (m_match[i] != kNone && !m_new[i].flat && !m_new[i].unclear)
                    learn(i);
            if (named)
            {
                // For the triangles of objects that share their mesh, what was
                // found so far says how the picture moves, but not which of
                // the objects each belongs to: one that is seen once in each
                // frame may be another enemy's.
                m_guess = m_match;
                for (size_t i = 0; i < m_new.size(); ++i)
                    if (m_new[i].many && m_match[i] != kNone)
                    {
                        m_used[m_match[i]] = 0u;
                        m_match[i] = kNone;
                    }
                nameObjects(stats);
                for (size_t i = 0; i < m_new.size(); ++i)
                    if (m_new[i].many && m_match[i] == kNone && m_new[i].head != kNone && m_guess[i] != kNone && !m_used[m_guess[i]])
                        take(i, m_guess[i]);
                for (size_t i = 0; i < m_new.size(); ++i)
                    if (m_new[i].many && m_match[i] != kNone && !m_new[i].flat && (m_new[i].unclear || m_match[i] != m_guess[i]))
                        learn(i);
            }
            size_t sure = countMatches();
            // 4: the rest, the best fits first. Each round's are as good as
            // sure for the next: from the edges of what is known inwards.
            for (uint32_t round = 0; round < kRounds; ++round)
            {
                m_work = kMostWork; // a round that finds little must not use up the next one's
                m_fresh.clear();
                for (size_t i = 0; i < m_new.size(); ++i)
                {
                    if (m_match[i] != kNone || m_new[i].head == kNone)
                        continue;
                    if (i > 0 && m_match[i - 1u] != kNone)
                        follow(i, i - 1u, false);
                    if (m_match[i] == kNone)
                    {
                        const uint32_t j = choose(i, sure, round);
                        if (j != kNone)
                            take(i, j);
                    }
                    if (m_match[i] != kNone)
                        m_fresh.push_back(uint32_t(i));
                }
                for (const uint32_t i : m_fresh)
                    if (!m_new[i].flat)
                        learn(i);
                sure += m_fresh.size();
                if (round + 1u < kRounds)
                {
                    along(false);
                    along(true);
                }
            }
            stats.matched = uint32_t(countMatches());
            // Mostly new: another camera, another room, a menu.
            if (stats.matched * 5u < stats.triangles * 2u)
            {
                stats.cut = true;
                stats.still = stats.triangles;
                return stats;
            }

            // One motion for each point: what most of its triangles say.
            findPoints();
            for (size_t i = 0; i < m_new.size(); ++i)
            {
                if (m_match[i] == kNone)
                    continue;
                const Vertex *old = m_before + m_old[m_match[i]].vertex;
                const Vertex *here = m_now + m_new[i].vertex;
                for (uint32_t v = 0; v < 3u; ++v)
                    m_points[m_pointOf[i * 3u + v]].vote(old[v].x - here[v].x, old[v].y - here[v].y, old[v].depth - here[v].depth);
            }
            for (size_t i = 0; i < m_new.size(); ++i)
            {
                const uint32_t first = m_new[i].vertex;
                const Vertex *here = m_now + first;
                const Vertex *old = m_match[i] != kNone ? m_before + m_old[m_match[i]].vertex : nullptr;
                const bool slid = old && m_old[m_match[i]].looks != m_new[i].looks;
                Motion corner[3];
                uint32_t known = 0;
                for (uint32_t v = 0; v < 3u; ++v)
                {
                    Point &p = m_points[m_pointOf[i * 3u + v]];
                    if (!p.known() && !m_new[i].flat)
                    {
                        // New here: with its own thing, else with the picture.
                        Motion m;
                        if (beside(i, m.dx, m.dy))
                        {
                            float x = 0.0f, y = 0.0f;
                            m_field.at(here[v], x, y, m.dz);
                            p.vote(m.dx, m.dy, m.dz);
                        }
                        else if (m_field.at(here[v], m.dx, m.dy, m.dz))
                            p.vote(m.dx, m.dy, m.dz);
                    }
                    if (p.known())
                    {
                        corner[v] = p.best();
                        ++known;
                    }
                }
                // Corners that would come from two different things make a
                // sheet across the picture. Then the triangle goes its own
                // way: as its match, or whole with one of its corners. A
                // small gap beside it is not seen.
                if (known != 0u && sheet(here, corner))
                {
                    if (old)
                        for (uint32_t v = 0; v < 3u; ++v)
                            corner[v] = {old[v].x - here[v].x, old[v].y - here[v].y, old[v].depth - here[v].depth};
                    if (!old || sheet(here, corner))
                    {
                        const Motion one = middle(corner);
                        corner[0] = corner[1] = corner[2] = one;
                    }
                }
                for (uint32_t v = 0; v < 3u; ++v)
                {
                    Vertex &out = from[first + v];
                    if (old)
                        out = old[v]; // its colour and texture coordinates
                    if (slid)
                        slide(old[0], here[0], here[v], out);
                    out.x = here[v].x + corner[v].dx;
                    out.y = here[v].y + corner[v].dy;
                    out.depth = here[v].depth + corner[v].dz;
                    stats.largest = std::max(stats.largest, std::max(std::fabs(corner[v].dx), std::fabs(corner[v].dy)));
                }
                if (!old)
                    ++(known != 0u ? stats.followed : stats.still);
            }
            return stats;
        }

    private:
        static constexpr uint32_t kNone = 0xFFFFFFFFu;
        static constexpr uint32_t kRounds = 3u;
        // What choose() may do in a round, in comparisons, a look at what is
        // around counted as kLookAround of them: some milliseconds. What is
        // left then has no match.
        static constexpr uint32_t kMostWork = 400000u;
        static constexpr uint32_t kLookAround = 24u;
        static constexpr uint32_t kMostLooked = 96u; // old triangles of the same looks compared at most

        struct Triangle
        {
            uint64_t looks = 0;
            uint64_t state = 0;
            float x = 0.0f, y = 0.0f; // its centre
            uint32_t vertex = 0;
            uint32_t next = kNone;  // old: the next one of the same looks
            uint32_t head = kNone;  // new: the first old one of its looks
            uint32_t copies = 0;    // old, the first of its looks: how many there are
            uint32_t seen = 0;      //   and how many in the new frame,
            uint32_t piece = kNone; //   its first piece (blocks())
            uint32_t pieces = 0;    //   and how many of them
            bool flat = false;
            bool many = false;      // new: of a mesh there are many of, or whose numbers are unclear
            bool unclear = false;   // new: the second
        };

        // Triangles of the same looks one after another.
        struct Piece
        {
            uint32_t first = 0;
            uint32_t length = 0;
            uint32_t number = 0; // among those of its looks
            uint32_t of = 0;     // how many there are
            uint32_t next = kNone;
        };

        // Where blocks() is in the old pieces of a look.
        struct Cursor
        {
            uint32_t piece = kNone;
            uint32_t number = 0;
        };

        // Old frame: pieces hang on the first triangle of their looks (head).
        // New frame: the same, counted on the old one's (looks it has not are
        // of no use).
        void pieces(std::vector<Triangle> &triangles, std::vector<Piece> &out)
        {
            const bool old = &triangles == &m_old;
            out.clear();
            m_lastPiece.assign(m_old.size(), kNone);
            for (uint32_t i = 0; i < triangles.size();)
            {
                uint32_t end = i + 1u;
                while (end < triangles.size() && triangles[end].looks == triangles[i].looks)
                    ++end;
                const uint32_t head = old ? headOf(triangles[i].looks) : triangles[i].head;
                if (head != kNone)
                {
                    Piece piece;
                    piece.first = i;
                    piece.length = end - i;
                    const uint32_t before = m_lastPiece[head];
                    piece.number = before == kNone ? 0u : out[before].number + 1u;
                    m_lastPiece[head] = uint32_t(out.size());
                    if (before != kNone)
                        out[before].next = uint32_t(out.size());
                    else if (old)
                        m_old[head].piece = uint32_t(out.size());
                    if (old)
                        m_old[head].pieces = piece.number + 1u;
                    out.push_back(piece);
                }
                i = end;
            }
            for (Piece &piece : out)
                piece.of = out[m_lastPiece[old ? headOf(triangles[piece.first].looks) : triangles[piece.first].head]].number + 1u;
        }

        struct Motion
        {
            float dx = 0.0f, dy = 0.0f, dz = 0.0f;
        };

        struct Point
        {
            uint32_t x = 0, y = 0, z = 0;
            // The two motions most of its triangles agree on.
            Motion motion[2];
            uint32_t votes[2] = {0u, 0u};

            bool known() const { return votes[0] != 0u; }
            const Motion &best() const { return motion[votes[1] > votes[0] ? 1 : 0]; }
            void vote(float dx, float dy, float dz)
            {
                for (uint32_t i = 0; i < 2u; ++i)
                {
                    if (votes[i] == 0u)
                        motion[i] = {dx, dy, dz};
                    if (votes[i] == 0u || (std::fabs(dx - motion[i].dx) <= 1.0f && std::fabs(dy - motion[i].dy) <= 1.0f))
                    {
                        ++votes[i];
                        return;
                    }
                }
            }
        };

        // Whether these motions pull the triangle's corners apart further
        // than something that turns or comes closer would.
        static bool sheet(const Vertex *here, const Motion (&corner)[3])
        {
            float apart = 0.0f, side = 0.0f;
            for (uint32_t v = 0; v < 3u; ++v)
            {
                const uint32_t w = (v + 1u) % 3u;
                apart = std::max(apart, std::max(std::fabs(corner[v].dx - corner[w].dx), std::fabs(corner[v].dy - corner[w].dy)));
                side = std::max(side, std::max(std::fabs(here[v].x - here[w].x), std::fabs(here[v].y - here[w].y)));
            }
            return !(apart <= 5.0f + 0.5f * side);
        }

        // The corner's motion that is nearest to the other two's.
        static Motion middle(const Motion (&corner)[3])
        {
            uint32_t best = 0;
            float least = 0.0f;
            for (uint32_t v = 0; v < 3u; ++v)
            {
                float sum = 0.0f;
                for (uint32_t w = 0; w < 3u; ++w)
                    sum += std::fabs(corner[v].dx - corner[w].dx) + std::fabs(corner[v].dy - corner[w].dy);
                if (v == 0u || sum < least)
                {
                    best = v;
                    least = sum;
                }
            }
            return corner[best];
        }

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

        static void list(const std::vector<Vertex> &vertices, const std::vector<MotionRun> &runs, std::vector<Triangle> &out)
        {
            out.clear();
            for (const MotionRun &run : runs)
            {
                if (run.fixed)
                    continue;
                for (uint32_t i = run.first; i + 3u <= run.first + run.count; i += 3u)
                {
                    Triangle t;
                    t.looks = signature(&vertices[i], run);
                    t.state = run.state;
                    t.vertex = i;
                    t.x = (vertices[i].x + vertices[i + 1u].x + vertices[i + 2u].x) * (1.0f / 3.0f);
                    t.y = (vertices[i].y + vertices[i + 1u].y + vertices[i + 2u].y) * (1.0f / 3.0f);
                    t.flat = run.flat;
                    out.push_back(t);
                }
            }
        }

        // The old frame's triangles by looks; how often each is in both.
        uint32_t headOf(uint64_t looks) const
        {
            size_t at = size_t(looks ^ (looks >> 29));
            while (m_heads[at & (m_heads.size() - 1u)] != kNone && m_old[m_heads[at & (m_heads.size() - 1u)]].looks != looks)
                ++at;
            return m_heads[at & (m_heads.size() - 1u)];
        }

        void index()
        {
            const size_t slots = std::bit_ceil(std::max<size_t>(64u, m_old.size() * 2u));
            m_heads.assign(slots, kNone);
            for (size_t t = m_old.size(); t-- > 0;) // backwards: each list in the frame's order
            {
                size_t at = size_t(m_old[t].looks ^ (m_old[t].looks >> 29));
                while (m_heads[at & (slots - 1u)] != kNone && m_old[m_heads[at & (slots - 1u)]].looks != m_old[t].looks)
                    ++at;
                uint32_t &head = m_heads[at & (slots - 1u)];
                m_old[t].next = head;
                m_old[t].copies = head == kNone ? 1u : m_old[head].copies + 1u;
                head = uint32_t(t);
            }
            for (Triangle &t : m_new)
            {
                t.head = headOf(t.looks);
                if (t.head != kNone)
                    ++m_old[t.head].seen;
            }
        }

        // Pieces of the frame drawn one after another with the same looks: an
        // outline, a tiled floor. The first of its looks in one frame is the
        // first in the other when there are as many; when it is as long too
        // and its triangles keep their shape and move alike, it is the same.
        void blocks()
        {
            pieces(m_old, m_oldPieces);
            pieces(m_new, m_newPieces);
            m_cursors.assign(m_old.size(), Cursor{});
            for (const Piece &piece : m_newPieces)
            {
                const uint32_t head = m_new[piece.first].head;
                if (piece.length < 4u || head == kNone)
                    continue;
                const Triangle &kind = m_old[head];
                const uint32_t other = kind.piece;
                if (other == kNone || kind.pieces != piece.of)
                    continue;
                // The pieces of a look come in order: on from the last one's.
                Cursor &cursor = m_cursors[head];
                if (cursor.piece == kNone)
                    cursor = {other, 0u};
                while (cursor.number < piece.number && m_oldPieces[cursor.piece].next != kNone)
                    cursor = {m_oldPieces[cursor.piece].next, cursor.number + 1u};
                const uint32_t at = cursor.piece;
                if (cursor.number != piece.number || m_oldPieces[at].length != piece.length)
                    continue;
                const uint32_t from = m_oldPieces[at].first;
                uint32_t good = 0;
                float lastX = 0.0f, lastY = 0.0f;
                for (uint32_t n = 0; n < piece.length; ++n)
                {
                    float dx = 0.0f, dy = 0.0f, change = 0.0f, size = 0.0f;
                    centreMotion(from + n, piece.first + n, dx, dy);
                    shape(from + n, piece.first + n, dx, dy, change, size);
                    const float slack = 3.0f + 0.35f * (std::fabs(dx) + std::fabs(dy));
                    if (change <= 1.5f + 0.2f * size && within(from + n, piece.first + n, 2.0f * m_farthest) &&
                        (n == 0u || (std::fabs(dx - lastX) <= slack && std::fabs(dy - lastY) <= slack)))
                        ++good;
                    lastX = dx;
                    lastY = dy;
                }
                if (good * 20u < piece.length * 19u)
                    continue;
                for (uint32_t n = 0; n < piece.length; ++n)
                    if (m_match[piece.first + n] == kNone && !m_used[from + n])
                        take(piece.first + n, from + n);
            }
        }

        // ---- by name ----------------------------------------------------

        // The triangles of one packet of one mesh, drawn one after another.
        struct Part
        {
            uint64_t mesh = 0;      // source and kick
            uint64_t state = 0;
            uint32_t first = 0;     // in m_old or m_new
            uint32_t count = 0;
            uint32_t next = kNone;  // the next one of its mesh
            uint32_t rank = 0;      // how many of its mesh come before it
            uint32_t object = 0;
            bool done = false;
        };

        // All parts of one mesh, in both frames.
        struct Mesh
        {
            uint64_t mesh = 0;
            uint32_t old = kNone;   // the first
            uint32_t olds = 0;
            uint32_t news = 0;
        };

        // Objects smaller than this say too little by themselves.
        static constexpr uint32_t kFewest = 8u;
        // How far from where the picture's motion puts it an object may have
        // come, as a share of `farthest`: further, it is another one.
        static constexpr float kMostAway = 0.4f;

        struct Pairing
        {
            float cost = 0.0f;
            float second = 0.0f;    // the next best one's
            uint32_t now = 0;
            uint32_t old = 0;
        };

        static uint32_t numberOf(const TriangleName *names, const Triangle &t) { return names[t.vertex / 3u].number; }

        static void parts(const std::vector<Triangle> &triangles, const TriangleName *names, std::vector<Part> &out)
        {
            out.clear();
            uint32_t packet = 0;
            for (uint32_t i = 0; i < triangles.size(); ++i)
            {
                const TriangleName &name = names[triangles[i].vertex / 3u];
                if (name.source == 0u)
                    continue;
                const uint64_t mesh = (uint64_t(name.source) << 16) | name.kick;
                if (out.empty() || out.back().mesh != mesh || out.back().state != triangles[i].state ||
                    out.back().first + out.back().count != i || name.packet != packet)
                {
                    Part part;
                    part.mesh = mesh;
                    part.state = triangles[i].state;
                    part.first = i;
                    out.push_back(part);
                }
                ++out.back().count;
                packet = name.packet;
            }
        }

        uint32_t meshAt(uint64_t mesh, bool add)
        {
            size_t at = size_t(mix(0x1B56C4E9D3A5B29Full, mesh));
            for (;; ++at)
            {
                uint32_t &slot = m_meshSlots[at & (m_meshSlots.size() - 1u)];
                if (slot == kNone)
                {
                    if (!add)
                        return kNone;
                    slot = uint32_t(m_meshes.size());
                    m_meshes.push_back({mesh, kNone, 0u, 0u});
                    return slot;
                }
                if (m_meshes[slot].mesh == mesh)
                    return slot;
            }
        }

        // What is drawn together is one thing: parts one after another until
        // a mesh comes again. (Equal enemies: each starts with the same mesh.)
        static uint32_t objects(std::vector<Part> &all)
        {
            uint32_t object = 0;
            size_t start = 0;
            for (size_t p = 0; p < all.size(); ++p)
            {
                bool again = p - start >= 32u;
                for (size_t q = start; q < p && !again; ++q)
                    again = all[q].mesh == all[p].mesh && all[q].state == all[p].state;
                if (again)
                {
                    ++object;
                    start = p;
                }
                all[p].object = object;
            }
            return object + 1u;
        }

        // The meshes both frames have; those that are there once are matched.
        void nameParts(MotionStats &stats)
        {
            parts(m_old, m_namesBefore, m_oldParts);
            parts(m_new, m_namesNow, m_newParts);
            m_meshes.clear();
            m_meshSlots.assign(std::bit_ceil(std::max<size_t>(64u, m_oldParts.size() * 2u)), kNone);
            for (size_t q = m_oldParts.size(); q-- > 0;) // backwards: each list in the frame's order
            {
                Mesh &mesh = m_meshes[meshAt(m_oldParts[q].mesh, true)];
                m_oldParts[q].next = mesh.old;
                mesh.old = uint32_t(q);
                ++mesh.olds;
            }
            m_meshOf.assign(m_newParts.size(), kNone);
            for (size_t p = 0; p < m_newParts.size(); ++p)
            {
                Part &part = m_newParts[p];
                stats.named += part.count;
                m_meshOf[p] = m_oldParts.empty() ? kNone : meshAt(part.mesh, false);
                if (m_meshOf[p] == kNone)
                {
                    stats.newNames += part.count;
                    part.done = true;
                }
                else
                    part.rank = m_meshes[m_meshOf[p]].news++;
            }
            for (const Mesh &mesh : m_meshes)
            {
                uint32_t rank = 0;
                for (uint32_t q = mesh.old; q != kNone; q = m_oldParts[q].next)
                    m_oldParts[q].rank = rank++;
            }
            // From here on a triangle of a mesh that both have looks like no
            // other mesh's.
            for (size_t p = 0; p < m_newParts.size(); ++p)
                if (!m_newParts[p].done)
                    ofMesh(m_new, m_newParts[p]);
            for (Part &old : m_oldParts)
                if (m_meshes[meshAt(old.mesh, false)].news != 0u)
                    ofMesh(m_old, old);
            // There once in each frame: certain.
            for (size_t p = 0; p < m_newParts.size(); ++p)
            {
                if (m_newParts[p].done)
                    continue;
                const Mesh &mesh = m_meshes[m_meshOf[p]];
                // Unless its numbers and its looks say different things: then
                // the picture's motion has to tell (nameObjects).
                const bool once = mesh.olds == 1u && mesh.news == 1u;
                if (once && numbersHold(m_newParts[p], m_oldParts[mesh.old]))
                    join(m_newParts[p], m_oldParts[mesh.old], 0.0f, 0.0f, stats);
                else
                    for (uint32_t i = m_newParts[p].first; i < m_newParts[p].first + m_newParts[p].count; ++i)
                    {
                        m_new[i].many = true;
                        m_new[i].unclear = once;
                    }
            }
        }

        static void ofMesh(std::vector<Triangle> &triangles, const Part &part)
        {
            for (uint32_t i = part.first; i < part.first + part.count; ++i)
                triangles[i].looks = mix(triangles[i].looks, part.mesh);
        }

        // Many of a mesh, once it is known how the picture moves: whole
        // objects first, then what is left of them. Where two fit about as
        // well (tiles of a floor) it is left to the triangles' own steps,
        // which go from what is sure outwards.
        void nameObjects(MotionStats &stats)
        {
            m_work = kMostWork;
            for (size_t p = 0; p < m_newParts.size(); ++p)
            {
                Part &part = m_newParts[p];
                if (part.done)
                    continue;
                const Mesh &mesh = m_meshes[m_meshOf[p]];
                if (mesh.olds != 1u || mesh.news != 1u)
                    continue;
                float x = 0.0f, y = 0.0f, z = 0.0f;
                if (!m_new[part.first].flat)
                    m_field.at(m_now[m_new[part.first + part.count / 2u].vertex], x, y, z);
                join(part, m_oldParts[mesh.old], x, y, stats);
            }
            const uint32_t newObjects = objects(m_newParts), oldObjects = objects(m_oldParts);
            // Each pair that is found leaves fewer to choose from.
            while (pairObjects(newObjects, oldObjects, false, stats))
            {
            }
            pairObjects(newObjects, oldObjects, true, stats);
            for (size_t p = 0; p < m_newParts.size(); ++p)
                m_newParts[p].object = uint32_t(p);
            for (size_t q = 0; q < m_oldParts.size(); ++q)
                m_oldParts[q].object = uint32_t(q);
            while (pairObjects(uint32_t(m_newParts.size()), uint32_t(m_oldParts.size()), false, stats))
            {
            }
            pairObjects(uint32_t(m_newParts.size()), uint32_t(m_oldParts.size()), true, stats);
        }

        // Hundreds of one mesh (grass, tiles): comparing each with each would
        // leave no time for the rest. Their triangles find their own way.
        bool tooMany(size_t p) const
        {
            const Mesh &mesh = m_meshes[m_meshOf[p]];
            return mesh.olds * mesh.news > 4096u;
        }

        // Each new object with the old one it is most like: where it would be
        // if it moved with the picture around it, and of the same shape.
        // True when it found some and may find more. `last`: where two fit
        // about as well the better one is taken, if there is much to go by.
        bool pairObjects(uint32_t newObjects, uint32_t oldObjects, bool last, MotionStats &stats)
        {
            bool found = false, left = false;
            m_pairings.clear();
            m_sum.assign(oldObjects, 0.0f);
            m_count.assign(oldObjects, 0u);
            m_best.assign(m_newParts.size(), 1.0e9f);
            m_around.resize(m_newParts.size());
            m_objectDone.assign(size_t(newObjects) + oldObjects, 0u);
            for (size_t start = 0; start < m_newParts.size();)
            {
                size_t end = start;
                uint32_t open = 0, size = 0;
                for (; end < m_newParts.size() && m_newParts[end].object == m_newParts[start].object; ++end)
                    size += m_newParts[end].done || tooMany(end) ? 0u : m_newParts[end].count;
                if (size < (last ? 3u * kFewest : kFewest))
                {
                    start = end;
                    continue;
                }
                end = start;
                m_touched.clear();
                for (; end < m_newParts.size() && m_newParts[end].object == m_newParts[start].object; ++end)
                {
                    const Part &part = m_newParts[end];
                    if (part.done || tooMany(end))
                        continue;
                    ++open;
                    const Mesh &mesh = m_meshes[m_meshOf[end]];
                    const Vertex &at = m_now[m_new[part.first + part.count / 2u].vertex];
                    float x = 0.0f, y = 0.0f, z = 0.0f;
                    if (!m_new[part.first].flat && m_work > kLookAround)
                    {
                        m_work -= kLookAround;
                        m_field.at(at, x, y, z);
                    }
                    m_around[end] = {x, y};
                    for (uint32_t q = mesh.old; q != kNone && m_work > 16u; q = m_oldParts[q].next)
                    {
                        const Part &old = m_oldParts[q];
                        if (old.done)
                            continue;
                        // Far off, whatever of it is seen: not worth a look.
                        --m_work;
                        float awayX = 0.0f, awayY = 0.0f;
                        centreMotion(old.first + old.count / 2u, part.first + part.count / 2u, awayX, awayY);
                        if (std::fabs(awayX - x) + std::fabs(awayY - y) > 3.0f * m_farthest)
                            continue;
                        const float cost = costOf(part, old, mesh, x, y);
                        m_best[end] = std::min(m_best[end], cost);
                        if (m_count[old.object]++ == 0u)
                            m_touched.push_back(old.object);
                        m_sum[old.object] += std::min(cost, 400.0f);
                    }
                }
                const size_t firstPairing = m_pairings.size();
                float best = 1.0e9f, second = 1.0e9f;
                for (const uint32_t object : m_touched)
                {
                    // A part the other has not counts against it.
                    const float cost = m_sum[object] / float(m_count[object]) +
                                       60.0f * float(open - std::min(open, m_count[object])) / float(open);
                    if (cost < best)
                        second = std::exchange(best, cost);
                    else
                        second = std::min(second, cost);
                    if (cost < kMostAway * m_farthest) // more is another one, and this one new
                        m_pairings.push_back({cost, 0.0f, uint32_t(start), object});
                    m_sum[object] = 0.0f;
                    m_count[object] = 0u;
                }
                for (size_t i = firstPairing; i < m_pairings.size(); ++i)
                    m_pairings[i].second = m_pairings[i].cost == best ? second : best;
                start = end;
            }
            std::sort(m_pairings.begin(), m_pairings.end(), [](const Pairing &a, const Pairing &b) {
                return a.cost != b.cost ? a.cost < b.cost : a.now != b.now ? a.now < b.now : a.old < b.old;
            });
            for (const Pairing &pairing : m_pairings)
            {
                const uint32_t object = m_newParts[pairing.now].object;
                if (m_objectDone[object] || m_objectDone[newObjects + pairing.old])
                    continue;
                if (!last && pairing.cost > 1.5f && pairing.second < 1.6f * pairing.cost)
                {
                    left = true;
                    continue;
                }
                m_objectDone[object] = m_objectDone[newObjects + pairing.old] = 1u;
                for (size_t p = pairing.now; p < m_newParts.size() && m_newParts[p].object == object; ++p)
                {
                    if (m_newParts[p].done || tooMany(p))
                        continue;
                    uint32_t best = kNone;
                    for (uint32_t q = m_meshes[m_meshOf[p]].old; q != kNone; q = m_oldParts[q].next)
                        if (!m_oldParts[q].done && m_oldParts[q].object == pairing.old &&
                            (best == kNone || (m_oldParts[best].state != m_newParts[p].state && m_oldParts[q].state == m_newParts[p].state)))
                            best = q;
                    // Each part must fit by itself too: of two rocks drawn one
                    // after the other, one may have left the screen.
                    if (best != kNone && costOf(m_newParts[p], m_oldParts[best], m_meshes[m_meshOf[p]], m_around[p].first,
                                                m_around[p].second) <= std::min(1.5f * m_best[p] + 6.0f, kMostAway * m_farthest))
                    {
                        join(m_newParts[p], m_oldParts[best], m_around[p].first, m_around[p].second, stats);
                        found = true;
                    }
                }
            }
            return found && left;
        }

        // The old part's triangle with this number, or the next one.
        uint32_t lowerBound(const Part &old, uint32_t number) const
        {
            uint32_t low = old.first, high = old.first + old.count;
            while (low < high)
            {
                const uint32_t middle = (low + high) / 2u;
                if ((numberOf(m_namesBefore, m_old[middle]) & 0x7FFFu) < number)
                    low = middle + 1u;
                else
                    high = middle;
            }
            return low;
        }

        float costOf(const Part &part, const Part &old, const Mesh &mesh, float x, float y)
        {
            float cost = unlike(part, old, x, y);
            if (old.state != part.state)
                cost += 40.0f; // its outline, its shine
            if (mesh.olds == mesh.news && old.rank == part.rank)
                cost *= 0.7f; // drawn in the same order
            return cost;
        }

        // How little the old part looks like this one's past: PS2 pixels away
        // from (x, y) plus the change of shape, over a few of its triangles.
        float unlike(const Part &part, const Part &old, float x, float y)
        {
            float sum = 0.0f;
            uint32_t seen = 0;
            const uint32_t step = std::max(1u, part.count / 6u);
            for (uint32_t n = step / 2u; n < part.count; n += step)
            {
                m_work -= std::min(m_work, 1u);
                const uint32_t i = part.first + n, number = numberOf(m_namesNow, m_new[i]);
                const uint32_t j = lowerBound(old, number & 0x7FFFu);
                if (j >= old.first + old.count || numberOf(m_namesBefore, m_old[j]) != number)
                    continue;
                float dx = 0.0f, dy = 0.0f, change = 0.0f, size = 0.0f;
                centreMotion(j, i, dx, dy);
                shape(j, i, dx, dy, change, size);
                sum += std::fabs(dx - x) + std::fabs(dy - y) + change;
                ++seen;
            }
            if (seen != 0u)
                return sum / float(seen);
            // Other sides of it are seen now.
            float dx = 0.0f, dy = 0.0f;
            centreMotion(old.first + old.count / 2u, part.first + part.count / 2u, dx, dy);
            return 20.0f + std::fabs(dx - x) + std::fabs(dy - y);
        }

        // The old triangle with the same number for each of a part's, into
        // `pair`. VU1's programs keep a mesh's vertices in order, and only
        // skip the drawing of the triangles that face away. Returns how many
        // look the same and how many do not.
        std::pair<uint32_t, uint32_t> byNumber(const Part &part, const Part &old, std::vector<uint32_t> &pair) const
        {
            pair.assign(part.count, kNone);
            uint32_t j = old.first, same = 0, other = 0;
            const uint32_t end = old.first + old.count;
            for (uint32_t n = 0; n < part.count; ++n)
            {
                const uint32_t number = numberOf(m_namesNow, m_new[part.first + n]);
                while (j < end && (numberOf(m_namesBefore, m_old[j]) & 0x7FFFu) < (number & 0x7FFFu))
                    ++j;
                for (uint32_t k = j; k < end && (numberOf(m_namesBefore, m_old[k]) & 0x7FFFu) == (number & 0x7FFFu); ++k)
                    if (numberOf(m_namesBefore, m_old[k]) == number)
                    {
                        pair[n] = k;
                        ++(m_old[k].looks == m_new[part.first + n].looks ? same : other);
                        break;
                    }
            }
            return {same, other};
        }

        bool numbersHold(const Part &part, const Part &old)
        {
            const auto [same, other] = byNumber(part, old, m_pair);
            return other <= same / 4u;
        }

        // How a pairing looks as a motion: the change of shape, steps between
        // one triangle and the next, and how far it is from (x, y).
        float strange(const Part &part, const std::vector<uint32_t> &pair, float x, float y) const
        {
            float sum = 0.0f, lastX = x, lastY = y;
            for (uint32_t n = 0; n < part.count; ++n)
            {
                if (pair[n] == kNone)
                {
                    sum += 8.0f;
                    continue;
                }
                float dx = 0.0f, dy = 0.0f, change = 0.0f, size = 0.0f;
                centreMotion(pair[n], part.first + n, dx, dy);
                shape(pair[n], part.first + n, dx, dy, change, size);
                sum += std::min(100.0f, change + std::fabs(dx - lastX) + std::fabs(dy - lastY) + std::fabs(dx - x) + std::fabs(dy - y));
                lastX = dx;
                lastY = dy;
            }
            return sum;
        }

        // Matches the triangles of a part with those of its past. (x, y): how
        // the picture moves there.
        void join(Part &part, Part &old, float x, float y, MotionStats &stats)
        {
            part.done = old.done = true;
            const uint32_t end = old.first + old.count;
            const auto [same, other] = byNumber(part, old, m_pair);
            // The looks of many are not their numbers'. Either something was
            // put in or left out before them (a clipped triangle) and the
            // numbers are others, or the looks are (a texture that slides over
            // the mesh, a light). Both ways are tried.
            if (other > same / 4u)
            {
                m_pairInOrder.assign(part.count, kNone);
                uint32_t j = old.first;
                for (uint32_t n = 0; n < part.count && j < end; ++n)
                    for (uint32_t k = j; k < end && k < j + 48u; ++k)
                        if (m_old[k].looks == m_new[part.first + n].looks)
                        {
                            m_pairInOrder[n] = k;
                            j = k + 1u;
                            break;
                        }
                if (strange(part, m_pairInOrder, x, y) < strange(part, m_pair, x, y))
                    m_pair.swap(m_pairInOrder);
            }
            for (uint32_t n = 0; n < part.count; ++n)
            {
                const uint32_t i = part.first + n, k = m_pair[n];
                if (k == kNone || m_used[k])
                    continue;
                float dx = 0.0f, dy = 0.0f, change = 0.0f, size = 0.0f;
                centreMotion(k, i, dx, dy);
                shape(k, i, dx, dy, change, size);
                if (!within(k, i, 2.0f * m_farthest) || !(change <= 6.0f + 0.75f * size))
                {
                    ++stats.refused;
                    continue;
                }
                take(i, k);
                ++stats.byName;
            }
            // What is left of the two has no match anywhere else: it faced
            // away in the other frame.
            for (uint32_t i = part.first; i < part.first + part.count; ++i)
                if (m_match[i] == kNone)
                {
                    m_new[i].looks = mix(m_new[i].looks, 0xC2B2AE3D27D4EB4Full + i);
                    m_new[i].head = kNone;
                }
            for (uint32_t k = old.first; k < end; ++k)
                m_used[k] = 1u;
        }

        // The texture coordinates to start from when they are not the ones
        // the triangle had (`old0`: its first vertex then): a texture that
        // slides goes on from there, whole repeats apart; one that jumps (the
        // next picture of a flame) changes at once.
        static void slide(const Vertex &old0, const Vertex &now0, const Vertex &now, Vertex &out)
        {
            constexpr float kMost = 0.08f; // of the texture, in a frame
            if (old0.q == 0.0f || now0.q == 0.0f || now.q == 0.0f)
                return;
            const float s = now0.s / now0.q - old0.s / old0.q, t = now0.t / now0.q - old0.t / old0.q;
            const float wholeS = std::nearbyint(s), wholeT = std::nearbyint(t);
            if (std::fabs(s - wholeS) <= kMost && std::fabs(t - wholeT) <= kMost)
            {
                out.s += wholeS * out.q;
                out.t += wholeT * out.q;
            }
            else
            {
                out.s = now.s / now.q * out.q;
                out.t = now.t / now.q * out.q;
            }
            if (std::fabs(now0.u - old0.u) + std::fabs(now0.v - old0.v) > 8.0f) // texels
            {
                out.u = now.u;
                out.v = now.v;
            }
        }

        void take(size_t i, uint32_t j)
        {
            m_match[i] = j;
            m_used[j] = 1u;
        }

        size_t countMatches() const
        {
            size_t count = 0;
            for (const uint32_t j : m_match)
                count += j != kNone;
            return count;
        }

        void centreMotion(uint32_t j, size_t i, float &dx, float &dy) const
        {
            dx = m_old[j].x - m_new[i].x;
            dy = m_old[j].y - m_new[i].y;
        }

        // Whether every vertex came from within `farthest`.
        bool within(uint32_t j, size_t i, float farthest) const
        {
            const Vertex *a = m_before + m_old[j].vertex, *b = m_now + m_new[i].vertex;
            for (uint32_t v = 0; v < 3u; ++v)
                if (!(std::fabs(a[v].x - b[v].x) <= farthest && std::fabs(a[v].y - b[v].y) <= farthest))
                    return false;
            return true;
        }

        // How much a triangle changed its shape on the way (its corners'
        // motions against its centre's), and how long its sides are.
        void shape(uint32_t j, size_t i, float dx, float dy, float &change, float &size) const
        {
            const Vertex *a = m_before + m_old[j].vertex, *b = m_now + m_new[i].vertex;
            change = 0.0f;
            for (uint32_t v = 0; v < 3u; ++v)
                change += std::fabs(a[v].x - b[v].x - dx) + std::fabs(a[v].y - b[v].y - dy);
            size = std::fabs(b[1].x - b[0].x) + std::fabs(b[1].y - b[0].y) + std::fabs(b[2].x - b[0].x) + std::fabs(b[2].y - b[0].y);
        }

        // The triangle at `i` drawn next to the matched one at `next`: the
        // old one as far along from that one's match, or a little less or
        // more far when some between them turned away or came into view.
        void follow(size_t i, size_t next, bool backwards)
        {
            const int64_t step = backwards ? -1 : 1;
            const int64_t base = int64_t(m_match[next]) + int64_t(i) - int64_t(next);
            float nearX = 0.0f, nearY = 0.0f;
            centreMotion(m_match[next], next, nearX, nearY);
            const float slack = 3.0f + 0.35f * (std::fabs(nearX) + std::fabs(nearY));
            for (int64_t extra = 0; extra <= 6; ++extra)
            {
                const int64_t j = base + extra * step;
                if (j < 0 || j >= int64_t(m_old.size()) || m_used[size_t(j)] || m_old[size_t(j)].looks != m_new[i].looks)
                    continue;
                float dx = 0.0f, dy = 0.0f, change = 0.0f, size = 0.0f;
                centreMotion(uint32_t(j), i, dx, dy);
                shape(uint32_t(j), i, dx, dy, change, size);
                // The skipped ones must be worth it: a tight fit only.
                const float room = extra == 0 ? slack : 0.4f * slack + 1.0f;
                if (std::fabs(dx - nearX) <= room && std::fabs(dy - nearY) <= room && change <= 3.0f + 0.3f * size &&
                    within(uint32_t(j), i, 2.0f * m_farthest))
                {
                    take(i, uint32_t(j));
                    return;
                }
            }
        }

        void along(bool backwards)
        {
            const size_t count = m_new.size();
            size_t last = count; // the nearest matched one behind
            for (size_t n = 0; n < count; ++n)
            {
                const size_t i = backwards ? count - 1u - n : n;
                if (m_match[i] == kNone && last != count && (i > last ? i - last : last - i) <= 4u)
                    follow(i, last, backwards);
                if (m_match[i] != kNone)
                    last = i;
            }
        }

        void learn(size_t i)
        {
            const Vertex *a = m_before + m_old[m_match[i]].vertex, *b = m_now + m_new[i].vertex;
            for (uint32_t v = 0; v < 3u; ++v)
                m_field.add(b[v], a[v].x - b[v].x, a[v].y - b[v].y, b[v].depth > 0.0f ? a[v].depth / b[v].depth : 1.0f);
        }

        // The motion of the matched triangle drawn just before or after the
        // one at `i`, when it is beside it too: the same thing, that may go
        // its own way through the picture (an enemy's arm).
        bool beside(size_t i, float &dx, float &dy) const
        {
            const Vertex &here = m_now[m_new[i].vertex];
            for (size_t step = 1; step <= 6u; ++step)
                for (const size_t k : {i - step, i + step})
                {
                    if (k >= m_new.size() || m_match[k] == kNone || m_new[k].flat != m_new[i].flat)
                        continue;
                    const Vertex &there = m_now[m_new[k].vertex];
                    if (std::fabs(there.x - here.x) + std::fabs(there.y - here.y) > 60.0f ||
                        std::fabs(there.depth - here.depth) > 0.15f * std::max(there.depth, here.depth))
                        continue;
                    centreMotion(m_match[k], k, dx, dy);
                    return true;
                }
            return false;
        }

        // The old triangle of the same looks that fits the motion around
        // here. `sure`: how many are matched for certain.
        uint32_t choose(size_t i, size_t sure, uint32_t round)
        {
            if (m_work < 2u * kLookAround)
                return kNone;
            m_work -= kLookAround;
            const Vertex *b = m_now + m_new[i].vertex;
            float aroundX = 0.0f, aroundY = 0.0f, aroundZ = 0.0f;
            // With nothing known around it, where it was says little: its
            // shape decides.
            const bool guided = m_new[i].flat || beside(i, aroundX, aroundY) ||
                                (sure != 0u && m_field.at(b[0], aroundX, aroundY, aroundZ));
            const float distance = guided ? 1.0f : 0.15f;
            uint32_t best = kNone;
            float bestCost = 0.0f, secondCost = 1.0e9f;
            uint32_t looked = 0;
            const auto look = [&](uint32_t j) {
                // Most are far off: their centres are enough to tell.
                float dx = 0.0f, dy = 0.0f, change = 0.0f, size = 0.0f;
                centreMotion(j, i, dx, dy);
                const float away = std::fabs(dx - aroundX) + std::fabs(dy - aroundY);
                if (!(distance * away < secondCost) || (guided && away > m_farthest * 0.5f) || m_used[j] ||
                    !within(j, i, m_farthest + std::fabs(aroundX) + std::fabs(aroundY)))
                    return;
                // A thing may go its own way, but not become another shape.
                shape(j, i, dx, dy, change, size);
                if (change > 4.0f + 0.5f * size)
                    return;
                const float cost = distance * away + change;
                if (best == kNone || cost < bestCost)
                {
                    secondCost = best == kNone ? secondCost : bestCost;
                    best = j;
                    bestCost = cost;
                }
                else
                    secondCost = std::min(secondCost, cost);
            };
            for (uint32_t j = m_new[i].head; j != kNone && looked < kMostLooked && m_work != 0u; j = m_old[j].next, ++looked, --m_work)
                look(j);
            // With more copies than were looked at: those drawn about as far
            // into the frame.
            if (looked == kMostLooked && m_work > 128u)
            {
                const int64_t about = int64_t(double(i) * double(m_old.size()) / double(m_new.size()));
                const int64_t end = std::min<int64_t>(int64_t(m_old.size()), about + 64);
                for (int64_t j = std::max<int64_t>(0, about - 64); j < end; ++j)
                    if (m_old[size_t(j)].looks == m_new[i].looks && uint32_t(j) != best)
                        look(uint32_t(j));
                m_work -= 128u;
            }
            if (best == kNone)
                return kNone;
            // Two that fit alike: a wrong one tears the picture, none does not.
            static constexpr float kMost[kRounds] = {3.0f, 10.0f, 1.0e9f}, kApart[kRounds] = {2.0f, 1.7f, 1.35f};
            if (bestCost > kMost[round] || (secondCost < bestCost * kApart[round] && bestCost > 1.0f))
                return kNone;
            return best;
        }

        // ---- one motion per point --------------------------------------

        // The point of every vertex of the new frame's triangles, in
        // m_pointOf (three for each of m_new).
        void findPoints()
        {
            const size_t slots = std::bit_ceil(std::max<size_t>(64u, m_new.size() * 6u));
            m_pointSlots.assign(slots, kNone);
            m_points.clear();
            m_pointOf.resize(m_new.size() * 3u);
            for (size_t i = 0; i < m_new.size(); ++i)
                for (uint32_t v = 0; v < 3u; ++v)
                {
                    const Vertex &here = m_now[m_new[i].vertex + v];
                    const uint32_t x = std::bit_cast<uint32_t>(here.x), y = std::bit_cast<uint32_t>(here.y),
                                   z = std::bit_cast<uint32_t>(here.depth);
                    size_t at = size_t(mix(mix(0x2545F4914F6CDD1Dull, (uint64_t(x) << 32) | y), z));
                    for (;; ++at)
                    {
                        uint32_t &slot = m_pointSlots[at & (slots - 1u)];
                        if (slot == kNone)
                        {
                            slot = uint32_t(m_points.size());
                            m_points.emplace_back();
                            m_points.back().x = x;
                            m_points.back().y = y;
                            m_points.back().z = z;
                        }
                        const Point &p = m_points[slot];
                        if (p.x != x || p.y != y || p.z != z)
                            continue;
                        m_pointOf[i * 3u + v] = slot;
                        break;
                    }
                }
        }

        const Vertex *m_before = nullptr;
        const Vertex *m_now = nullptr;
        float m_farthest = 0.0f;
        const TriangleName *m_namesBefore = nullptr;
        const TriangleName *m_namesNow = nullptr;
        std::vector<Part> m_oldParts;
        std::vector<Part> m_newParts;
        std::vector<Mesh> m_meshes;
        std::vector<uint32_t> m_meshSlots;
        std::vector<uint32_t> m_meshOf;      // per new part: in m_meshes
        std::vector<Pairing> m_pairings;
        std::vector<float> m_sum;            // pairObjects, per old object
        std::vector<uint32_t> m_count;
        std::vector<uint32_t> m_touched;
        std::vector<float> m_best;           //   per new part: the least any old one costs
        std::vector<std::pair<float, float>> m_around; // and how the picture moves there
        std::vector<uint8_t> m_objectDone;   // the new ones, then the old ones
        std::vector<uint32_t> m_pair;        // join
        std::vector<uint32_t> m_pairInOrder;
        std::vector<uint32_t> m_guess;       // find
        uint32_t m_work = 0; // left of kMostWork in this round
        std::vector<Piece> m_oldPieces;
        std::vector<Piece> m_newPieces;
        std::vector<uint32_t> m_lastPiece;
        std::vector<Cursor> m_cursors;
        std::vector<Triangle> m_old;
        std::vector<Triangle> m_new;
        std::vector<uint32_t> m_heads; // first old triangle by looks
        std::vector<uint8_t> m_used;   // per old triangle
        std::vector<uint32_t> m_match; // per new triangle: in m_old
        std::vector<uint32_t> m_fresh; // matched in this round
        MotionField m_field;
        std::vector<Point> m_points;
        std::vector<uint32_t> m_pointSlots;
        std::vector<uint32_t> m_pointOf;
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
