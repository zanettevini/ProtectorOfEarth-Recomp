// test_spu2_model.cpp: the port's SPU2 model (src/audio/spu2, decision D18
// step 1, findings/23).
//
// Where the expected values come from
//   - ADPCM: the decoding rule of psx-spx "SPU ADPCM Samples" (a nibble is
//     the top 4 bits of a 16-bit value shifted right by the block's shift,
//     plus the filter's prediction (f0 * prev1 + f1 * prev2 + 32) >> 6 with
//     filter 1 = (60, 0)), worked out by hand below.
//   - Interpolation table: the first and last entries of the hardware table
//     as printed in psx-spx "SPU Pitch / Gaussian interpolation" (gauss[000h]
//     = -001h, gauss[1F8h] = 5997h, gauss[1FFh] = 59B3h), and its layout
//     (out = gauss[0FFh-i]*oldest + gauss[1FFh-i]*older + gauss[100h+i]*old +
//     gauss[000h+i]*new).
//   - Envelope and volume slides: the step rule of psx-spx "SPU ADSR
//     Generator" (counter += 0x8000 >> max(0, shift-11); level += step <<
//     max(0, 11-shift) when the counter wraps; step 7-n up, -8 down).
//   - Loop flags, ENDX, key on/off: psx-spx "SPU Voice Flags" and PCSX2's
//     Mixer.cpp/spu2sys.cpp behaviour (ENDX cleared by key on, set when a
//     block with the loop-end flag is left; loop end without repeat stops
//     the voice).
// These tests do not need the game.

#include <gtest/gtest.h>

#include "audio/spu2/spu2_model.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace ben10::audio::spu2;

namespace
{
    // One ADPCM block: header (shift | filter << 4), flags, 28 nibbles all equal.
    std::array<uint8_t, 16> block(int shift, int filter, uint8_t flags, uint8_t nibble)
    {
        std::array<uint8_t, 16> b{};
        b[0] = static_cast<uint8_t>((shift & 0x0F) | ((filter & 7) << 4));
        b[1] = flags;
        for (int i = 2; i < 16; ++i)
            b[i] = static_cast<uint8_t>((nibble & 0x0F) | ((nibble & 0x0F) << 4));
        return b;
    }

    // A model with core 1, voice 0 set up to play from 0x10000 at full
    // volume: fastest attack, sustain held at the top, fastest release.
    std::unique_ptr<Model> playingModel(uint16_t pitch = 0x1000)
    {
        auto m = std::make_unique<Model>();
        m->setCoreParam(1, CoreParam::MvolL, 0x3FFF);
        m->setCoreParam(1, CoreParam::MvolR, 0x3FFF);
        m->setVoiceParam(1, 0, VoiceParam::VolL, 0x3FFF);
        m->setVoiceParam(1, 0, VoiceParam::VolR, 0x3FFF);
        m->setVoiceParam(1, 0, VoiceParam::Pitch, pitch);
        // ADSR1: linear attack shift 0 step 0 (+7 << 11 per tick), sustain
        // level 15 (0x8000), decay shift 15. The decay checks its target
        // after its step; at shift 15 the first step waits 16 ticks, so the
        // envelope moves to sustain at 0x7FFF (at shift 0 the first decay
        // step would halve the level before the check, as in PCSX2).
        m->setVoiceParam(1, 0, VoiceParam::Adsr1, 0x00FF);
        // ADSR2: sustain linear increase at the slowest rate (shift 31, step
        // 3: no movement), linear release shift 0.
        m->setVoiceParam(1, 0, VoiceParam::Adsr2, 0x1FC0);
        m->setVoiceAddr(1, 0, VoiceAddr::Ssa, 0x10000);
        return m;
    }

    std::vector<int16_t> run(Model &m, size_t frames)
    {
        std::vector<int16_t> out(frames * 2);
        m.mix(out.data(), frames);
        return out;
    }
}

TEST(Spu2Adpcm, FilterZeroIsTheShiftedNibble)
{
    // Nibble 1 at shift 0 = 0x1000; nibble 0xF = -0x1000; shift 4 of nibble 7 = 0x700.
    int32_t p1 = 0, p2 = 0;
    int16_t out[28];
    auto b = block(0, 0, 0, 0x1);
    decodeAdpcmBlock(b.data(), out, p1, p2);
    EXPECT_EQ(out[0], 0x1000);
    EXPECT_EQ(out[27], 0x1000);

    b = block(0, 0, 0, 0xF);
    decodeAdpcmBlock(b.data(), out, p1, p2);
    EXPECT_EQ(out[0], -0x1000);

    b = block(4, 0, 0, 0x7);
    decodeAdpcmBlock(b.data(), out, p1, p2);
    EXPECT_EQ(out[5], 0x700);
}

