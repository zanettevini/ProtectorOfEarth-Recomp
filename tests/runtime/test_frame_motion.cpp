// test_frame_motion.cpp: finding where each vertex came from, and the times of pictures (Smooth Motion, findings/82).

#include "../../src/gs/native/frame_motion.h"
#include "../../src/gs/native/smooth_clock.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using ben10::native::between;
using ben10::native::MotionMatcher;
using ben10::native::MotionRun;
using ben10::native::MotionStats;
using ben10::native::SmoothClock;
using ben10::native::TriangleName;
using ben10::native::Vertex;

namespace
{
    constexpr float kDepth = 1.0f / 4294967296.0f;

    struct Scene
    {
        std::vector<Vertex> vertices;
        std::vector<MotionRun> runs;
        std::vector<TriangleName> names; // when the test has any: one for each triangle

        void run(uint64_t state, bool textured = true, bool fixed = false)
        {
            runs.push_back({uint32_t(vertices.size()), 0u, state, textured, fixed});
        }

        void triangle(const Vertex &a, const Vertex &b, const Vertex &c)
        {
            vertices.insert(vertices.end(), {a, b, c});
            runs.back().count += 3u;
        }
    };

    // A point of a model as the PS2 sends it: S, T and Q divided by the
    // distance, the place in sixteenths of a pixel.
    Vertex project(float x, float y, float distance, float s, float t, uint32_t rgba = 0x80808080u)
    {
        Vertex v;
        v.x = std::round(x * 16.0f) / 16.0f;
        v.y = std::round(y * 16.0f) / 16.0f;
        v.q = 1.0f / distance;
        v.s = s * v.q;
        v.t = t * v.q;
        v.depth = std::round(1.0e6f / distance) * kDepth;
        v.rgba = rgba;
        return v;
    }

    // A sheet of `cells` x `cells` squares, its left upper corner at (x, y).
    // `hidden`: the triangles left out (as the VU1 programs leave out those
    // that face away), by their number.
    void sheet(Scene &scene, float x, float y, float size, uint32_t cells, float distance, uint32_t hidden = ~0u,
               float slope = 0.0f)
    {
        const auto at = [&](uint32_t i, uint32_t j) {
            return project(x + size * float(i) / float(cells), y + size * float(j) / float(cells) + slope * float(i), distance,
                           float(i) * 0.125f, float(j) * 0.125f);
        };
        uint32_t number = 0;
        for (uint32_t j = 0; j < cells; ++j)
            for (uint32_t i = 0; i < cells; ++i)
            {
                if (number++ != hidden)
                    scene.triangle(at(i, j), at(i + 1, j), at(i, j + 1));
                if (number++ != hidden)
                    scene.triangle(at(i + 1, j), at(i + 1, j + 1), at(i, j + 1));
            }
    }

    MotionStats match(const Scene &before, const Scene &now, std::vector<Vertex> &from, float farthest = 128.0f)
    {
        MotionMatcher matcher;
        return matcher.find(before.vertices, before.runs, now.vertices, now.runs, farthest, from);
    }

    // Every vertex of [first, first + count) came from (dx, dy) away.
    void expectMoved(const Scene &now, const std::vector<Vertex> &from, size_t first, size_t count, float dx, float dy)
    {
        ASSERT_LE(first + count, from.size());
        for (size_t i = first; i < first + count; ++i)
        {
            ASSERT_NEAR(from[i].x - now.vertices[i].x, dx, 0.13f) << "vertex " << i;
            ASSERT_NEAR(from[i].y - now.vertices[i].y, dy, 0.13f) << "vertex " << i;
        }
    }
}

TEST(FrameMotion, AMeshThatMoved)
{
    Scene before, now;
    before.run(1);
    sheet(before, 100, 100, 80, 8, 50);
    now.run(1);
    sheet(now, 107, 96, 80, 8, 48); // and came a little closer
    std::vector<Vertex> from;
    const MotionStats stats = match(before, now, from);
    EXPECT_FALSE(stats.cut);
    EXPECT_EQ(stats.matched, stats.triangles);
    expectMoved(now, from, 0, from.size(), -7, 4);
    EXPECT_FLOAT_EQ(from[0].q, 1.0f / 50.0f);
    EXPECT_FLOAT_EQ(from[0].depth, before.vertices[0].depth);
}

TEST(FrameMotion, ATriangleThatFacesTheCameraOnlyNowFollowsItsNeighbours)
{
    Scene before, now;
    before.run(1);
    sheet(before, 100, 100, 80, 8, 50, 37);
    now.run(1);
    sheet(now, 110, 100, 80, 8, 50, 90);
    std::vector<Vertex> from;
    const MotionStats stats = match(before, now, from);
    EXPECT_EQ(stats.matched, stats.triangles - 1u);
    EXPECT_EQ(stats.followed, 1u);
    expectMoved(now, from, 0, from.size(), -10, 0);
}

TEST(FrameMotion, TwoOfTheSameModelEachFollowTheirOwn)
{
    // Drawn in the other order the second time, and passing each other.
    Scene before, now;
    before.run(1);
    sheet(before, 100, 100, 40, 4, 50);
    sheet(before, 300, 100, 40, 4, 50);
    now.run(1);
    sheet(now, 295, 100, 40, 4, 50);
    sheet(now, 106, 100, 40, 4, 50);
    std::vector<Vertex> from;
    const MotionStats stats = match(before, now, from);
    EXPECT_EQ(stats.matched, stats.triangles);
    const size_t half = from.size() / 2u;
    expectMoved(now, from, 0, half, 5, 0);
    expectMoved(now, from, half, half, -6, 0);
}

