// test_frame_motion.cpp: finding where each vertex came from, and the times of pictures (Smooth Motion, findings/82).

#include "../../src/gs/native/frame_motion.h"
#include "../../src/gs/native/smooth_clock.h"

#include <gtest/gtest.h>

#include <cmath>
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
