// test_pipeline_store.cpp: the native renderer's pipelines known ahead of
// time and the file that keeps them (src/gs/native/pipeline_store.h,
// findings/75).
//
// Where the expected values come from: the header's description (the file's
// layout, what each start does with it, when it is written), the numbers of
// VkBlendFactor and VkCompareOp in the Vulkan specification, and two
// pipelines identified in logs from Windows (findings/75 s.2).

#include "../../src/gs/native/pipeline_store.h"

#include <gtest/gtest.h>

#include <set>

namespace
{
    using ben10::native::commonPipelines;
    using ben10::native::PipelineFile;
    using ben10::native::PipelineKey;
    using ben10::native::PipelineSaveRule;
    using ben10::native::PipelineTrial;

    TEST(PipelineKey, EveryFieldSurvivesPacking)
    {
        // One bit of the number at a time, and all of them.
        for (uint32_t bit = 0; bit < 26u; ++bit)
            EXPECT_EQ(PipelineKey::unpack(1u << bit).pack(), 1u << bit) << bit;
        EXPECT_EQ(PipelineKey::unpack((1u << 26) - 1u).pack(), (1u << 26) - 1u);
        EXPECT_FALSE(PipelineKey::valid(1u << 26));
        EXPECT_FALSE(PipelineKey::valid(~0u));
    }

    TEST(PipelineKey, StatesThatDrawTheSameAreOneKey)
    {
        PipelineKey a;
        a.depthCompare = 6; // no depth target: the test means nothing
        a.depthWrite = true;
        a.src = 6; // not blended: neither does the equation
        EXPECT_EQ(a.canonical().pack(), PipelineKey{}.pack());

        PipelineKey b;
        b.blend = true;
        b.src = 6;
        b.dst = 7;
        PipelineKey c = b;
        EXPECT_EQ(b.canonical().pack(), b.pack());
        c.writeMask = 0; // nothing written
        EXPECT_FALSE(c.canonical().blend);

        PipelineKey d;
        d.depth = d.depthTest = d.depthWrite = true;
        d.depthCompare = 6;
        EXPECT_EQ(d.canonical().pack(), d.pack());
        PipelineKey e = d;
        e.depthWrite = false;
        EXPECT_NE(e.canonical().pack(), d.canonical().pack());
    }

    TEST(PipelineKey, TheCommonStates)
    {
        const std::vector<uint32_t> keys = commonPipelines();
        const std::set<uint32_t> unique(keys.begin(), keys.end());
        EXPECT_EQ(unique.size(), keys.size());
        EXPECT_LE(keys.size(), 160u); // a start compiles them all
        for (const uint32_t key : keys)
            EXPECT_TRUE(PipelineKey::valid(key)) << std::hex << key;

        // Two compiled in the middle of a level on Windows: a mesh fading
        // (FIX*src + (1-FIX)*dst, depth GEQUAL written) and a glow over the
        // screen that keeps alpha (As*src + dst).
        PipelineKey fade;
        fade.textured = fade.depth = fade.depthTest = fade.depthWrite = fade.blend = true;
        fade.depthCompare = 6; // VK_COMPARE_OP_GREATER_OR_EQUAL
        fade.src = 12;         // VK_BLEND_FACTOR_CONSTANT_ALPHA
        fade.dst = 13;         // VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA
        EXPECT_TRUE(unique.count(fade.pack()));
        PipelineKey glow;
        glow.textured = glow.blend = true;
        glow.src = 6; // VK_BLEND_FACTOR_SRC_ALPHA
        glow.dst = 1; // VK_BLEND_FACTOR_ONE
        glow.writeMask = 7;
        EXPECT_TRUE(unique.count(glow.pack()));

        // A draw without a depth buffer may go into a pass that has one
        // (findings/80 s.4): each such state is there both ways.
        for (const uint32_t key : keys)
        {
            const uint32_t inside = ben10::native::insideDepthPass(key);
            EXPECT_TRUE(PipelineKey::valid(inside));
            EXPECT_TRUE(unique.count(inside)) << PipelineKey::unpack(key).text();
            if (PipelineKey::unpack(key).depth)
            {
                EXPECT_EQ(inside, key);
            }
        }
    }