TEST(FrameMotion, ParticlesWhenTheFirstOnesEnd)
{
    // All look the same; the list is moved up by three.
    std::mt19937 random(7);
    std::vector<std::pair<float, float>> places;
    for (int i = 0; i < 40; ++i)
        places.emplace_back(float(random() % 600u), float(random() % 400u));
    Scene before, now;
    before.run(1);
    now.run(1);
    for (size_t i = 0; i < places.size(); ++i)
    {
        sheet(before, places[i].first, places[i].second, 6, 1, 20);
        if (i >= 3)
            sheet(now, places[i].first + 2.0f, places[i].second - 3.0f, 6, 1, 20);
    }
    std::vector<Vertex> from;
    const MotionStats stats = match(before, now, from);
    EXPECT_EQ(stats.matched, stats.triangles);
    uint32_t right = 0;
    for (size_t i = 0; i < from.size(); ++i)
        right += std::fabs(from[i].x - now.vertices[i].x + 2.0f) < 0.2f && std::fabs(from[i].y - now.vertices[i].y - 3.0f) < 0.2f;
    EXPECT_GE(right * 100u, from.size() * 95u); // two may be too close to tell apart
}

TEST(FrameMotion, ASurfaceDrawnTwiceMovesAsOne)
{
    Scene before, now;
    for (Scene *scene : {&before, &now})
    {
        const float x = scene == &before ? 100.0f : 109.0f;
        scene->run(1);
        sheet(*scene, x, 50, 64, 8, 30);
        scene->run(2);
        sheet(*scene, x, 50, 64, 8, 30, scene == &before ? 11u : ~0u);
    }
    std::vector<Vertex> from;
    match(before, now, from);
    const size_t half = from.size() / 2u;
    for (size_t i = 0; i < half; ++i)
    {
        EXPECT_EQ(from[i].x, from[half + i].x);
        EXPECT_EQ(from[i].y, from[half + i].y);
        EXPECT_EQ(from[i].depth, from[half + i].depth);
    }
}

TEST(FrameMotion, NeighboursStayJoined)
{
    // Whatever was found for each triangle, a place that two of them share
    // has one motion.
    std::mt19937 random(3);
    Scene before, now;
    before.run(1);
    now.run(1);
    for (int i = 0; i < 12; ++i)
    {
        const float x = float(random() % 500u), y = float(random() % 300u);
        sheet(before, x, y, 60, 6, 40, random() % 72u, 0.5f);
        sheet(now, x + float(i), y + 5.0f, 60, 6, 39, random() % 72u, 0.25f);
    }
    std::vector<Vertex> from;
    match(before, now, from);
    std::vector<std::pair<Vertex, Vertex>> seen;
    for (size_t i = 0; i < from.size(); ++i)
    {
        bool found = false;
        for (const auto &[place, motion] : seen)
            if (place.x == now.vertices[i].x && place.y == now.vertices[i].y && place.depth == now.vertices[i].depth)
            {
                EXPECT_EQ(motion.x, from[i].x);
                EXPECT_EQ(motion.y, from[i].y);
                found = true;
                break;
            }
        if (!found)
            seen.emplace_back(now.vertices[i], from[i]);
    }
}

// What the first version did to a group of robots of one model: triangles with
// corners from two of them, stretched across the picture (findings/82 s.7).
TEST(FrameMotion, NoTriangleIsStretchedBetweenEqualEnemies)
{
    for (uint32_t seed = 1; seed <= 20; ++seed)
    {
        std::mt19937 random(seed);
        Scene before, now;
        for (uint64_t state : {1u, 2u}) // the model, then its outline: one texture coordinate for all of it
        {
            before.run(state);
            now.run(state);
            std::mt19937 places(seed * 31u);
            for (int enemy = 0; enemy < 6; ++enemy)
            {
                const float x = 100.0f + 70.0f * float(enemy) + float(places() % 30u), y = 150.0f + float(places() % 60u);
                const float dx = float(places() % 41u) - 20.0f, dy = float(places() % 31u) - 15.0f, turn = float(places() % 9u) - 4.0f;
                sheet(before, x, y, 48, 6, 40, random() % 72u, 0.2f * turn);
                sheet(now, x + dx, y + dy, 50, 6, 39, random() % 72u, 0.3f * turn);
            }
            if (state == 2u)
                for (Scene *scene : {&before, &now})
                    for (size_t i = scene->runs.back().first; i < scene->vertices.size(); ++i)
                        scene->vertices[i].s = scene->vertices[i].t = 0.0f;
        }
        std::vector<Vertex> from;
        match(before, now, from);
        for (size_t i = 0; i < from.size(); i += 3u)
        {
            float side = 0.0f, apart = 0.0f;
            for (size_t v = 0; v < 3u; ++v)
            {
                const Vertex &a = now.vertices[i + v], &b = now.vertices[i + (v + 1u) % 3u];
                const Vertex &c = from[i + v], &d = from[i + (v + 1u) % 3u];
                side = std::max(side, std::max(std::fabs(a.x - b.x), std::fabs(a.y - b.y)));
                apart = std::max(apart, std::max(std::fabs((c.x - d.x) - (a.x - b.x)), std::fabs((c.y - d.y) - (a.y - b.y))));
            }
            ASSERT_LE(apart, 5.1f + 0.5f * side) << "seed " << seed << ", triangle " << i / 3u;
        }
    }
}

TEST(FrameMotion, AnotherSceneIsACut)
{
    Scene before, now;
    before.run(1);
    sheet(before, 100, 100, 80, 8, 50);
    now.run(9);
    sheet(now, 100, 100, 80, 8, 50);
    std::vector<Vertex> from;
    const MotionStats stats = match(before, now, from);
    EXPECT_TRUE(stats.cut);
    for (size_t i = 0; i < from.size(); ++i)
        EXPECT_EQ(from[i].x, now.vertices[i].x);
}

TEST(FrameMotion, TooFarIsNotTheSame)
{
    Scene before, now;
    before.run(1);
    sheet(before, 0, 0, 80, 4, 50);
    sheet(before, 500, 300, 20, 1, 50);
    now.run(1);
    sheet(now, 1, 0, 80, 4, 50);
    sheet(now, 100, 300, 20, 1, 50); // 400 pixels away: another one
    std::vector<Vertex> from;
    match(before, now, from);
    for (size_t i = 0; i < from.size(); ++i)
        EXPECT_LE(std::fabs(from[i].x - now.vertices[i].x), 128.0f);
}

