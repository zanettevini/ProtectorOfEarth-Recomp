// test_draw_source.cpp: each mesh's address reaches whoever draws its triangles (findings/85, patch 0129).
//
// A VIF1 chain like the game's: the frame's own list with a matrix, then a
// call to a packet that stays in memory (data for VU1, MSCAL, a RET tag),
// twice; then data written into the list itself, also right after a called
// table; then a packet by REF, which may be written anew as well. VU1 is
// played by a callback that kicks one GIF packet for each run.

#include "ps2_runtime.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/ps2_draw_source.h"

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <vector>

namespace
{
    constexpr uint32_t kList = 0x00300000u, kMeshA = 0x00800000u, kMeshB = 0x00810000u, kMeshC = 0x00820000u, kTable = 0x00830000u;

    struct Writer
    {
        uint8_t *ram;
        uint32_t at;

        void word(uint32_t value)
        {
            std::memcpy(ram + at, &value, 4);
            at += 4;
        }
        // A DMA tag and the two VIFcodes beside it.
        void tag(uint32_t id, uint32_t qwc, uint32_t address, uint32_t code0 = 0, uint32_t code1 = 0)
        {
            word((id << 28) | qwc);
            word(address);
            word(code0);
            word(code1);
        }
        void quad(uint32_t value = 0)
        {
            for (int i = 0; i < 4; ++i)
                word(value);
        }
    };

    constexpr uint32_t unpack(uint32_t count, uint32_t to) { return 0x6C000000u | (count << 16) | to; }
    constexpr uint32_t kMscal = 0x14000000u;
    constexpr uint32_t kCnt = 1, kRef = 3, kCall = 5, kRet = 6, kEnd = 7;

    // Data for VU1, then the program's start; `where` the UNPACK is.
    uint32_t mesh(uint8_t *ram, uint32_t address)
    {
        Writer w{ram, address};
        w.tag(kCnt, 2, 0, 0, unpack(2, 0x10));
        w.quad(1);
        w.quad(2);
        w.tag(kRet, 0, 0, kMscal, 0);
        return address + 12u;
    }

    // A strip of `vertices` vertices: PACKED, XYZ2 only.
    std::vector<uint8_t> strip(uint32_t vertices)
    {
        std::vector<uint8_t> packet(16u + vertices * 16u, 0);
        const uint64_t low = uint64_t(vertices) | (1ull << 15) | (1ull << 46) | (uint64_t(4u) << 47) | (1ull << 60), high = 5u;
        std::memcpy(packet.data(), &low, 8);
        std::memcpy(packet.data() + 8, &high, 8);
        return packet;
    }

    struct Seen
    {
        uint32_t source, kick, vertex, packet;
    };

    std::vector<Seen> play(bool async, bool wanted)
    {
        auto memory = std::make_unique<PS2Memory>();
        EXPECT_TRUE(memory->initialize());
        uint8_t *ram = memory->getRDRAM();
        mesh(ram, kMeshA);
        mesh(ram, kMeshB);
        {
            Writer w{ram, kMeshC}; // by REF: its own VIFcodes, no tags
            w.word(0);
            w.word(0);
            w.word(0);
            w.word(unpack(1, 0x10));
            w.quad(3);
            w.word(kMscal);
            w.word(0);
            w.word(0);
            w.word(0);
        }
        {
            Writer w{ram, kTable}; // data without a run
            w.tag(kRet, 1, 0, 0, unpack(1, 0x20));
            w.quad(4);
        }
        Writer list{ram, kList};
        for (const uint32_t called : {kMeshA, kMeshB, kMeshA})
        {
            list.tag(kCnt, 1, 0, 0, unpack(1, 0x0)); // the object's matrix
            list.quad(9);
            list.tag(kCall, 0, called);
        }
        list.tag(kCnt, 1, 0, 0, unpack(1, 0x10)); // particles: written anew each frame
        list.quad(7);
        list.tag(kCnt, 0, 0, kMscal, 0);
        list.tag(kCall, 0, kTable);
        list.tag(kCnt, 1, 0, 0, unpack(1, 0x10));
        list.quad(7);
        list.tag(kCnt, 0, 0, kMscal, 0);
        list.tag(kRef, 3, kMeshC);
        list.tag(kEnd, 0, 0);

        std::vector<Seen> seen;
        std::vector<uint8_t> vram(4u << 20);
        GS gs;
        gs.init(vram.data(), uint32_t(vram.size()), &memory->gs());
        GifArbiter arbiter([&](const uint8_t *data, uint32_t size) {
            EXPECT_EQ(size, 16u + 5u * 16u); // nothing of the source in the packet
            gs.processGIFPacket(data, size);
            const auto &now = ps2_draw_source::tl;
            seen.push_back({uint32_t(now.packet >> 32), uint32_t(now.packet), now.vertex, now.packets});
        });
        memory->setGifArbiter(&arbiter);
        const std::vector<uint8_t> packet = strip(5);
        int runs = 0;
        memory->setVu1MscalCallback([&](uint32_t, uint32_t, uint32_t) {
            // The first run makes two packets.
            for (int kick = 0; kick < (runs == 0 ? 2 : 1); ++kick)
            {
                ps2_draw_source::onKick();
                memory->submitGifPacket(GifPathId::Path1, packet.data(), uint32_t(packet.size()), false);
            }
            ++runs;
        });
        ps2_draw_source::g_wanted = wanted;
        if (async)
            memory->setAsyncVif1(true, 0);
        memory->writeIORegister(0x1000E000u, 1u);
        memory->writeIORegister(0x10009030u, kList);
        memory->writeIORegister(0x10009020u, 0u);
        memory->writeIORegister(0x10009000u, 0x145u); // chain, tags to VIF1, start
        if (async)
            memory->setAsyncVif1(false, 0);
        ps2_draw_source::g_wanted = false;
        EXPECT_EQ(runs, 6);
        return seen;
    }
}

TEST(DrawSource, AMeshHasItsAddressAndTheFramesOwnDataNone)
{
    for (const bool async : {false, true})
    {
        const std::vector<Seen> seen = play(async, true);
        ASSERT_EQ(seen.size(), 7u);
        const uint32_t sources[] = {kMeshA + 12u, kMeshA + 12u, kMeshB + 12u, kMeshA + 12u, 0u, 0u, 0u};
        const uint32_t kicks[] = {1, 2, 1, 1, 0, 0, 0};
        for (size_t i = 0; i < seen.size(); ++i)
        {
            EXPECT_EQ(seen[i].source, sources[i]) << "packet " << i << (async ? ", on the worker" : "");
            EXPECT_EQ(seen[i].kick, kicks[i]) << "packet " << i;
            EXPECT_EQ(seen[i].vertex, 5u);
            if (i > 0)
                EXPECT_EQ(seen[i].packet, seen[i - 1u].packet + 1u);
        }
    }
}

TEST(DrawSource, NothingIsNotedUnlessWanted)
{
    for (const Seen &packet : play(false, false))
        EXPECT_EQ(packet.source, 0u);
}