    struct PipelineFileTest : testing::Test
    {
        std::string name = testing::TempDir() + "pipeline-store-test.bin";
        void clean()
        {
            for (const char *end : {"", ".new"})
                std::filesystem::remove(name + end);
        }
        void SetUp() override
        {
            clean();
            contents.keys = commonPipelines();
            contents.driverData = {1, 2, 3, 4, 5, 6, 7};
        }
        void TearDown() override { clean(); }
        bool exists(const char *end = "") const { return std::filesystem::exists(name + end); }
        std::vector<uint8_t> bytes() const
        {
            std::vector<uint8_t> out(static_cast<size_t>(std::filesystem::file_size(name)));
            std::FILE *f = std::fopen(name.c_str(), "rb");
            EXPECT_EQ(std::fread(out.data(), 1, out.size(), f), out.size());
            std::fclose(f);
            return out;
        }
        void put(const std::vector<uint8_t> &data) const
        {
            std::FILE *f = std::fopen(name.c_str(), "wb");
            if (!data.empty())
                std::fwrite(data.data(), 1, data.size(), f);
            std::fclose(f);
        }

        PipelineFile::Contents contents;
        PipelineFile::Contents read;
    };

    TEST_F(PipelineFileTest, WhatWasWrittenComesBack)
    {
        const PipelineFile file(name);
        EXPECT_FALSE(file.read(42, read)); // none yet
        ASSERT_TRUE(file.write(42, contents));
        EXPECT_FALSE(exists(".new"));
        ASSERT_TRUE(file.read(42, read));
        EXPECT_EQ(read.keys, contents.keys);
        EXPECT_EQ(read.driverData, contents.driverData);
        EXPECT_TRUE(exists()); // reading leaves it where it is
        // Over an existing file, and empty.
        ASSERT_TRUE(file.write(42, {}));
        EXPECT_TRUE(file.read(42, read));
        EXPECT_TRUE(read.keys.empty());
    }

    TEST_F(PipelineFileTest, AnotherDriverKeepsTheKeysAlone)
    {
        ASSERT_TRUE(PipelineFile(name).write(42, contents));
        EXPECT_TRUE(PipelineFile(name).read(43, read));
        EXPECT_EQ(read.keys, contents.keys);
        EXPECT_TRUE(read.driverData.empty());
    }