TEST(FrameMotion, FixedDrawsStayAndNothingBreaksOnOddInput)
{
    Scene before, now;
    std::vector<Vertex> from;
    EXPECT_EQ(match(before, now, from).triangles, 0u);
    now.run(1);
    sheet(now, 10, 10, 40, 2, 10);
    EXPECT_TRUE(match(before, now, from).cut);
    before.run(5, false, true);
    sheet(before, 0, 0, 640, 1, 1);
    before.run(1);
    sheet(before, 12, 10, 40, 2, 10);
    Scene next;
    next.run(5, false, true);
    sheet(next, 3, 0, 640, 1, 1);
    next.run(1);
    sheet(next, 14, 10, 40, 2, 10);
    next.vertices[8].q = 0.0f;
    next.vertices[9].s = std::nanf("");
    next.vertices[10].t = 1.0e30f;
    match(before, next, from);
    for (size_t i = 0; i < 6; ++i)
        EXPECT_EQ(from[i].x, next.vertices[i].x);
}

TEST(FrameMotion, TheWayBetween)
{
    const Vertex a = project(100, 40, 50, 0.5f, 0.25f, 0x80402010u);
    const Vertex b = project(110, 20, 25, 0.5f, 0.25f, 0x00804020u);
    Vertex out[2];
    const Vertex from[2] = {a, a}, now[2] = {b, a};
    between(from, now, 2, 0.5f, out);
    EXPECT_FLOAT_EQ(out[0].x, 105.0f);
    EXPECT_FLOAT_EQ(out[0].y, 30.0f);
    EXPECT_FLOAT_EQ(out[0].s / out[0].q, 0.5f); // the texture stays on the surface
    EXPECT_FLOAT_EQ(out[0].t / out[0].q, 0.25f);
    EXPECT_EQ(out[0].rgba, 0x40603018u);
    EXPECT_EQ(out[1].rgba, a.rgba);
    between(from, now, 2, 1.0f, out);
    EXPECT_EQ(std::memcmp(out, now, sizeof(now)), 0);
    between(from, now, 2, 0.0f, out);
    EXPECT_EQ(std::memcmp(out, from, sizeof(from)), 0);
}

// ---- a level with a shaking camera, against the truth ----------------------
//
// What the first session on Windows showed (findings/82): when the camera
// shook, rocks and their black outlines were torn for a moment. Everything
// there looks like something else, so here too: ground tiles with the same
// texture coordinates, rocks that share theirs, outlines with a single one, a
// model that is there twice, particles that end and begin. Each vertex's place
// one frame ago is computed as well, so a wrong triangle can be counted.

namespace
{
    enum Kind : uint64_t
    {
        kGround = 1,
        kRocks,
        kOutlines,
        kModels,
        kParticles,
        kHud,
        kKinds,
    };

    struct Place
    {
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    struct Camera
    {
        Place at;
        float turn = 0.0f, tilt = 0.0f;
    };

    // False when the place is behind the camera.
    bool see(const Camera &camera, const Place &place, float s, float t, uint32_t rgba, Vertex &out)
    {
        const float dx = place.x - camera.at.x, dy = place.y - camera.at.y, dz = place.z - camera.at.z;
        const float across = dx * std::cos(camera.turn) - dz * std::sin(camera.turn);
        const float ahead = dx * std::sin(camera.turn) + dz * std::cos(camera.turn);
        const float up = dy * std::cos(camera.tilt) - ahead * std::sin(camera.tilt);
        const float away = dy * std::sin(camera.tilt) + ahead * std::cos(camera.tilt);
        if (away < 0.4f)
            return false;
        out = project(320.0f + across / away * 420.0f, 224.0f - up / away * 380.0f, away, s, t, rgba);
        return true;
    }

    struct Solid
    {
        Place corner[3];
        float s[3] = {}, t[3] = {};
        Kind kind = kGround;
        bool oneSided = false;
        TriangleName name; // the mesh in the game's memory, and the triangle's number in it
    };

    class Level
    {
    public:
        // `crowd`: how many of the one model, close together.
        explicit Level(uint32_t seed, int crowd = 2) : m_seed(seed), m_crowd(crowd), m_random(seed)
        {
            for (int z = 0; z < 24; ++z)
                for (int x = -12; x < 12; ++x)
                    tile(1.6f * float(x), 1.6f * float(z) + 1.0f, 1.6f);
            struct Rock
            {
                Place at;
                float size;
            };
            std::vector<Rock> rocks;
            for (int i = 0; i < 18; ++i)
            {
                const float x = within(-14, 14), y = within(0, 1), z = within(4, 30);
                rocks.push_back({{x, y, z}, within(0.6f, 2.5f)});
            }
            // Six rocks share a mesh; an outline is its rock's mesh again.
            for (const Kind kind : {kRocks, kOutlines})
                for (size_t i = 0; i < rocks.size(); ++i)
                    boulder(rocks[i].at, rocks[i].size, 10, kind, 0x00800000u + uint32_t(i % 3u) * 0x1000u);
            m_still = m_solids.size();
        }

        struct Frame
        {
            Scene scene;
            std::vector<Vertex> before; // each vertex one frame ago; x is NaN when it was behind the camera
        };

        Frame at(int time, float shake)
        {
            Frame frame;
            const Camera camera = cameraAt(time, shake), last = cameraAt(time - 1, shake);
            placeModels(float(time - 1));
            const std::vector<Solid> was = m_solids;
            placeModels(float(time));
            for (size_t i = 0; i < m_solids.size(); ++i)
                solid(frame, camera, m_solids[i], last, was[i]);
            m_name = TriangleName{};
            frame.scene.run(kParticles);
            for (int i = 0; i < 80; ++i)
                particle(frame, camera, last, i, time);
            frame.scene.run(kHud);
            frame.scene.runs.back().flat = true;
            for (int i = 0; i < 6; ++i)
            {
                // Its texture is another one in every frame (a number).
                Vertex v;
                v.x = 20.0f + 60.0f * float(i % 2);
                v.y = 20.0f + 40.0f * float(i / 3);
                v.s = float(i & 1);
                v.t = float(i / 3) + 0.125f * float(time % 3);
                v.depth = 0.5f;
                v.rgba = 0x80808080u;
                add(frame, v, v);
            }
            return frame;
        }