TEST(Spu2Adpcm, FilterOnePredictsFromThePreviousSample)
{
    // Zero nibbles, filter 1 (60/64), previous sample 1000:
    // (60 * 1000 + 32) >> 6 = 938, then (60 * 938 + 32) >> 6 = 879.
    int32_t p1 = 1000, p2 = 0;
    int16_t out[28];
    auto b = block(0, 1, 0, 0x0);
    decodeAdpcmBlock(b.data(), out, p1, p2);
    EXPECT_EQ(out[0], 938);
    EXPECT_EQ(out[1], 879);
    EXPECT_EQ(p1, out[27]);
    EXPECT_EQ(p2, out[26]);
}

TEST(Spu2Gauss, MatchesTheHardwareTableEnds)
{
    const auto &g = gaussTable();
    // Row i = {gauss[0FFh-i], gauss[1FFh-i], gauss[100h+i], gauss[000h+i]}.
    EXPECT_EQ(g[0][1], 0x59B3); // gauss[1FFh]
    EXPECT_EQ(g[7][1], 0x5997); // gauss[1F8h]
    EXPECT_EQ(g[0][3], -1);     // gauss[000h]
    EXPECT_EQ(g[255][2], 0x59B3); // gauss[1FFh] again, from the other side
    for (const auto &row : g)
    {
        const int sum = row[0] + row[1] + row[2] + row[3];
        EXPECT_NEAR(sum, 0x7F80, 2);
    }
}

TEST(Spu2Envelope, LinearAttackAndRelease)
{
    Envelope e;
    // Attack shift 11, step 0: +7 every tick.
    e.adsr1 = static_cast<uint16_t>((11 << 10) | 0x000F);
    e.adsr2 = 11; // release linear, shift 11: -8 every tick
    e.keyOn();
    for (int i = 0; i < 100; ++i)
        ASSERT_TRUE(e.tick());
    EXPECT_EQ(e.level, 700);
    EXPECT_EQ(e.phase, Envelope::Phase::Attack);

    e.keyOff();
    EXPECT_EQ(e.phase, Envelope::Phase::Release);
    // 700 / 8 = 87.5: 87 ticks leave 4, the 88th reaches 0 and stops.
    for (int i = 0; i < 87; ++i)
        ASSERT_TRUE(e.tick());
    EXPECT_EQ(e.level, 4);
    EXPECT_FALSE(e.tick());
    EXPECT_EQ(e.phase, Envelope::Phase::Stopped);
    EXPECT_EQ(e.level, 0);
}

TEST(Spu2Envelope, FastAttackThenDecayToSustain)
{
    Envelope e;
    // Attack shift 0 step 0: +0x3800 per tick, top after 3 ticks.
    // Decay shift 0 (exponential), sustain level 7: down to 0x4000.
    e.adsr1 = 0x0007;
    e.adsr2 = 0x1FC0; // sustain held
    e.keyOn();
    EXPECT_TRUE(e.tick());
    EXPECT_EQ(e.level, 0x3800);
    EXPECT_TRUE(e.tick());
    EXPECT_TRUE(e.tick());
    EXPECT_EQ(e.level, 0x7FFF);
    EXPECT_EQ(e.phase, Envelope::Phase::Decay);
    // Exponential decay at shift 0: step (-8 << 11) * level / 0x8000.
    EXPECT_TRUE(e.tick());
    EXPECT_EQ(e.level, 0x7FFF - 0x4000);
    EXPECT_EQ(e.phase, Envelope::Phase::Sustain);
    for (int i = 0; i < 1000; ++i)
        EXPECT_TRUE(e.tick());
    EXPECT_EQ(e.level, 0x3FFF);
}

TEST(Spu2Volume, FixedAndSliding)
{
    VolumeSlide v;
    v.write(0x3FFF); // fixed: value = reg << 1
    EXPECT_EQ(v.value, 0x7FFE);
    v.write(0x4000); // bit 14 set, still fixed: negative
    EXPECT_EQ(v.value, -0x8000);

    VolumeSlide s;
    s.write(0x0000);
    // Slide: linear increase, shift 11 (bits 2-6), step 0: +7 per tick.
    s.write(static_cast<uint16_t>(0x8000 | (11 << 2)));
    for (int i = 0; i < 10; ++i)
        s.tick();
    EXPECT_EQ(s.value, 70);
}

