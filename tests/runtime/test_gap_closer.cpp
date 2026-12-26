// test_gap_closer.cpp: closing the gaps between polygons above 1x
// (src/gs/native/gap_closer.h, findings/65 s.6-11, 80).
//
// Where the expected values come from: the version the maintainer looked at
// on Windows (findings/65 s.11), kept here as FirstGapCloser. The one in use
// does the same arithmetic four at a time with other tables, so every
// position must have the same bits.

#include "../../src/gs/native/gap_closer.h"
#include "../../src/gs/native/native_frame.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using ben10::native::GapCloser;
    using ben10::native::Vertex;

    class FirstGapCloser
    {
    public:
        // `v`: a triangle list in PS2 pixels; `sx`, `sy`: target pixels
        // per PS2 pixel; `amount`: target pixels.
        template <typename V>
        void apply(V *v, uint32_t count, float sx, float sy, float amount)
        {
            count -= count % 3u;
            if (count == 0u)
                return;
            // 1. One id per distinct position (exact float bits).
            m_vertexIds.begin(count);
            m_ids.resize(count);
            m_px.clear();
            m_py.clear();
            for (uint32_t i = 0; i < count; ++i)
            {
                uint32_t bx, by;
                std::memcpy(&bx, &v[i].x, 4);
                std::memcpy(&by, &v[i].y, 4);
                const uint64_t key = (uint64_t(bx) << 32) | by;
                bool added = false;
                const uint32_t id = m_vertexIds.find(key, uint32_t(m_px.size()), added);
                if (added)
                {
                    m_px.push_back(v[i].x * sx);
                    m_py.push_back(v[i].y * sy);
                }
                m_ids[i] = id;
            }
            // 2. How many triangles use each edge (degenerate ones none).
            m_edges.begin(count);
            m_live.assign(count / 3u, 0u);
            for (uint32_t t = 0; t < count / 3u; ++t)
            {
                const uint32_t a = m_ids[t * 3u], b = m_ids[t * 3u + 1u], c = m_ids[t * 3u + 2u];
                const float area2 = (m_px[b] - m_px[a]) * (m_py[c] - m_py[a]) - (m_px[c] - m_px[a]) * (m_py[b] - m_py[a]);
                if (a == b || b == c || a == c || !(std::fabs(area2) > 1e-4f))
                    continue;
                m_live[t] = area2 > 0.0f ? 1u : 2u;
                bool added = false;
                ++m_edges.find(edgeKey(a, b), 0u, added);
                ++m_edges.find(edgeKey(b, c), 0u, added);
                ++m_edges.find(edgeKey(c, a), 0u, added);
            }
            // 3. The outward normals of the outline edges, per vertex.
            const size_t n = m_px.size();
            m_normals.assign(n * 4u, 0.0f); // first and second normal
            m_normalCount.assign(n, 0u);
            m_sumX.assign(n, 0.0f);
            m_sumY.assign(n, 0.0f);
            for (uint32_t t = 0; t < count / 3u; ++t)
            {
                if (!m_live[t])
                    continue;
                // With a positive signed area the inside lies to the left
                // of each edge (-ey, ex), the outside at (ey, -ex).
                const float orient = m_live[t] == 1u ? 1.0f : -1.0f;
                for (uint32_t e = 0; e < 3u; ++e)
                {
                    const uint32_t i = m_ids[t * 3u + e], j = m_ids[t * 3u + (e + 1u) % 3u];
                    if (m_edges.get(edgeKey(i, j)) != 1u)
                        continue; // shared inside the mesh
                    const float ex = m_px[j] - m_px[i], ey = m_py[j] - m_py[i];
                    const float len = std::sqrt(ex * ex + ey * ey);
                    if (!(len > 1e-6f))
                        continue;
                    const float nx = orient * ey / len, ny = orient * -ex / len;
                    addNormal(i, nx, ny);
                    addNormal(j, nx, ny);
                }
            }
            // 4. Each outline vertex's move.
            m_dx.assign(n, 0.0f);
            m_dy.assign(n, 0.0f);
            const float limit = 3.0f * amount;
            for (size_t k = 0; k < n; ++k)
            {
                float dx = 0.0f, dy = 0.0f;
                if (m_normalCount[k] == 2u)
                {
                    // Both edges moved out by `amount`: n1.d = n2.d = amount.
                    const float n1x = m_normals[k * 4u], n1y = m_normals[k * 4u + 1u];
                    const float n2x = m_normals[k * 4u + 2u], n2y = m_normals[k * 4u + 3u];
                    const float det = n1x * n2y - n1y * n2x;
                    if (std::fabs(det) > 0.05f)
                    {
                        dx = amount * (n2y - n1y) / det;
                        dy = amount * (n1x - n2x) / det;
                    }
                    else
                        direction(m_sumX[k], m_sumY[k], amount, dx, dy); // nearly straight
                }
                else if (m_normalCount[k] != 0u)
                    direction(m_sumX[k], m_sumY[k], amount, dx, dy); // an odd vertex
                const float len = std::sqrt(dx * dx + dy * dy);
                if (len > limit)
                {
                    dx *= limit / len;
                    dy *= limit / len;
                }
                m_dx[k] = dx;
                m_dy[k] = dy;
            }
            // 5. The new positions.
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t k = m_ids[i];
                if (m_dx[k] != 0.0f || m_dy[k] != 0.0f)
                {
                    v[i].x = (m_px[k] + m_dx[k]) / sx;
                    v[i].y = (m_py[k] + m_dy[k]) / sy;
                }
            }
        }

    private:
        static uint64_t edgeKey(uint32_t a, uint32_t b)
        {
            return a < b ? (uint64_t(a) << 32) | b : (uint64_t(b) << 32) | a;
        }
        void addNormal(uint32_t k, float nx, float ny)
        {
            if (m_normalCount[k] < 2u)
            {
                m_normals[k * 4u + m_normalCount[k] * 2u] = nx;
                m_normals[k * 4u + m_normalCount[k] * 2u + 1u] = ny;
            }
            ++m_normalCount[k];
            m_sumX[k] += nx;
            m_sumY[k] += ny;
        }
        static void direction(float x, float y, float amount, float &dx, float &dy)
        {
            const float len = std::sqrt(x * x + y * y);
            if (len > 1e-3f)
            {
                dx = amount * x / len;
                dy = amount * y / len;
            }
        }

        // Open-addressing tables reused from draw to draw. A slot is in
        // use when its stamp equals the current generation, so starting
        // a draw costs nothing however large an earlier draw was (the
        // first version used std::unordered_map, whose clear() walks
        // every bucket: with thousands of draws a frame it brought the
        // game to 10 frames/s, findings/65 s.8).
        struct FlatTable
        {
            std::vector<uint64_t> keys;
            std::vector<uint32_t> values;
            std::vector<uint32_t> stamps;
            uint32_t mask = 0;
            uint32_t generation = 0;

            void begin(size_t entries)
            {
                size_t capacity = 64;
                while (capacity < entries * 2u)
                    capacity <<= 1u;
                if (capacity > keys.size())
                {
                    keys.assign(capacity, 0u);
                    values.assign(capacity, 0u);
                    stamps.assign(capacity, 0u);
                    generation = 0;
                }
                mask = static_cast<uint32_t>(capacity - 1u);
                if (++generation == 0u)
                {
                    std::fill(stamps.begin(), stamps.end(), 0u);
                    generation = 1;
                }
            }
            // The value for `key`; a new key starts at `initial`.
            // `added` says whether it was new.
            uint32_t &find(uint64_t key, uint32_t initial, bool &added)
            {
                uint64_t h = key * 0x9E3779B97F4A7C15ull;
                uint32_t slot = static_cast<uint32_t>(h >> 32) & mask;
                while (stamps[slot] == generation)
                {
                    if (keys[slot] == key)
                    {
                        added = false;
                        return values[slot];
                    }
                    slot = (slot + 1u) & mask;
                }
                stamps[slot] = generation;
                keys[slot] = key;
                values[slot] = initial;
                added = true;
                return values[slot];
            }
            uint32_t get(uint64_t key) const
            {
                uint64_t h = key * 0x9E3779B97F4A7C15ull;
                uint32_t slot = static_cast<uint32_t>(h >> 32) & mask;
                while (stamps[slot] == generation)
                {
                    if (keys[slot] == key)
                        return values[slot];
                    slot = (slot + 1u) & mask;
                }
                return 0u;
            }
        };
        FlatTable m_vertexIds;
        FlatTable m_edges;
        std::vector<uint32_t> m_ids;
        std::vector<uint8_t> m_live; // 0 degenerate, 1 positive area, 2 negative
        std::vector<float> m_px, m_py, m_normals, m_sumX, m_sumY, m_dx, m_dy;
        std::vector<uint32_t> m_normalCount;
    };

    class Meshes
    {
    public:
        explicit Meshes(uint64_t seed) : m_random(seed) {}

        uint32_t below(uint32_t n) { return static_cast<uint32_t>(m_random() % n); }
        // A position with the GS's 1/16 pixel precision.
        Vertex at(float x, float y)
        {
            Vertex v;
            v.x = std::floor(x * 16.0f) / 16.0f;
            v.y = std::floor(y * 16.0f) / 16.0f;
            v.depth = static_cast<float>(below(1u << 24)) / 4294967296.0f;
            v.rgba = static_cast<uint32_t>(m_random());
            v.s = std::bit_cast<float>(static_cast<uint32_t>(m_random())); // any bits: they must come through
            v.t = std::bit_cast<float>(static_cast<uint32_t>(m_random()));
            v.q = std::bit_cast<float>(static_cast<uint32_t>(m_random()));
            v.u = static_cast<float>(below(4096)) / 16.0f;
            v.v = static_cast<float>(below(4096)) / 16.0f;
            return v;
        }
        float real(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(below(1000003u)) / 1000003.0f; }

        void triangle(const Vertex &a, const Vertex &b, const Vertex &c) { list.insert(list.end(), {a, b, c}); }
        void strip(const std::vector<Vertex> &v)
        {
            for (size_t i = 2; i < v.size(); ++i)
                triangle(v[i - 2], v[i - 1], v[i]);
        }
        void fan(const std::vector<Vertex> &v)
        {
            for (size_t i = 2; i < v.size(); ++i)
                triangle(v[0], v[i - 1], v[i]);
        }
        // Rows of strips that share their vertices, as a model has.
        void grid(uint32_t columns, uint32_t rows, float x, float y, float size)
        {
            std::vector<Vertex> points;
            for (uint32_t r = 0; r <= rows; ++r)
                for (uint32_t c = 0; c <= columns; ++c)
                    points.push_back(at(x + size * (float(c) + real(-0.3f, 0.3f)), y + size * (float(r) + real(-0.3f, 0.3f))));
            for (uint32_t r = 0; r < rows; ++r)
            {
                std::vector<Vertex> row;
                for (uint32_t c = 0; c <= columns; ++c)
                {
                    row.push_back(points[r * (columns + 1u) + c]);
                    row.push_back(points[(r + 1u) * (columns + 1u) + c]);
                }
                strip(row);
            }
        }

        std::vector<Vertex> list;

    private:
        std::mt19937_64 m_random;
    };

    // Both versions on one draw. A NaN may differ from another in the bits
    // nothing reads.
    void compare(FirstGapCloser &first, GapCloser &closer, const std::vector<Vertex> &draw, float sx, float sy, float amount,
                 const char *what)
    {
        std::vector<Vertex> expected = draw;
        first.apply(expected.data(), static_cast<uint32_t>(expected.size()), sx, sy, amount);
        std::vector<Vertex> got(draw.size() + 1u);
        const Vertex untouched = got.back();
        closer.find(draw.data(), static_cast<uint32_t>(draw.size()), sx, sy, amount);
        closer.write(got.data(), draw.data(), static_cast<uint32_t>(draw.size()));
        for (size_t i = 0; i < draw.size(); ++i)
        {
            if (std::isnan(expected[i].x) && std::isnan(got[i].x))
                got[i].x = expected[i].x;
            if (std::isnan(expected[i].y) && std::isnan(got[i].y))
                got[i].y = expected[i].y;
            ASSERT_EQ(std::memcmp(&expected[i], &got[i], sizeof(Vertex)), 0)
                << what << ", vertex " << i << " of " << draw.size() << ": " << expected[i].x << "," << expected[i].y
                << " and " << got[i].x << "," << got[i].y;
        }
        ASSERT_EQ(std::memcmp(&got.back(), &untouched, sizeof(Vertex)), 0) << what << ": written past the end";
    }

    TEST(GapCloser, SameBitsAsTheFirstVersion)
    {
        FirstGapCloser first;
        GapCloser closer; // the same two from draw to draw, as in the renderer
        const float kScales[][2] = {{3.0f, 2.41f}, {2.25f, 2.41f}, {3.0f, 3.0f}, {6.0f, 6.0f}, {1.5f, 1.0f}, {4.5f, 4.5f}};
        const float kAmounts[] = {1.0f, 0.6f, 0.1f, 3.0f};
        for (uint64_t seed = 0; seed < 3000; ++seed)
        {
            Meshes m(seed);
            const uint32_t parts = 1u + m.below(4);
            for (uint32_t p = 0; p < parts; ++p)
            {
                const float x = m.real(-100.0f, 700.0f), y = m.real(-100.0f, 500.0f);
                // From less than a pixel to the whole picture.
                const float size = std::exp(m.real(-3.0f, 5.0f));
                switch (m.below(6))
                {
                case 0:
                    m.grid(1u + m.below(20), 1u + m.below(8), x, y, size);
                    break;
                case 1: // a fan: its middle has more edges than fit beside it
                {
                    std::vector<Vertex> v{m.at(x, y)};
                    const uint32_t corners = 3u + m.below(24);
                    for (uint32_t i = 0; i < corners; ++i)
                        v.push_back(m.at(x + size * std::cos(float(i) * 0.5f), y + size * std::sin(float(i) * 0.5f)));
                    m.fan(v);
                    break;
                }
                case 2: // a few points, any triangles between them: edges used many times, no area, both windings
                {
                    std::vector<Vertex> v;
                    for (uint32_t i = 0; i < 7u; ++i)
                        v.push_back(m.at(x + m.real(-size, size), y + m.real(-size, size)));
                    for (uint32_t i = 0; i < 20u; ++i)
                        m.triangle(v[m.below(7)], v[m.below(7)], v[m.below(7)]);
                    break;
                }
                case 3: // a strip over itself
                {
                    std::vector<Vertex> v;
                    for (uint32_t i = 0; i < 3u + m.below(30); ++i)
                        v.push_back(m.at(x + m.real(-size, size), y + m.real(-size, size)));
                    m.strip(v);
                    if (m.below(2))
                        m.strip(v);
                    break;
                }
                case 4: // straight: corners on one line, triangles without area between others
                {
                    std::vector<Vertex> v;
                    for (uint32_t i = 0; i < 12u; ++i)
                        v.push_back(m.at(x + float(i) * size, (i & 1u) && m.below(4) ? y + size : y));
                    m.strip(v);
                    break;
                }
                default:
                    m.triangle(m.at(x, y), m.at(x + size, y), m.at(x, y + size));
                }
            }
            if (m.below(8) == 0u)
                m.list.resize(m.list.size() - 1u - m.below(2)); // not a whole triangle at the end
            const auto &scale = kScales[m.below(6)];
            compare(first, closer, m.list, scale[0], scale[1], kAmounts[m.below(4)], ("seed " + std::to_string(seed)).c_str());
            if (HasFatalFailure())
                return;
        }
    }

    TEST(GapCloser, PositionsTheGsCannotSend)
    {
        // Zeros of both signs, denormals, infinities, NaN and huge values:
        // nothing may crash, and what the first version gave stays.
        const float inf = std::numeric_limits<float>::infinity();
        const float kOdd[] = {0.0f, -0.0f, 1e-45f, -1e-39f, 1e-6f, 1.0f, 2.0f, 4096.0f, 1e20f, -3e38f, inf, -inf,
                              std::numeric_limits<float>::quiet_NaN()};
        FirstGapCloser first;
        GapCloser closer;
        for (uint64_t seed = 0; seed < 4000; ++seed)
        {
            Meshes m(seed);
            // Mostly odd values in some draws, a few in others.
            const uint32_t odd = m.below(100);
            std::vector<Vertex> v;
            for (uint32_t i = 0; i < 9u; ++i)
            {
                Vertex point = m.at(m.real(0, 20), m.real(0, 20));
                if (m.below(100) < odd)
                    point.x = kOdd[m.below(13)];
                if (m.below(100) < odd)
                    point.y = kOdd[m.below(13)];
                v.push_back(point);
            }
            m.strip(v);
            m.fan(v);
            compare(first, closer, m.list, 3.0f, 2.41f, 1.0f, ("seed " + std::to_string(seed)).c_str());
            if (HasFatalFailure())
                return;
        }
    }

    TEST(GapCloser, LargeAndSmallDrawsInTurn)
    {
        // The tables grow and are used again with fewer slots.
        FirstGapCloser first;
        GapCloser closer;
        for (const uint32_t columns : {2u, 200u, 1u, 40u, 400u, 3u})
        {
            Meshes m(columns);
            m.grid(columns, columns / 2u + 1u, 0.0f, 0.0f, 2.0f);
            compare(first, closer, m.list, 3.0f, 2.41f, 1.0f, "grid");
            if (HasFatalFailure())
                return;
        }
        compare(first, closer, {}, 3.0f, 3.0f, 1.0f, "empty");
    }

    TEST(GapCloser, TheGapBetweenTwoQuadsCloses)
    {
        // findings/65 s.7: two quads 0.05 pixels apart at 3x. Their outlines
        // move out by a target pixel each, and the diagonals stay shared.
        Meshes m(1);
        const auto exact = [&](float x, float y) {
            Vertex v = m.at(0, 0);
            v.x = x;
            v.y = y;
            return v;
        };
        m.strip({exact(10, 10), exact(10, 20), exact(20, 10), exact(20, 20)});
        m.strip({exact(20.05f, 10), exact(20.05f, 20), exact(30, 10), exact(30, 20)});
        GapCloser closer;
        std::vector<Vertex> out(m.list.size());
        closer.find(m.list.data(), 12u, 3.0f, 3.0f, 1.0f);
        closer.write(out.data(), m.list.data(), 12u);
        EXPECT_NEAR(out[0].x, 10.0f - 1.0f / 3.0f, 1e-4f);
        EXPECT_NEAR(out[2].x, 20.0f + 1.0f / 3.0f, 1e-4f);
        EXPECT_NEAR(out[6].x, 20.05f - 1.0f / 3.0f, 1e-4f);
        EXPECT_NEAR(out[0].y, 10.0f - 1.0f / 3.0f, 1e-4f);
        EXPECT_NEAR(out[1].y, 20.0f + 1.0f / 3.0f, 1e-4f);
        for (const auto &[a, b] : {std::pair{1, 3}, std::pair{2, 4}, std::pair{7, 9}, std::pair{8, 10}})
        {
            EXPECT_EQ(out[a].x, out[b].x);
            EXPECT_EQ(out[a].y, out[b].y);
        }
    }
}