    private:
        float within(float low, float high) { return low + (high - low) * float(m_random() % 10000u) * 1.0e-4f; }

        void add(Frame &frame, const Vertex &now, const Vertex &before)
        {
            frame.scene.vertices.push_back(now);
            frame.before.push_back(before);
            ++frame.scene.runs.back().count;
            if (frame.scene.vertices.size() % 3u == 0u)
                frame.scene.names.push_back(m_name);
        }

        void tile(float x, float z, float size)
        {
            const Place a{x, 0, z}, b{x + size, 0, z}, c{x, 0, z + size}, d{x + size, 0, z + size};
            // One mesh of a tile, drawn for each of them.
            m_solids.push_back({{a, b, c}, {0, 1, 0}, {0, 0, 1}, kGround, false, {0x00700000u, 1, ++m_packets, 3}});
            m_solids.push_back({{b, d, c}, {1, 1, 0}, {0, 1, 1}, kGround, false, {0x00700000u, 1, m_packets, 4}});
        }

        void boulder(const Place &centre, float size, int sides, Kind kind, uint32_t mesh)
        {
            uint16_t number = 2;
            ++m_packets;
            const bool outline = kind == kOutlines;
            const auto place = [&](int i, int j) {
                const float round = float(i) * 6.28318f / float(sides), up = float(j) * 6.28318f / float(sides) - 1.5708f;
                const float r = size * (1.0f + 0.15f * std::sin(round * 3.0f + centre.x) + 0.1f * std::cos(up * 5.0f + centre.z)) *
                                (outline ? 1.05f : 1.0f);
                return Place{centre.x + r * std::cos(up) * std::cos(round), centre.y + r * std::sin(up),
                             centre.z + r * std::cos(up) * std::sin(round)};
            };
            const auto side = [&](const Place &a, const Place &b, const Place &c, float s, float t) {
                Solid solid{{a, b, c}, {s, s + 0.25f, s}, {t, t, t + 0.25f}, kind, true, {}};
                if (outline) // the same shape, a little larger and inside out, all black
                    solid = {{a, c, b}, {}, {}, kind, true, {}};
                solid.name = {mesh, 1, m_packets, ++number};
                m_solids.push_back(solid);
            };
            for (int j = 0; j < sides / 2; ++j)
                for (int i = 0; i < sides; ++i)
                {
                    side(place(i, j), place(i, j + 1), place(i + 1, j), 0.5f * float(i), 0.25f * float(j));
                    side(place(i + 1, j), place(i, j + 1), place(i + 1, j + 1), 0.5f * float(i) + 0.25f, 0.25f * float(j));
                }
        }

        void placeModels(float time)
        {
            m_solids.resize(m_still);
            for (int i = 0; i < m_crowd; ++i)
            {
                if (m_crowd > 2)
                {
                    // Shoulder to shoulder, each at its own pace.
                    const float n = float(i), step = time * (0.25f + 0.03f * n) + n;
                    boulder({(n - 0.5f * float(m_crowd)) * 0.9f + 0.5f * std::sin(step), 1.0f + 0.25f * std::sin(step * 2.0f),
                             5.0f + 0.4f * float(i % 3) + 0.3f * std::cos(step)},
                            0.7f, 8, kModels, 0x00900000u);
                    continue;
                }
                const Place at{(i ? 2.0f : -2.0f) + std::sin(time * 0.2f + float(i)), 1.0f + 0.3f * std::sin(time * 0.5f + float(i)),
                               6.0f + float(i)};
                boulder(at, 0.7f, 8, kModels, 0x00900000u);
            }
        }

        Camera cameraAt(int time, float shake) const
        {
            std::mt19937 random(uint32_t(time) * 13u + m_seed);
            const auto jolt = [&](float most) { return shake * most * (float(random() % 2001u) - 1000.0f) * 0.001f; };
            Camera camera;
            const float t = float(time);
            camera.at.x = 2.0f * std::sin(t * 0.05f) + jolt(0.25f);
            camera.at.y = 1.8f + jolt(0.2f);
            camera.at.z = -1.0f + 0.03f * t + jolt(0.2f);
            camera.turn = 0.02f * t + jolt(0.03f);
            camera.tilt = 0.12f + jolt(0.03f);
            return camera;
        }

        // Left out when it faces away or is off the screen, as the VU1
        // programs do.
        void solid(Frame &frame, const Camera &camera, const Solid &now, const Camera &last, const Solid &was)
        {
            Vertex v[3], w[3];
            for (int i = 0; i < 3; ++i)
            {
                const uint32_t rgba = now.kind == kOutlines ? 0x80000000u : 0x80808080u;
                if (!see(camera, now.corner[i], now.s[i], now.t[i], rgba, v[i]))
                    return;
                if (!see(last, was.corner[i], 0, 0, 0, w[i]))
                    w[i].x = std::numeric_limits<float>::quiet_NaN();
            }
            const float facing = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
            if (now.oneSided && facing <= 0.0f)
                return;
            const auto [left, right] = std::minmax({v[0].x, v[1].x, v[2].x});
            const auto [top, bottom] = std::minmax({v[0].y, v[1].y, v[2].y});
            if (right < -60.0f || left > 700.0f || bottom < -60.0f || top > 510.0f)
                return;
            if (frame.scene.runs.empty() || frame.scene.runs.back().state != now.kind)
                frame.scene.run(now.kind);
            m_name = now.name;
            for (int i = 0; i < 3; ++i)
                add(frame, v[i], w[i]);
        }