TEST(Spu2Voice, PlaysAndStopsAtLoopEndWithoutRepeat)
{
    auto m = playingModel();
    auto b0 = block(0, 0, 0x00, 0x1);
    auto b1 = block(0, 0, 0x01, 0x1); // loop end, no repeat
    m->writeRam(0x10000, b0.data(), 16);
    m->writeRam(0x10010, b1.data(), 16);
    EXPECT_EQ(m->getSwitch(1, Switch::Endx), kVoiceMask); // all set after reset
    m->setSwitch(1, Switch::Kon, 1u);
    EXPECT_EQ(m->getSwitch(1, Switch::Endx) & 1u, 0u); // key on clears it

    auto out = run(*m, 20);
    // Steady 0x1000 samples through the interpolation (weights add to 0x7F80),
    // the envelope (0x7FFF after 3 ticks), voice and master volume (0x7FFE).
    EXPECT_GT(out[2 * 10], 4000);
    EXPECT_LE(out[2 * 10], 4096);
    EXPECT_EQ(out[2 * 10], out[2 * 10 + 1]);

    run(*m, 60); // 56 samples in all
    EXPECT_EQ(m->getSwitch(1, Switch::Endx) & 1u, 1u);
    EXPECT_EQ(m->core(1).voices[0].env.phase, Envelope::Phase::Stopped);
    out = run(*m, 4);
    EXPECT_EQ(out[0], 0);
}

TEST(Spu2Voice, RepeatsFromTheLoopStartFlag)
{
    auto m = playingModel();
    auto b0 = block(0, 0, 0x04, 0x1); // loop start
    auto b1 = block(0, 0, 0x03, 0x1); // loop end + repeat
    m->writeRam(0x10000, b0.data(), 16);
    m->writeRam(0x10010, b1.data(), 16);
    m->setSwitch(1, Switch::Kon, 1u);
    run(*m, 1000);
    EXPECT_NE(m->core(1).voices[0].env.phase, Envelope::Phase::Stopped);
    EXPECT_EQ(m->getSwitch(1, Switch::Endx) & 1u, 1u);
    EXPECT_EQ(m->voiceAddr(1, 0, VoiceAddr::Lsax), 0x10000u);
    const uint32_t nax = m->voiceAddr(1, 0, VoiceAddr::Nax);
    EXPECT_GE(nax, 0x10000u);
    EXPECT_LT(nax, 0x10020u);
}

TEST(Spu2Voice, WrittenLoopAddressWinsOverTheFlag)
{
    auto m = playingModel();
    auto b0 = block(0, 0, 0x04, 0x1);
    auto b1 = block(0, 0, 0x03, 0x1);
    auto b2 = block(0, 0, 0x03, 0x1); // loops on itself once reached
    m->writeRam(0x10000, b0.data(), 16);
    m->writeRam(0x10010, b1.data(), 16);
    m->writeRam(0x20000, b2.data(), 16);
    m->setSwitch(1, Switch::Kon, 1u);
    m->setVoiceAddr(1, 0, VoiceAddr::Lsax, 0x20000);
    run(*m, 200);
    EXPECT_EQ(m->voiceAddr(1, 0, VoiceAddr::Lsax), 0x20000u);
    EXPECT_EQ(m->voiceAddr(1, 0, VoiceAddr::Nax) & ~0x0Fu, 0x20000u);
}

TEST(Spu2Voice, KeyOffReleasesAndStops)
{
    auto m = playingModel();
    auto b0 = block(0, 0, 0x07, 0x1); // a one-block loop
    m->writeRam(0x10000, b0.data(), 16);
    m->setSwitch(1, Switch::Kon, 1u);
    run(*m, 10);
    m->setSwitch(1, Switch::Koff, 1u);
    EXPECT_EQ(m->core(1).voices[0].env.phase, Envelope::Phase::Release);
    // Release shift 0: exponential off, step -8 << 11 = -0x4000 per tick.
    run(*m, 3);
    EXPECT_EQ(m->core(1).voices[0].env.phase, Envelope::Phase::Stopped);
}

TEST(Spu2Voice, DoublePitchUsesTheSamplesTwiceAsFast)
{
    auto measure = [](uint16_t pitch) {
        auto m = playingModel(pitch);
        auto b0 = block(0, 0, 0x00, 0x1);
        auto b1 = block(0, 0, 0x00, 0x1);
        auto b2 = block(0, 0, 0x01, 0x1);
        m->writeRam(0x10000, b0.data(), 16);
        m->writeRam(0x10010, b1.data(), 16);
        m->writeRam(0x10020, b2.data(), 16);
        m->setSwitch(1, Switch::Kon, 1u);
        int frames = 0;
        while ((m->getSwitch(1, Switch::Endx) & 1u) == 0u && frames < 1000)
        {
            run(*m, 1);
            ++frames;
        }
        return frames;
    };
    const int normal = measure(0x1000);
    const int doubled = measure(0x2000);
    // 84 samples, 4 of them read ahead at key on.
    EXPECT_EQ(normal, 81);
    EXPECT_EQ(doubled, 41);
}

