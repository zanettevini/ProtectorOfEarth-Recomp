// test_host_read_ahead.cpp: the read-ahead thread behind the emulated
// disc's reads (patch 0123, host_read_ahead.h, findings/76).
//
// Where the expected values come from: the rule in that header. read()
// gives exactly the file's bytes or says no, whatever was asked for before,
// in which order, and whatever happens to the file; the caller then reads
// the file itself. The file here is random bytes made by the test.

#include "../../thirdparty/PS2Recomp/ps2xRuntime/src/lib/host_read_ahead.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace
{
    constexpr uint64_t kBlock = HostReadAhead::kBlockSize;

    struct HostReadAheadTest : testing::Test
    {
        std::filesystem::path path =
            std::filesystem::path(testing::TempDir()) /
            (std::string("read-ahead-") + testing::UnitTest::GetInstance()->current_test_info()->name() + ".bin");
        std::vector<uint8_t> content;

        void SetUp() override
        {
            // 40 blocks (more than the cache holds) and a part of one.
            std::mt19937 random(1234u);
            content.resize(40u * kBlock + 5001u);
            for (uint8_t &byte : content)
                byte = static_cast<uint8_t>(random());
            std::ofstream(path, std::ios::binary)
                .write(reinterpret_cast<const char *>(content.data()), static_cast<std::streamsize>(content.size()));
        }
        void TearDown() override
        {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }

        void request(HostReadAhead &ahead, uint64_t offset, uint64_t size, uint64_t file = 1u)
        {
            ahead.request(file, path, content.size(), offset, size);
        }

        static void waitIdle(HostReadAhead &ahead)
        {
            for (int i = 0; i < 5000 && !ahead.idle(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ASSERT_TRUE(ahead.idle());
        }

        // The bytes given are the file's; returns whether any were given.
        bool readMatches(HostReadAhead &ahead, uint64_t offset, size_t size, uint64_t file = 1u)
        {
            std::vector<uint8_t> out(size, 0xEEu);
            if (!ahead.read(file, offset, out.data(), size))
                return false;
            EXPECT_LE(offset + size, content.size());
            EXPECT_TRUE(std::equal(out.begin(), out.end(), content.begin() + static_cast<std::ptrdiff_t>(offset)));
            return true;
        }
    };

    TEST_F(HostReadAheadTest, NothingIsThereWithoutARequest)
    {
        HostReadAhead ahead;
        EXPECT_FALSE(readMatches(ahead, 0u, 2048u));
        EXPECT_TRUE(ahead.idle());
    }

    TEST_F(HostReadAheadTest, ARequestedPartComesFromTheCache)
    {
        HostReadAhead ahead;
        request(ahead, 3u * kBlock + 4096u, 16384u);
        waitIdle(ahead);
        EXPECT_TRUE(readMatches(ahead, 3u * kBlock + 4096u, 16384u));
        EXPECT_TRUE(readMatches(ahead, 3u * kBlock, 2048u));  // back: the whole block is loaded
        EXPECT_FALSE(readMatches(ahead, 4u * kBlock, 2048u)); // the next one was not asked for
        EXPECT_FALSE(readMatches(ahead, 4u * kBlock - 2048u, 4096u));
        EXPECT_FALSE(readMatches(ahead, 3u * kBlock, 2048u, 2u)); // another file
    }

    TEST_F(HostReadAheadTest, AReadAcrossTwoBlocks)
    {
        HostReadAhead ahead;
        request(ahead, 5u * kBlock - 8192u, 16384u);
        waitIdle(ahead);
        EXPECT_TRUE(readMatches(ahead, 5u * kBlock - 8192u, 16384u));
    }

    TEST_F(HostReadAheadTest, TheEndOfTheFileIsLeftToTheCaller)
    {
        HostReadAhead ahead;
        const uint64_t size = content.size();
        request(ahead, size - 3000u, 1u << 20); // past the end: cut
        request(ahead, size, 4096u);            // outside
        request(ahead, 0u, 0u);
        waitIdle(ahead);
        EXPECT_TRUE(readMatches(ahead, size - 3000u, 3000u));
        EXPECT_FALSE(readMatches(ahead, size - 3000u, 3001u)); // a short read: not from here
        EXPECT_FALSE(readMatches(ahead, size, 1u));
        EXPECT_FALSE(readMatches(ahead, size + 10u * kBlock, 1u));
    }

    TEST_F(HostReadAheadTest, AForgottenFileIsGone)
    {
        HostReadAhead ahead;
        request(ahead, 0u, 2u * kBlock);
        ahead.forget(1u); // queued, loading or loaded
        waitIdle(ahead);
        EXPECT_FALSE(readMatches(ahead, 0u, 2048u));
        request(ahead, 0u, 2048u, 2u); // the number of the next file opened
        waitIdle(ahead);
        EXPECT_TRUE(readMatches(ahead, 0u, 2048u, 2u));
    }

    TEST_F(HostReadAheadTest, AFileThatWentAwayGivesNothing)
    {
        std::filesystem::remove(path);
        HostReadAhead ahead;
        request(ahead, 0u, 2048u);
        waitIdle(ahead);
        EXPECT_FALSE(readMatches(ahead, 0u, 2048u));
        request(ahead, 0u, 2048u); // not tried again
        EXPECT_TRUE(ahead.idle());
    }

    TEST_F(HostReadAheadTest, AFileOfAnotherSizeGivesNothing)
    {
        std::filesystem::resize_file(path, content.size() - 1u);
        HostReadAhead ahead;
        request(ahead, 0u, 2048u);
        waitIdle(ahead);
        EXPECT_FALSE(readMatches(ahead, 0u, 2048u));
    }

    TEST_F(HostReadAheadTest, AFileCutShortLaterGivesNothingPastTheCut)
    {
        HostReadAhead ahead;
        request(ahead, 0u, 2048u);
        waitIdle(ahead);
        std::filesystem::resize_file(path, 2u * kBlock + 100u);
        request(ahead, 2u * kBlock, 2048u); // a short load: not kept
        waitIdle(ahead);
        EXPECT_FALSE(readMatches(ahead, 2u * kBlock, 2048u));
    }

    TEST_F(HostReadAheadTest, EndsWithLoadsQueuedAndRunning)
    {
        for (int i = 0; i < 50; ++i)
        {
            HostReadAhead ahead;
            for (uint64_t block = 0; block < 30u; ++block)
                request(ahead, block * kBlock, kBlock);
            if (i % 2 == 0)
                std::this_thread::sleep_for(std::chrono::microseconds(100 * i));
        }
    }

    // Random requests and reads, reads without a request, several streams
    // and more parts than fit in the cache.
    TEST_F(HostReadAheadTest, RandomSequencesGiveTheFilesBytes)
    {
        for (unsigned seed = 1; seed <= 20; ++seed)
        {
            HostReadAhead ahead;
            std::mt19937 random(seed);
            const auto below = [&random](uint64_t n) { return static_cast<uint64_t>(random()) % n; };
            uint64_t position[4] = {0u, 9u * kBlock, 20u * kBlock + 2048u, 33u * kBlock};
            for (int step = 0; step < 600; ++step)
            {
                uint64_t &at = position[below(4u)];
                if (below(20u) == 0u)
                    at = below(content.size() / 2048u) * 2048u; // a seek, back or forward
                const size_t size = static_cast<size_t>(1u + below(8u)) * 2048u;
                if (below(4u) != 0u)
                    request(ahead, at, size);
                if (below(3u) == 0u)
                    std::this_thread::yield();
                (void)readMatches(ahead, at, size); // given or not: it depends on the helper's speed
                at += size;
                if (at >= content.size())
                    at = 0u;
                request(ahead, at, 32768u);
                if (below(50u) == 0u && at + 2048u <= content.size())
                {
                    // With time to load, what was asked for is there.
                    // (Asked again: a request finds no room while the helper
                    // is far behind.)
                    waitIdle(ahead);
                    request(ahead, at, 2048u);
                    waitIdle(ahead);
                    EXPECT_TRUE(readMatches(ahead, at, 2048u));
                }
                if (below(100u) == 0u)
                    ahead.forget(1u);
            }
        }
    }
}
