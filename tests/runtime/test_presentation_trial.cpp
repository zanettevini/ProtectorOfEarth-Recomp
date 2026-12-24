// test_presentation_trial.cpp: when pictures go straight from the GPU after
// runs that stopped while trying it (src/gs/native/presentation_trial.h,
// findings/37, 74).
//
// Where the expected values come from: the rule's description in that
// header (a marker without a count is one stopped run; copy back after two
// in a row; a normal close or enough pictures removes the marker).

#include "../../src/gs/native/presentation_trial.h"

#include <gtest/gtest.h>

namespace
{
    using ben10::native::PresentationTrial;

    struct PresentationTrialTest : testing::Test
    {
        std::string file = testing::TempDir() + "presentation-trial-test.txt";
        void SetUp() override { std::filesystem::remove(file); }
        void TearDown() override { std::filesystem::remove(file); }
        bool marker() const { return std::filesystem::exists(file); }
    };

    TEST_F(PresentationTrialTest, NoMarkerIsAllowed)
    {
        PresentationTrial trial(file);
        EXPECT_EQ(trial.stoppedRuns(), 0u);
        EXPECT_TRUE(trial.allowed());
        EXPECT_FALSE(trial.passed()); // nothing was running
    }

    TEST_F(PresentationTrialTest, ANormalCloseLeavesNoMarker)
    {
        PresentationTrial trial(file);
        trial.start();
        EXPECT_TRUE(marker());
        EXPECT_TRUE(trial.passed());
        EXPECT_FALSE(marker());
        EXPECT_FALSE(trial.passed()); // only once
    }

    TEST_F(PresentationTrialTest, TwoStoppedRunsInARowCopyBack)
    {
        PresentationTrial(file).start(); // stopped
        ASSERT_TRUE(PresentationTrial(file).allowed());
        PresentationTrial(file).start(); // stopped again
        PresentationTrial third(file);
        EXPECT_EQ(third.stoppedRuns(), 2u);
        EXPECT_FALSE(third.allowed());
        EXPECT_FALSE(third.passed()); // not tried: the marker stays
        EXPECT_TRUE(marker());
    }

    TEST_F(PresentationTrialTest, APassedRunStartsTheCountAgain)
    {
        PresentationTrial(file).start(); // stopped
        PresentationTrial second(file);
        second.start();
        EXPECT_TRUE(second.passed());
        PresentationTrial(file).start(); // stopped
        EXPECT_EQ(PresentationTrial(file).stoppedRuns(), 1u);
    }

    TEST_F(PresentationTrialTest, AnOldMarkerWithoutACountIsTriedOnceMore)
    {
        std::FILE *f = std::fopen(file.c_str(), "wb");
        ASSERT_NE(f, nullptr);
        std::fputs("Presentation from the GPU (findings/37) was being tried when the game stopped.\n", f);
        std::fclose(f);
        PresentationTrial trial(file);
        EXPECT_EQ(trial.stoppedRuns(), 1u);
        ASSERT_TRUE(trial.allowed());
        trial.start(); // stops again
        EXPECT_FALSE(PresentationTrial(file).allowed());
    }
}