        void particle(Frame &frame, const Camera &camera, const Camera &last, int number, int time)
        {
            const int life = 20 + number % 17, age = (time + number * 7 % life) % life;
            if (age == 0)
                return; // the last one ended, the next begins
            const auto place = [&](float a) {
                const float n = float(number), out = 1.0f + a * 0.08f;
                return Place{std::sin(n * 2.1f) * out, 0.2f + a * 0.12f - 0.002f * a * a, 6.0f + std::cos(n * 1.3f) * out};
            };
            Vertex now, before;
            // One that has just begun was nowhere: only the camera moves it.
            if (!see(camera, place(float(age)), 0, 0, 0x80408080u, now) ||
                !see(last, place(float(age == 1 ? age : age - 1)), 0, 0, 0, before))
                return;
            const auto corner = [](const Vertex &centre, float x, float y) {
                const float size = 40.0f * centre.q;
                return project(centre.x + (x * 2.0f - 1.0f) * size, centre.y + (y * 2.0f - 1.0f) * size, 1.0f / centre.q, x, y,
                               centre.rgba);
            };
            for (const auto &[x, y] : std::array<std::array<float, 2>, 6>{{{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}}})
                add(frame, corner(now, x, y), corner(before, x, y));
        }

        uint32_t m_seed;
        int m_crowd;
        TriangleName m_name; // of the triangles being added
        uint8_t m_packets = 0;
        std::mt19937 m_random;
        std::vector<Solid> m_solids;
        size_t m_still = 0;
    };

    struct Count
    {
        uint32_t seen = 0;
        uint32_t wrong = 0; // a corner more than 3 pixels from where it was
        double percent() const { return seen ? 100.0 * wrong / seen : 0.0; }
    };

    std::array<Count, kKinds> shakenLevels(float shake, bool names = false, int crowd = 2)
    {
        std::array<Count, kKinds> counts;
        for (uint32_t seed = 1; seed <= 6; ++seed)
        {
            Level level(seed, crowd);
            MotionMatcher matcher;
            for (int time = 1; time < 8; ++time)
            {
                const Level::Frame before = level.at(time - 1, shake), now = level.at(time, shake);
                std::vector<Vertex> from;
                const MotionStats stats = matcher.find(before.scene.vertices, before.scene.runs, now.scene.vertices,
                                                       now.scene.runs, 128.0f, from, names ? &before.scene.names : nullptr,
                                                       names ? &now.scene.names : nullptr);
                EXPECT_FALSE(stats.cut);
                for (const MotionRun &run : now.scene.runs)
                    for (uint32_t i = run.first; i < run.first + run.count; i += 3u)
                    {
                        float worst = 0.0f;
                        bool known = true, shown = false;
                        for (uint32_t v = i; v < i + 3u; ++v)
                        {
                            const Vertex &here = now.scene.vertices[v];
                            known &= now.before[v].x == now.before[v].x;
                            shown |= here.x > -20.0f && here.x < 660.0f && here.y > -20.0f && here.y < 468.0f;
                            worst = std::max(worst, std::hypot(from[v].x - now.before[v].x, from[v].y - now.before[v].y));
                        }
                        if (!known || !shown)
                            continue;
                        ++counts[run.state].seen;
                        counts[run.state].wrong += worst > 3.0f;
                    }
            }
        }
        const char *kinds[kKinds] = {"", "ground", "rocks", "outlines", "models", "particles", "hud"};
        for (size_t kind = kGround; kind < kKinds; ++kind)
            std::printf("  shake %.1f, %s%s: %.2f%% of %u wrong\n", double(shake), names ? "by name, " : "", kinds[kind], counts[kind].percent(), counts[kind].seen);
        return counts;
    }

