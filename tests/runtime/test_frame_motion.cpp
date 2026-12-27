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
using ben10::native::Vertex;

namespace
{
    constexpr float kDepth = 1.0f / 4294967296.0f;

    struct Scene
    {
        std::vector<Vertex> vertices;
        std::vector<MotionRun> runs;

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
    };

    class Level
    {
    public:
        explicit Level(uint32_t seed) : m_seed(seed), m_random(seed)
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
            for (const Kind kind : {kRocks, kOutlines})
                for (const Rock &rock : rocks)
                    boulder(rock.at, rock.size, 10, kind);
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
        }

        void tile(float x, float z, float size)
        {
            const Place a{x, 0, z}, b{x + size, 0, z}, c{x, 0, z + size}, d{x + size, 0, z + size};
            m_solids.push_back({{a, b, c}, {0, 1, 0}, {0, 0, 1}, kGround, false});
            m_solids.push_back({{b, d, c}, {1, 1, 0}, {0, 1, 1}, kGround, false});
        }

        void boulder(const Place &centre, float size, int sides, Kind kind)
        {
            const bool outline = kind == kOutlines;
            const auto place = [&](int i, int j) {
                const float round = float(i) * 6.28318f / float(sides), up = float(j) * 6.28318f / float(sides) - 1.5708f;
                const float r = size * (1.0f + 0.15f * std::sin(round * 3.0f + centre.x) + 0.1f * std::cos(up * 5.0f + centre.z)) *
                                (outline ? 1.05f : 1.0f);
                return Place{centre.x + r * std::cos(up) * std::cos(round), centre.y + r * std::sin(up),
                             centre.z + r * std::cos(up) * std::sin(round)};
            };
            const auto side = [&](const Place &a, const Place &b, const Place &c, float s, float t) {
                Solid solid{{a, b, c}, {s, s + 0.25f, s}, {t, t, t + 0.25f}, kind, true};
                if (outline) // the same shape, a little larger and inside out, all black
                    solid = {{a, c, b}, {}, {}, kind, true};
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
            for (int i = 0; i < 2; ++i)
            {
                const Place at{(i ? 2.0f : -2.0f) + std::sin(time * 0.2f + float(i)), 1.0f + 0.3f * std::sin(time * 0.5f + float(i)),
                               6.0f + float(i)};
                boulder(at, 0.7f, 8, kModels);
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

    std::array<Count, kKinds> shakenLevels(float shake)
    {
        std::array<Count, kKinds> counts;
        for (uint32_t seed = 1; seed <= 6; ++seed)
        {
            Level level(seed);
            MotionMatcher matcher;
            for (int time = 1; time < 8; ++time)
            {
                const Level::Frame before = level.at(time - 1, shake), now = level.at(time, shake);
                std::vector<Vertex> from;
                const MotionStats stats = matcher.find(before.scene.vertices, before.scene.runs, now.scene.vertices,
                                                       now.scene.runs, 128.0f, from);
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
        const char *names[kKinds] = {"", "ground", "rocks", "outlines", "models", "particles", "hud"};
        for (size_t kind = kGround; kind < kKinds; ++kind)
            std::printf("  shake %.1f, %s: %.2f%% of %u wrong\n", double(shake), names[kind], counts[kind].percent(), counts[kind].seen);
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
            }
        }
        return s;
    };
    MotionMatcher matcher; // one for all: its memory is used again
    std::vector<Vertex> from;
    for (int round = 0; round < 300; ++round)
    {
        const bool strange = round % 2 != 0;
        const Scene before = scene(random() % 120u, strange), now = scene(random() % 120u, strange);
        const MotionStats stats = matcher.find(before.vertices, before.runs, now.vertices, now.runs, 128.0f, from);
        ASSERT_EQ(from.size(), now.vertices.size());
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
    std::vector<Vertex> from;
    const auto start = std::chrono::steady_clock::now();
    match(before, now, from);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("  100,000 alike: %.0f ms\n", seconds * 1000.0);
    EXPECT_LT(seconds, 3.0); // comparing each with each would take minutes
    EXPECT_EQ(from.size(), now.vertices.size());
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