TEST(Spu2Mix, CoreZeroReachesTheOutputThroughCoreOne)
{
    auto m = std::make_unique<Model>();
    // Core 0 voice 3 plays; core 0 master volume on; core 1 takes core 0
    // as its external input (MMIX 0x00C) and has its own master volume.
    m->setCoreParam(0, CoreParam::MvolL, 0x3FFF);
    m->setCoreParam(0, CoreParam::MvolR, 0x3FFF);
    m->setCoreParam(1, CoreParam::MvolL, 0x3FFF);
    m->setCoreParam(1, CoreParam::MvolR, 0x3FFF);
    m->setCoreParam(1, CoreParam::Mmix, 0x0FFC);
    m->setVoiceParam(0, 3, VoiceParam::VolL, 0x3FFF);
    m->setVoiceParam(0, 3, VoiceParam::VolR, 0x0000); // left only
    m->setVoiceParam(0, 3, VoiceParam::Pitch, 0x1000);
    m->setVoiceParam(0, 3, VoiceParam::Adsr1, 0x00FF);
    m->setVoiceParam(0, 3, VoiceParam::Adsr2, 0x1FC0);
    m->setVoiceAddr(0, 3, VoiceAddr::Ssa, 0x8000);
    auto b0 = block(0, 0, 0x07, 0x1);
    m->writeRam(0x8000, b0.data(), 16);
    m->setSwitch(0, Switch::Kon, 1u << 3);
    auto out = run(*m, 10);
    EXPECT_GT(out[2 * 9], 3900);
    EXPECT_EQ(out[2 * 9 + 1], 0);

    // Without the external input in core 1's MMIX, nothing comes out.
    m->setCoreParam(1, CoreParam::Mmix, 0x0FF0);
    out = run(*m, 2);
    EXPECT_EQ(out[2], 0);
}

// ---------------------------------------------------------------- reverb
//
// Expected behaviour from PCSX2's Reverb.cpp and psx-spx "SPU Reverb
// Formula": the effect area is only written while ATTR bit 7 is set, an
// empty area (start >= end) gives no output, and with only the same-side
// reflection and one comb tap the reverb is a delay line on its own side.
namespace
{
    // Core 1: one voice (voice 0) on the left only, sent to the wet mix only
    // (VMIXL/VMIXR off), reverb output at full EVOL, master volume on.
    std::unique_ptr<Model> reverbModel(bool effectsOn)
    {
        auto m = playingModel();
        m->setVoiceParam(1, 0, VoiceParam::VolR, 0x0000);
        m->setSwitch(1, Switch::VmixL, 0u);
        m->setSwitch(1, Switch::VmixR, 0u);
        m->setCoreParam(1, CoreParam::EvolL, 0x7FFF);
        m->setCoreParam(1, CoreParam::EvolR, 0x7FFF);
        // Effect area: 0x1F0000-0x1FFFFF (words 0xF8000-0xFFFFF).
        m->setEffectStart(1, 0x1F0000);
        m->setEffectEnd(1, 0x1FFFFF);
        ReverbRegs r;
        r.inCoefL = r.inCoefR = 0x7FFF;
        r.iirVol = 0x7FFF;
        // Each side writes its input at its own offset and reads it back
        // 2 * 100 ticks later (the position moves one word every 2 ticks).
        // The regions are far apart, so that within the test's 550 ticks
        // (275 words of movement) no side reads what the other wrote.
        r.sameLDst = 400;
        r.comb1LSrc = 300;
        r.sameRDst = 5000;
        r.comb1RSrc = 4900;
        r.comb1Vol = 0x7FFF;
        r.apf1Size = r.apf2Size = 1;      // the all-pass stages as short delays
        r.apf1LDst = 2000; r.apf2LDst = 2500;
        r.apf1RDst = 8000; r.apf2RDst = 8500;
        m->setReverb(1, r);
        m->setCoreAttr(1, effectsOn ? 0x0080 : 0x0000);
        auto b0 = block(0, 0, 0x07, 0x1); // a one-block loop of 0x1000
        m->writeRam(0x10000, b0.data(), 16);
        return m;
    }