    // The most of each kind that may be wrong, in percent: what the matcher
    // reached on 2026-12-26, with some room. Particles all look the same and
    // go their own ways, so some are always taken for another.
    void expectAtMost(const std::array<Count, kKinds> &counts, double ground, double rocks, double outlines, double models,
                      double particles)
    {
        for (size_t kind = kGround; kind < kKinds; ++kind)
            EXPECT_GT(counts[kind].seen, 0u) << "kind " << kind;
        EXPECT_LE(counts[kGround].percent(), ground);
        EXPECT_LE(counts[kRocks].percent(), rocks);
        EXPECT_LE(counts[kOutlines].percent(), outlines);
        EXPECT_LE(counts[kModels].percent(), models);
        EXPECT_LE(counts[kParticles].percent(), particles);
        EXPECT_EQ(counts[kHud].wrong, 0u);
    }
}

TEST(FrameMotion, ALevelWithASteadyCamera)
{
    expectAtMost(shakenLevels(0.0f), 0.1, 0.1, 0.3, 0.2, 11.0);
}

TEST(FrameMotion, ALevelWithACameraThatShakesALittle)
{
    expectAtMost(shakenLevels(0.3f), 0.1, 0.1, 0.5, 0.2, 13.0);
}

TEST(FrameMotion, ALevelWithACameraThatShakesHard)
{
    expectAtMost(shakenLevels(1.0f), 0.8, 0.2, 0.8, 0.3, 14.0);
}

// The same levels with the meshes' names (findings/85), the same meaning of
// the numbers, measured on 2026-12-31. Outlines gain most (0.4% before). The
// ground has one mesh of two triangles for every tile: its name says little.
TEST(FrameMotion, ANamedLevelWithACameraThatShakesHard)
{
    expectAtMost(shakenLevels(0.0f, true), 0.1, 0.1, 0.1, 0.1, 12.0);
    expectAtMost(shakenLevels(1.0f, true), 0.5, 0.1, 0.1, 0.1, 14.0);
}

TEST(FrameMotion, ACrowdOfOneModel)
{
    shakenLevels(1.0f, false, 7); // what it was without names, to compare
    expectAtMost(shakenLevels(0.0f, true, 7), 0.1, 0.1, 0.1, 0.7, 14.0);
    expectAtMost(shakenLevels(1.0f, true, 7), 0.5, 0.1, 0.1, 0.7, 14.0);
}

// Names that are other ones in every frame (a mesh written to two buffers in
// turn) change nothing.
TEST(FrameMotion, NamesThatDoNotLastAreNoHarm)
{
    Level level(3);
    Level::Frame before = level.at(4, 0.5f), now = level.at(5, 0.5f);
    for (TriangleName &name : now.scene.names)
        if (name.source != 0u)
            name.source += 0x01000000u;
    std::vector<Vertex> without, with;
    MotionMatcher matcher;
    matcher.find(before.scene.vertices, before.scene.runs, now.scene.vertices, now.scene.runs, 128.0f, without);
    const MotionStats stats = matcher.find(before.scene.vertices, before.scene.runs, now.scene.vertices, now.scene.runs, 128.0f,
                                           with, &before.scene.names, &now.scene.names);
    EXPECT_EQ(stats.byName, 0u);
    EXPECT_EQ(stats.newNames, stats.named);
    ASSERT_EQ(with.size(), without.size());
    EXPECT_EQ(std::memcmp(with.data(), without.data(), with.size() * sizeof(Vertex)), 0);
}

// Another camera in the same place: the same meshes, and yet a cut.
TEST(FrameMotion, AnotherCameraOnTheSameMeshesIsACut)
{
    Scene before, now;
    before.run(1);
    now.run(1);
    for (int i = 0; i < 400; ++i)
    {
        const float x = float(i % 20) * 30.0f, y = float(i / 20) * 20.0f, s = float(i % 20) * 0.5f, t = float(i / 20) * 0.5f;
        before.triangle(project(x, y, 20, s, t), project(x + 30, y, 20, s + 0.5f, t), project(x, y + 20, 20, s, t + 0.5f));
        // From the other side: left is right, and nearer.
        now.triangle(project(620 - 2 * x, 2 * y - 100, 10, s, t), project(560 - 2 * x, 2 * y - 100, 10, s + 0.5f, t),
                     project(620 - 2 * x, 2 * y - 60, 10, s, t + 0.5f));
        before.names.push_back({0x00800000u + uint32_t(i / 40) * 64u, 1, uint8_t(i / 40), uint16_t(i % 40 + 3)});
        now.names.push_back(before.names.back());
    }
    std::vector<Vertex> from;
    MotionMatcher matcher;
    EXPECT_TRUE(matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from, &before.names, &now.names).cut);
}

namespace
{
    // A river of one mesh whose texture has gone on by `slid`.
    Scene river(float x, float slid, uint32_t leftOut = ~0u, uint32_t added = 0u)
    {
        Scene scene;
        scene.run(1);
        uint32_t number = 2u + added;
        for (uint32_t i = 0; i < 20u; ++i)
        {
            const float s = float(i) * 0.25f + slid, left = x + 20.0f * float(i);
            for (const bool second : {false, true})
            {
                ++number;
                if (number - added == leftOut)
                    continue;
                if (second)
                    scene.triangle(project(left + 20, 100, 10, s + 0.25f, 0), project(left + 20, 140, 10, s + 0.25f, 1),
                                   project(left, 140, 10, s, 1));
                else
                    scene.triangle(project(left, 100, 10, s, 0), project(left + 20, 100, 10, s + 0.25f, 0), project(left, 140, 10, s, 1));
                scene.names.push_back({0x00800000u, 1, 0, uint16_t(number)});
            }
        }
        return scene;
    }
}

TEST(FrameMotion, ATextureThatSlidesKeepsSliding)
{
    MotionMatcher matcher;
    std::vector<Vertex> from;
    const auto startsAt = [&](float before, float now) {
        const Scene a = river(100, before), b = river(103, now);
        const MotionStats stats = matcher.find(a.vertices, a.runs, b.vertices, b.runs, 128.0f, from, &a.names, &b.names);
        EXPECT_EQ(stats.byName, stats.triangles);
        expectMoved(b, from, 0, from.size(), -3, 0);
        const float s = from[0].s / from[0].q;
        for (size_t i = 0; i < from.size(); ++i) // all of it alike
            EXPECT_NEAR(from[i].s / from[i].q - b.vertices[i].s / b.vertices[i].q, s - now, 1.0e-3f);
        return s;
    };
    EXPECT_NEAR(startsAt(0.50f, 0.53f), 0.50f, 1.0e-3f);
    EXPECT_NEAR(startsAt(0.98f, 0.01f), -0.02f, 1.0e-3f); // once round: on from there, not all the way back
    EXPECT_NEAR(startsAt(0.25f, 0.50f), 0.50f, 1.0e-3f);  // the next picture of a flame: at once
}

// A triangle cut at the screen's edge puts vertices into the packet: the
// numbers after it are others, the looks are not.
TEST(FrameMotion, NumbersThatMovedInAPacket)
{
    const Scene before = river(100, 0.0f, 9u), now = river(104, 0.0f, ~0u, 5u);
    std::vector<Vertex> from;
    MotionMatcher matcher;
    const MotionStats stats = matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from, &before.names, &now.names);
    EXPECT_EQ(stats.byName, stats.triangles - 1u); // the one that was not there
    EXPECT_EQ(stats.newNames + stats.refused, 0u);
    expectMoved(now, from, 0, from.size(), -4, 0);
}