    TEST_F(PipelineFileTest, DamagedFilesAreNotUsed)
    {
        contents.keys.resize(5);
        ASSERT_TRUE(PipelineFile(name).write(42, contents));
        const std::vector<uint8_t> good = bytes();
        auto refused = [&](const std::vector<uint8_t> &data) {
            clean();
            put(data);
            return !PipelineFile(name).read(42, read) && read.keys.empty() && read.driverData.empty();
        };
        for (size_t size = 0; size < good.size(); ++size) // cut short anywhere
            EXPECT_TRUE(refused({good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)})) << size;
        for (size_t i = 0; i < good.size(); ++i) // any byte changed
        {
            std::vector<uint8_t> bad = good;
            bad[i] ^= 0x10u;
            EXPECT_TRUE(refused(bad)) << i;
        }
        std::vector<uint8_t> longer = good;
        longer.push_back(0);
        EXPECT_TRUE(refused(longer));
        clean();
        put(good);
        EXPECT_TRUE(PipelineFile(name).read(42, read));
    }

    TEST_F(PipelineFileTest, KeysTheRendererCannotAskForAreRefused)
    {
        contents.keys = {commonPipelines()[0], 0u}; // 0: no target
        ASSERT_TRUE(PipelineFile(name).write(42, contents));
        EXPECT_FALSE(PipelineFile(name).read(42, read));
        EXPECT_TRUE(read.keys.empty());
    }

    TEST_F(PipelineFileTest, AFolderThatIsNotThere)
    {
        const PipelineFile file(name + ".no-folder/pipelines.bin");
        EXPECT_FALSE(file.read(42, read));
        EXPECT_FALSE(file.write(42, contents));
    }

    struct PipelineTrialTest : testing::Test
    {
        using Verdict = PipelineTrial::Verdict;
        std::string name = testing::TempDir() + "pipeline-trial-test.starting";
        void SetUp() override { std::filesystem::remove(name); }
        void TearDown() override { std::filesystem::remove(name); }
        bool exists() const { return std::filesystem::exists(name); }
        // The marker as an earlier run left it, not one of a moment ago.
        void later() const
        {
            if (exists())
                std::filesystem::last_write_time(name, std::filesystem::file_time_type::clock::now() - std::chrono::hours(1));
        }
        // A run that stops, or gets through.
        Verdict stopped(uint64_t tag = 42, bool driverData = true)
        {
            later();
            return PipelineTrial(name).start(tag, driverData);
        }
        Verdict through(uint64_t tag = 42, bool driverData = true)
        {
            later();
            PipelineTrial trial(name);
            const Verdict verdict = trial.start(tag, driverData);
            trial.finish(true);
            return verdict;
        }
    };

    TEST_F(PipelineTrialTest, GoodRunsLeaveNothing)
    {
        EXPECT_EQ(through(), Verdict::Everything);
        EXPECT_FALSE(exists());
        PipelineTrial closed(name); // closed by the player before the end
        closed.start(42, true);
        EXPECT_TRUE(exists());
        closed.finish(false);
        EXPECT_FALSE(exists());
        closed.finish(true); // only once
        EXPECT_EQ(through(), Verdict::Everything);
    }

    TEST_F(PipelineTrialTest, TwoStoppedRunsInARowMakeNothingAhead)
    {
        EXPECT_EQ(stopped(), Verdict::Everything);
        EXPECT_EQ(stopped(), Verdict::NoDriverData);
        for (int i = 0; i < 5; ++i) // for good, not every other run
            EXPECT_EQ(through(), Verdict::Nothing);
        EXPECT_EQ(through(43), Verdict::Everything); // another driver
        EXPECT_FALSE(exists());
    }

    TEST_F(PipelineTrialTest, ClosingEarlyKeepsTheCountFromBefore)
    {
        stopped();
        later();
        PipelineTrial closed(name);
        EXPECT_EQ(closed.start(42, true), Verdict::NoDriverData);
        closed.finish(false);
        EXPECT_EQ(stopped(), Verdict::NoDriverData);
        EXPECT_EQ(through(), Verdict::Nothing);
    }

    TEST_F(PipelineTrialTest, ADriverThatStopsOnItsOwnCache)
    {
        // It would get through without the data each time, and stop again
        // on the new one.
        EXPECT_EQ(stopped(), Verdict::Everything);
        EXPECT_EQ(through(), Verdict::NoDriverData);
        EXPECT_EQ(stopped(), Verdict::Everything); // the second in all
        for (int i = 0; i < 3; ++i)
            EXPECT_EQ(through(), Verdict::NeverDriverData);
        EXPECT_EQ(through(43), Verdict::Everything);
    }

    TEST_F(PipelineTrialTest, WithoutDriverDataItIsNotBlamed)
    {
        for (int i = 0; i < 3; ++i)
        {
            EXPECT_EQ(stopped(42, false), Verdict::Everything);
            EXPECT_EQ(through(), Verdict::NoDriverData);
            EXPECT_FALSE(exists());
        }
    }

    TEST_F(PipelineTrialTest, AnotherCopyStartingNow)
    {
        PipelineTrial first(name);
        EXPECT_EQ(first.start(42, true), Verdict::Everything);
        PipelineTrial second(name);
        EXPECT_EQ(second.start(42, true), Verdict::OtherCopy);
        second.finish(true); // not its counter
        EXPECT_TRUE(exists());
        first.finish(true);
        EXPECT_FALSE(exists());
    }

    TEST_F(PipelineTrialTest, ADamagedMarkerCountsNothing)
    {
        std::FILE *f = std::fopen(name.c_str(), "wb");
        std::fputs("device zz, stopped", f);
        std::fclose(f);
        EXPECT_EQ(through(), Verdict::Everything);
        EXPECT_FALSE(exists());
    }

    TEST(PipelineSaveRule, AfterAQuietTimeButNotForeverLater)
    {
        PipelineSaveRule rule;
        EXPECT_FALSE(rule.isDue(1000.0));
        rule.added(100.0);
        rule.added(103.0);
        EXPECT_FALSE(rule.isDue(107.9));
        EXPECT_TRUE(rule.isDue(108.0)); // 5 s after the last
        rule.saved();
        EXPECT_FALSE(rule.isDue(200.0));
        for (int i = 0; i <= 10; ++i)
            rule.added(200.0 + 4.0 * i); // never quiet
        EXPECT_FALSE(rule.isDue(229.9));
        EXPECT_TRUE(rule.isDue(230.0)); // 30 s after the first
    }
}