    bool areaIsZero(const Model &m)
    {
        for (uint32_t a = 0x1F0000; a < 0x200000; ++a)
            if (m.ram()[a] != 0)
                return false;
        return true;
    }
}

TEST(Spu2Reverb, DelayedEchoOnItsOwnSide)
{
    auto m = reverbModel(true);
    m->setSwitch(1, Switch::Kon, 1u);
    auto out = run(*m, 150);
    // Nothing dry, and the echo needs 200 ticks: still silent.
    for (size_t i = 0; i < out.size(); ++i)
        ASSERT_EQ(out[i], 0) << "sample " << i / 2;
    out = run(*m, 400);
    int32_t peakL = 0, peakR = 0;
    for (size_t f = 0; f < 400; ++f)
    {
        peakL = std::max<int32_t>(peakL, std::abs(out[2 * f]));
        peakR = std::max<int32_t>(peakR, std::abs(out[2 * f + 1]));
    }
    EXPECT_GT(peakL, 1000);
    EXPECT_EQ(peakR, 0);
    EXPECT_FALSE(areaIsZero(*m));
}

TEST(Spu2Reverb, EffectsOffNeverWriteTheArea)
{
    auto m = reverbModel(false);
    m->setSwitch(1, Switch::Kon, 1u);
    auto out = run(*m, 600);
    EXPECT_TRUE(areaIsZero(*m));
    for (int16_t s : out)
        ASSERT_EQ(s, 0);
}

TEST(Spu2Reverb, EmptyAreaGivesNoOutput)
{
    auto m = reverbModel(true);
    m->setEffectStart(1, 0x1FFFFE); // start word above the end word's base: start >= end
    m->setEffectEnd(1, 0x000000);
    m->setSwitch(1, Switch::Kon, 1u);
    auto out = run(*m, 600);
    for (int16_t s : out)
        ASSERT_EQ(s, 0);
}

// ---------------------------------------------------------------- PCM input
//
// The cores' PCM input (sceSdBlockTrans, findings/25): one queued stereo
// frame per tick, scaled by BVOL, sent to the dry mix by MMIX bits 0x80
// (left) and 0x40 (right) (PCSX2 spu2sys.cpp REG_P_MMIX), then by the
// master volume. Expected values: 1000 * 0x7FFF >> 15 = 999 (BVOL), then
// 999 * 0x7FFE >> 15 = 998 (MVOL 0x3FFF is the fixed volume 0x7FFE).
TEST(Spu2Input, QueuedFramesPlayThroughBvolAndTheMmixGates)
{
    auto m = std::make_unique<Model>();
    m->setCoreParam(1, CoreParam::MvolL, 0x3FFF);
    m->setCoreParam(1, CoreParam::MvolR, 0x3FFF);
    m->setCoreParam(1, CoreParam::BvolL, 0x7FFF);
    m->setCoreParam(1, CoreParam::BvolR, 0x7FFF);
    m->setCoreParam(1, CoreParam::Mmix, 0x0080); // input to dry left only

    const int16_t left[3] = {1000, 1000, 1000};
    const int16_t right[3] = {2000, 2000, 2000};
    ASSERT_EQ(m->pushInput(1, left, right, 3), 3u);
    EXPECT_EQ(m->inputQueued(1), 3u);

    auto out = run(*m, 1);
    EXPECT_EQ(out[0], 998);
    EXPECT_EQ(out[1], 0); // the right gate is closed
    EXPECT_EQ(m->inputQueued(1), 2u);

    m->setCoreParam(1, CoreParam::Mmix, 0x00C0); // both sides
    out = run(*m, 1);
    EXPECT_EQ(out[0], 998);
    EXPECT_EQ(out[1], 1998); // 2000 * 0x7FFF >> 15 = 1999, * 0x7FFE >> 15 = 1998

    // BVOL 0 silences the input; the frame is still used up.
    m->setCoreParam(1, CoreParam::BvolL, 0);
    m->setCoreParam(1, CoreParam::BvolR, 0);
    out = run(*m, 1);
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(m->inputQueued(1), 0u);

    // An empty queue plays silence.
    m->setCoreParam(1, CoreParam::BvolL, 0x7FFF);
    out = run(*m, 2);
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[2], 0);
}

TEST(Spu2Input, QueueHoldsAtMostItsCapacity)
{
    auto m = std::make_unique<Model>();
    std::vector<int16_t> zeros(kInputCapacity + 10, 0);
    EXPECT_EQ(m->pushInput(0, zeros.data(), zeros.data(), zeros.size()), kInputCapacity);
    m->clearInput(0);
    EXPECT_EQ(m->inputQueued(0), 0u);
}