// As many triangles as before and every number there is in both, but each
// stands for the next one but one: two were put in at another place.
TEST(FrameMotion, ClippedAtAnotherPlaceInThePacket)
{
    const auto cut = [](float x, uint32_t place) {
        Scene whole = river(x, 0.0f), scene;
        scene.run(1);
        for (uint32_t i = 0; i < 40u; ++i)
        {
            if (i == place)
                for (int extra = 0; extra < 2; ++extra)
                {
                    const float s = 7.0f + 0.01f * x + float(extra);
                    scene.triangle(project(x + 10.0f * float(i), 100, 10, s, 0), project(x + 10.0f * float(i) + 4, 100, 10, s, 1),
                                   project(x + 10.0f * float(i), 108, 10, s, 2));
                }
            scene.triangle(whole.vertices[i * 3u], whole.vertices[i * 3u + 1u], whole.vertices[i * 3u + 2u]);
        }
        for (uint32_t i = 0; i < 42u; ++i)
            scene.names.push_back({0x00800000u, 1, 0, uint16_t(i + 3u)});
        return scene;
    };
    const std::pair<uint32_t, uint32_t> places[] = {{6, 30}, {30, 6}, {0, 40}, {12, 20}};
    for (const auto &[was, is] : places)
    {
        const Scene before = cut(100, was), now = cut(104, is);
        std::vector<Vertex> from;
        MotionMatcher matcher;
        matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from, &before.names, &now.names);
        for (uint32_t i = 0; i < 42u; ++i)
            if (i != is && i != is + 1u) // the two that are new
                expectMoved(now, from, i * 3u, 3u, -4, 0);
    }
}

// An object that was not there, near where another of its mesh is: it does
// not take that one's past.
TEST(FrameMotion, SomethingNewDoesNotTakeAnothersPlace)
{
    const auto put = [](Scene &scene, uint32_t mesh, float x, float y) {
        scene.run(1);
        for (uint32_t i = 0; i < 16u; ++i)
        {
            const float left = x + 6.0f * float(i), s = 0.25f * float(i) + float(mesh);
            scene.triangle(project(left, y, 10, s, 0), project(left + 6, y, 10, s + 0.25f, 0), project(left, y + 9, 10, s, 1));
            scene.names.push_back({0x00800000u + mesh * 4096u, 1, uint8_t(scene.runs.size()), uint16_t(i + 3)});
        }
    };
    for (const float gap : {90.0f, 150.0f, 200.0f, 420.0f})
    {
        Scene before, now;
        for (uint32_t i = 0; i < 4u; ++i)
            put(before, i, 50, 40.0f + 30.0f * float(i));
        put(before, 9, 60 + gap, 165);
        for (uint32_t i = 0; i < 4u; ++i)
            put(before, i, 350, 40.0f + 30.0f * float(i));
        for (uint32_t i = 0; i < 4u; ++i)
            put(now, i, 52, 40.0f + 30.0f * float(i));
        put(now, 9, 60, 165); // new
        for (uint32_t i = 0; i < 4u; ++i)
            put(now, i, 352, 40.0f + 30.0f * float(i));
        put(now, 9, 72 + gap, 165);
        std::vector<Vertex> from;
        MotionMatcher matcher;
        matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from, &before.names, &now.names);
        for (size_t i = 4u * 48u; i < 5u * 48u; ++i)
        {
            // Moves as what is around it, between -2 and the other's -12.
            EXPECT_LT(from[i].x - now.vertices[i].x, -1.8f) << "gap " << gap;
            EXPECT_GT(from[i].x - now.vertices[i].x, -12.2f) << "gap " << gap;
        }
        expectMoved(now, from, 9u * 48u, 48u, -12, 0); // its own way
    }
}

// Two of one model pass each other and are drawn in the other order.
TEST(FrameMotion, EqualObjectsDrawnInAnotherOrder)
{
    Scene before, now;
    const auto put = [](Scene &scene, float x, float y) {
        const Scene one = river(x, 0.0f);
        scene.run(1);
        for (size_t i = 0; i < one.vertices.size(); i += 3u)
        {
            Vertex v[3] = {one.vertices[i], one.vertices[i + 1u], one.vertices[i + 2u]};
            for (Vertex &corner : v)
                corner.y += y;
            scene.triangle(v[0], v[1], v[2]);
            scene.names.push_back(one.names[i / 3u]);
            scene.names.back().packet = uint8_t(scene.runs.size());
        }
    };
    put(before, 50, 0);
    put(before, 80, 12);
    put(now, 77, 14);
    put(now, 54, 1);
    std::vector<Vertex> from;
    MotionMatcher matcher;
    const MotionStats stats = matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from, &before.names, &now.names);
    EXPECT_EQ(stats.byName, stats.triangles);
    expectMoved(now, from, 0, from.size() / 2u, 3, -2);
    expectMoved(now, from, from.size() / 2u, from.size() / 2u, -4, -1);
}

// The world moves by (-9, 6); in the middle of it something new, in no frame
// before, `flat` on the screen or in the world.
static std::vector<Vertex> somethingNew(bool flat, MotionStats &stats, Scene &now)
{
    Scene before;
    before.run(1);
    sheet(before, 100, 100, 200, 10, 50);
    now.run(1);
    sheet(now, 109, 94, 200, 10, 50);
    now.run(2);
    now.runs.back().flat = flat;
    sheet(now, 190, 180, 13, 1, 49);
    std::vector<Vertex> from;
    stats = match(before, now, from);
    return from;
}

TEST(FrameMotion, SomethingNewInTheWorldMovesWithThePictureAroundIt)
{
    Scene now;
    MotionStats stats;
    const std::vector<Vertex> from = somethingNew(false, stats, now);
    expectMoved(now, from, 0, from.size(), -9, 6);
    EXPECT_EQ(stats.followed, 2u);
    EXPECT_EQ(stats.still, 0u);
}

TEST(FrameMotion, SomethingNewOnTheScreenStaysThere)
{
    Scene now;
    MotionStats stats;
    const std::vector<Vertex> from = somethingNew(true, stats, now);
    expectMoved(now, from, 0, from.size() - 6u, -9, 6);
    for (size_t i = from.size() - 6u; i < from.size(); ++i)
    {
        EXPECT_EQ(from[i].x, now.vertices[i].x);
        EXPECT_EQ(from[i].y, now.vertices[i].y);
        EXPECT_EQ(from[i].depth, now.vertices[i].depth);
    }
    EXPECT_EQ(stats.still, 2u);
}

TEST(FrameMotion, AnyInputEndsAndKeepsItsSize)
{
    std::mt19937 random(11);
    const float odd[] = {0.0f, -0.0f, 1.0f, -1.0f, 1.0e30f, -1.0e30f, 1.0e-30f, 4096.0f, std::nanf(""),
                         std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()};
    const auto number = [&](bool strange) {
        return strange && random() % 4u == 0u ? odd[random() % std::size(odd)] : float(int(random() % 800u)) - 80.0f;
    };
    const auto scene = [&](size_t triangles, bool strange) {
        Scene s;
        while (s.vertices.size() < triangles * 3u)
        {
            s.run(random() % 3u, random() % 4u != 0u, random() % 9u == 0u);
            s.runs.back().flat = random() % 5u == 0u;
            for (size_t i = random() % 40u; i-- > 0;)
            {
                Vertex v[3];
                for (Vertex &corner : v)
                {
                    corner.x = number(strange);
                    corner.y = number(strange);
                    corner.depth = number(strange) * 0.001f;
                    corner.q = random() % 3u ? 1.0f : number(strange);
                    corner.s = float(random() % 3u);
                    corner.t = strange ? number(true) : 0.0f;
                    corner.rgba = random() % 2u;
                }
                s.triangle(v[0], v[1], v[2]);
                s.names.push_back({uint32_t(random() % 4u * 64u), uint8_t(random() % 2u), uint8_t(random() % 2u), uint16_t(random() % 3u ? i : random())});
            }
        }
        return s;
    };
    MotionMatcher matcher; // one for all: its memory is used again
    std::vector<Vertex> from;
    for (int round = 0; round < 900; ++round)
    {
        const bool strange = round % 2 != 0;
        const Scene before = scene(random() % 120u, strange), now = scene(random() % 120u, strange);
        const bool names = round % 3 != 0;
        const MotionStats stats = matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from,
                                               names ? &before.names : nullptr, names ? &now.names : nullptr);
        ASSERT_EQ(from.size(), now.vertices.size());
        ASSERT_LE(stats.byName + stats.newNames + stats.refused, stats.named);
        ASSERT_LE(stats.matched, stats.triangles);
        ASSERT_EQ(stats.matched + stats.followed + stats.still, stats.cut ? stats.triangles + stats.matched : stats.triangles);
    }
    Scene one;
    one.run(1);
    sheet(one, 10, 10, 20, 1, 5, 1);
    EXPECT_EQ(match(one, one, from).matched, 1u);
}

TEST(FrameMotion, AHundredThousandAlikeEndInTime)
{
    Scene before, now;
    for (Scene *scene : {&before, &now})
    {
        scene->run(1);
        for (int i = 0; i < 100000; ++i)
        {
            const float x = float(i % 640) + (scene == &now ? 3.0f : 0.0f), y = float(i / 640) * 2.5f;
            scene->triangle(project(x, y, 10, 0, 0), project(x + 2, y, 10, 0, 0), project(x, y + 2, 10, 0, 0));
        }
    }
    for (Scene *scene : {&before, &now}) // and 12,500 objects of one mesh
        for (int i = 0; i < 100000; ++i)
            scene->names.push_back({0x00800000u, 1, uint8_t(i / 8), uint16_t(i % 8)});
    for (const bool names : {false, true})
    {
        std::vector<Vertex> from;
        MotionMatcher matcher;
        const auto start = std::chrono::steady_clock::now();
        matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from, names ? &before.names : nullptr,
                     names ? &now.names : nullptr);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("  100,000 alike%s: %.0f ms\n", names ? ", by name" : "", seconds * 1000.0);
        EXPECT_LT(seconds, 3.0); // comparing each with each would take minutes
        EXPECT_EQ(from.size(), now.vertices.size());
    }
}

TEST(SmoothClock, AnEvenGameGivesEvenPictures)
{
    // VBlanks that come up to 2 ms late, a frame ready 5 ms after each, and
    // pictures at 144 a second: each one moves on by the same share.
    std::mt19937 random(1);
    SmoothClock clock;
    std::vector<SmoothClock::Times> frames;
    std::vector<double> ready;
    for (int i = 0; i < 600; ++i)
    {
        const double wake = 10.0 + i * SmoothClock::kVBlank + 0.002 * double(random() % 1000u) / 1000.0;
        frames.push_back(clock.frame(uint64_t(100 + i), wake));
        ready.push_back(wake + 0.005);
        clock.ready(frames.back().due, ready.back());
    }
    double last = -1.0;
    size_t at = 0;
    for (double t = 15.0; t < 19.0; t += 1.0 / 144.0)
    {
        while (at + 1 < frames.size() && clock.share(frames[at + 1], t) >= 0.0)
            ++at;
        ASSERT_LE(ready[at], t + 0.001) << "shown before it was there";
        const double place = double(at) + std::min(1.0, clock.share(frames[at], t));
        if (last >= 0.0)
        {
            EXPECT_NEAR(place - last, 1.0 / 144.0 / SmoothClock::kVBlank, 0.05);
        }
        last = place;
    }
}

TEST(SmoothClock, PausesAndThirtyFrames)
{
    SmoothClock clock;
    EXPECT_EQ(clock.frame(10, 1.0).length, 0.0); // nothing before it
    const SmoothClock::Times second = clock.frame(12, 1.0 + 2 * SmoothClock::kVBlank);
    EXPECT_NEAR(second.length, 2 * SmoothClock::kVBlank, 1e-9);
    EXPECT_LT(clock.share(second, second.due), 0.0);
    EXPECT_NEAR(clock.share(second, second.due + clock.margin() + SmoothClock::kVBlank), 0.5, 1e-9);
    EXPECT_EQ(clock.frame(100, 5.0).length, 0.0);  // a loading screen
    const SmoothClock::Times late = clock.frame(101, 5.4); // the game stood still
    EXPECT_EQ(late.length, 0.0);
    EXPECT_EQ(late.due, 5.4);
    EXPECT_LT(clock.share(late, 5.4), 0.0);
    EXPECT_EQ(clock.share(late, 5.5), 1.0);
}
