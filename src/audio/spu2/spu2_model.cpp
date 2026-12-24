// spu2_model.cpp: the SPU2 model (see spu2_model.h for what and why).
//
// Per output sample (one 48 kHz tick), for each core and each voice:
//   1. the voice's volume slides step (VolumeSlide::tick);
//   2. a playing voice takes its interpolated sample (or the core's noise),
//      the envelope steps, the sample is scaled by the envelope, then by the
//      left/right volumes;
//   3. the pitch (optionally modulated by the previous voice's output) moves
//      the voice's position; every whole step consumes one source sample,
//      decoding the next ADPCM block when one is used up and following the
//      block's loop flags.
// A stopped voice with fixed volumes has none of that to do and is left out
// for the whole mix() call (gatherVoices, findings/72).
// Then the voices are summed into each core's dry and wet mixes (the VMIX
// switches), each core's wet mix goes through its reverb (reverbTick) and
// comes back scaled by EVOL, core 0's output goes through its master volume
// into core 1's external input (AVOL), and core 1's output through its
// master volume is the chip's output.
//
// ADPCM block (16 bytes, psx-spx "SPU ADPCM Samples"):
//   byte 0: bits 0-3 shift, bits 4-6 filter (0-4)
//   byte 1: flags: bit 0 loop end (jump to the loop address after this
//           block, set ENDX), bit 1 repeat (with bit 0: keep playing from
//           the loop address; without it the voice stops), bit 2 loop start
//           (this block becomes the loop address, unless LSAX was written)
//   bytes 2-15: 28 4-bit samples, low nibble first.

#include "spu2_model.h"

#include <algorithm>
#include <cstring>

namespace ben10::audio::spu2
{
    namespace
    {
        // The ADPCM prediction filters (psx-spx): sample += (f0 * prev1 + f1 * prev2 + 32) >> 6.
        constexpr int32_t kFilters[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

        int32_t clamp16(int32_t value)
        {
            return std::clamp<int32_t>(value, -0x8000, 0x7FFF);
        }

        int32_t applyVolume(int32_t sample, int32_t volume)
        {
            return (sample * volume) >> 15;
        }

        // One step of the envelope/volume rule shared by ADSR and volume
        // slides (psx-spx "SPU ADSR Generator"; PCSX2 ADSR.cpp):
        //   counter += 0x8000 >> max(0, shift - 11), at least 1
        //   when the counter reaches 0x8000: level += step << max(0, 11 - shift)
        //   exponential increase above 0x6000 is 4 times slower;
        //   exponential decrease scales the step by the level.
        struct Rate
        {
            bool decrease;
            bool exponential;
            int shift; // 0..31
            int step;  // +7..+4 for increases, -8..-5 for decreases
        };

        uint32_t counterStep(const Rate &rate, int32_t level)
        {
            uint32_t inc = 0x8000u >> std::max(0, rate.shift - 11);
            if (rate.exponential && !rate.decrease && level > 0x6000)
                inc >>= 2;
            return inc;
        }

        // How much each noise clock step (ATTR bits 8-9) adds; the last entry
        // is the wrap (PCSX2 Mixer.cpp UpdateNoise).
        constexpr uint16_t kNoiseFreqAdd[5] = {0, 84, 140, 180, 210};

        // Reverb resampling (PCSX2 ReverbResample.cpp): the reverb runs at
        // half rate, left on even ticks and right on odd ones. Its input goes
        // through a 39-tap half-band low-pass first; its output (one channel
        // per tick, the other 0) through the same filter at twice the gain.
        constexpr int kReverbTaps = 39;
        constexpr int16_t kReverbDownCoefs[kReverbTaps] = {
            -1, 0, 2, 0, -10, 0, 35, 0, -103, 0, 266, 0, -616, 0, 1332, 0, -2960, 0, 10246,
            16384,
            10246, 0, -2960, 0, 1332, 0, -616, 0, 266, 0, -103, 0, 35, 0, -10, 0, 2, 0, -1};

        int32_t mul15(int64_t a, int64_t b)
        {
            return static_cast<int32_t>((a * b) >> 15);
        }

        int32_t levelStep(const Rate &rate, int32_t level)
        {
            int32_t inc = rate.step * (1 << std::max(0, 11 - rate.shift));
            if (rate.exponential && rate.decrease)
                inc = static_cast<int16_t>((inc * level) >> 15);
            return inc;
        }
    }

    // ---------------------------------------------------------------- ADPCM

    void decodeAdpcmBlock(const uint8_t *block, int16_t *samples, int32_t &prev1, int32_t &prev2)
    {
        const int shift = block[0] & 0x0F;
        const int filter = std::min((block[0] >> 4) & 0x07, 4); // filters 5-7 do not exist
        const int32_t f0 = kFilters[filter][0];
        const int32_t f1 = kFilters[filter][1];
        for (int i = 0; i < 28; ++i)
        {
            const int nibble = (block[2 + i / 2] >> ((i & 1) * 4)) & 0x0F;
            // The nibble is the top 4 bits of a 16-bit value, shifted right
            // (arithmetic) by "shift"; shifts above 12 behave like 13+ on the
            // hardware (the value is pushed out), as the 32-bit form below does.
            const int32_t raw = static_cast<int32_t>(static_cast<uint32_t>(nibble) << 28) >> (16 + shift);
            const int32_t sample = clamp16(raw + ((f0 * prev1 + f1 * prev2 + 32) >> 6));
            samples[i] = static_cast<int16_t>(sample);
            prev2 = prev1;
            prev1 = sample;
        }
    }

    // --------------------------------------------------------- VolumeSlide

    void VolumeSlide::write(uint16_t newValue)
    {
        reg = newValue;
        // Bit 15 clear: a fixed volume, bits 0-14 = volume / 2.
        if ((newValue & 0x8000u) == 0u)
            value = static_cast<int16_t>(static_cast<uint16_t>(newValue << 1));
    }

    void VolumeSlide::slide()
    {
        // Bits: 0-1 step, 2-6 shift, 12 phase (negative), 13 decrease, 14 exponential.
        const int step = reg & 3;
        const int shift = (reg >> 2) & 0x1F;
        const bool phase = (reg >> 12) & 1;
        const bool decrease = (reg >> 13) & 1;
        const bool exponential = (reg >> 14) & 1;

        const Rate rate{decrease, exponential, shift, decrease ? ~(7 - step) : 7 - step};
        uint32_t inc = counterStep(rate, value);
        int32_t delta = levelStep(rate, value);
        // The slowest setting (step 3, shift 31) never moves.
        if (step != 3 && shift != 0x1F)
            inc = std::max<uint32_t>(1u, inc);
        counter += inc;
        if (!(exponential && decrease))
            delta = phase ? -delta : delta;
        if (counter < 0x8000u)
            return;
        counter = 0;
        if (!decrease)
        {
            value = clamp16(value + delta);
            return;
        }
        int32_t low = phase ? -0x8000 : 0;
        int32_t high = phase ? 0 : 0x7FFF;
        if (exponential)
        {
            low = 0;
            high = 0x7FFF;
        }
        value = std::clamp<int32_t>(value + delta, low, high);
    }

    // ------------------------------------------------------------ Envelope

    void Envelope::keyOn()
    {
        phase = Phase::Attack;
        counter = 0;
        level = 0;
    }

    void Envelope::keyOff()
    {
        if (phase != Phase::Stopped)
        {
            phase = Phase::Release;
            counter = 0;
        }
    }

    namespace
    {
        // The rate of the envelope's phase, and the level that ends the phase
        // (Sustain has none). Not for Stopped.
        Rate envelopeRate(const Envelope &env, int32_t &target)
        {
            const uint16_t adsr1 = env.adsr1, adsr2 = env.adsr2;
            target = 0;
            switch (env.phase)
            {
            case Envelope::Phase::Attack:
                // ADSR1 bit 15 exponential, bits 10-14 shift, bits 8-9 step (7 - n).
                target = 0x7FFF;
                return {false, ((adsr1 >> 15) & 1) != 0, (adsr1 >> 10) & 0x1F, 7 - ((adsr1 >> 8) & 3)};
            case Envelope::Phase::Decay:
                // ADSR1 bits 4-7 shift; always exponential, step -8; down to the
                // sustain level (bits 0-3 + 1) * 0x800.
                target = ((adsr1 & 0x0F) + 1) << 11;
                return {true, true, (adsr1 >> 4) & 0x0F, -8};
            case Envelope::Phase::Sustain:
            {
                // ADSR2 bit 15 exponential, bit 14 decrease, bits 8-12 shift, bits 6-7 step.
                const bool decrease = ((adsr2 >> 14) & 1) != 0;
                const int step = 7 - ((adsr2 >> 6) & 3);
                return {decrease, ((adsr2 >> 15) & 1) != 0, (adsr2 >> 8) & 0x1F, decrease ? ~step : step};
            }
            case Envelope::Phase::Release:
            default:
                // ADSR2 bit 5 exponential, bits 0-4 shift, step -8.
                return {true, ((adsr2 >> 5) & 1) != 0, adsr2 & 0x1F, -8};
            }
        }

        bool reached(const Rate &rate, int32_t level, int32_t target)
        {
            return rate.decrease ? level <= target : level >= target;
        }
    }

    uint32_t Envelope::quietStep() const
    {
        if (phase == Phase::Stopped)
            return kCounterEnd;
        int32_t target = 0;
        const Rate rate = envelopeRate(*this, target);
        // tick() ends the phase (or the voice) also when the level did not
        // move, so a level that is already there is not quiet.
        if (phase == Phase::Sustain ? level == 0 : reached(rate, level, target))
            return kCounterEnd;
        return std::max<uint32_t>(1u, counterStep(rate, level));
    }

    bool Envelope::tick()
    {
        if (phase == Phase::Stopped)
            return false;
        int32_t target = 0;
        const Rate rate = envelopeRate(*this, target);

        const uint32_t inc = std::max<uint32_t>(1u, counterStep(rate, level));
        const int32_t delta = levelStep(rate, level);
        counter += inc;
        if (counter >= kCounterEnd)
        {
            counter = 0;
            level = std::clamp<int32_t>(level + delta, 0, 0x7FFF);
        }

        // Sustain lasts until key off; a decreasing sustain that reaches 0
        // ends the voice.
        if (phase == Phase::Sustain)
            return level != 0;
        if (reached(rate, level, target))
        {
            if (phase == Phase::Release)
            {
                phase = Phase::Stopped;
                return false;
            }
            phase = static_cast<Phase>(static_cast<int>(phase) + 1);
        }
        return true;
    }

    // --------------------------------------------------------------- Model

    Model::Model()
    {
        reset();
    }

    void Model::reset()
    {
        m_tick = 0;
        for (int c = 0; c < kCores; ++c)
        {
            Core &core = m_cores[c];
            core = Core{};
            // After sceSdInit the cores read 0xFF0 / 0xFFC (PCSX2 spu2sys.cpp,
            // "PS2 confirmed").
            core.mmix = c ? 0x0FFC : 0x0FF0;
            // Effect areas after reset (PCSX2 spu2sys.cpp V_Core::Init).
            core.esaWords = c ? 0xFFFF8u : 0xEFFF8u;
            core.eeaWords = c ? 0xFFFFFu : 0xEFFFFu;
            for (Voice &voice : core.voices)
                voice = Voice{};
        }
    }

    bool Model::writeRam(uint32_t address, const uint8_t *data, size_t size)
    {
        if (!data || static_cast<uint64_t>(address) + size > kRamSize)
            return false;
        std::memcpy(m_ram.data() + address, data, size);
        return true;
    }

    bool Model::readRam(uint32_t address, uint8_t *data, size_t size) const
    {
        if (!data || static_cast<uint64_t>(address) + size > kRamSize)
            return false;
        std::memcpy(data, m_ram.data() + address, size);
        return true;
    }

    void Model::setEffectStart(int core, uint32_t address)
    {
        m_cores[core & 1].esaWords = (address >> 1) & 0xFFFFFu;
    }

    void Model::setEffectEnd(int core, uint32_t address)
    {
        // Only the top bits are a register (EEA holds address bits 17-20).
        m_cores[core & 1].eeaWords = (((address >> 17) & 0x0Fu) << 16) | 0xFFFFu;
    }

    int16_t Model::readWord(uint32_t word) const
    {
        const uint32_t at = (word & 0xFFFFFu) * 2u;
        return static_cast<int16_t>(m_ram[at] | (m_ram[at + 1u] << 8));
    }

    void Model::writeWord(uint32_t word, int32_t value)
    {
        const uint32_t at = (word & 0xFFFFFu) * 2u;
        const uint16_t v = static_cast<uint16_t>(clamp16(value));
        m_ram[at] = static_cast<uint8_t>(v);
        m_ram[at + 1u] = static_cast<uint8_t>(v >> 8);
    }

    // One tick of a core's reverb (PCSX2 Reverb.cpp V_Core::DoReverb; psx-spx
    // "SPU Reverb Formula" with the PS1 names in brackets). The effect area
    // is a ring of (end - start + 1) words; every register is an offset into
    // it from the current position, which moves one word every two ticks.
    void Model::reverbTick(int index, int32_t inL, int32_t inR, int32_t &outL, int32_t &outR)
    {
        Core &c = m_cores[index];
        outL = outR = 0;
        if (c.esaWords >= c.eeaWords)
            return;
        // Effects off and no effect volume: nothing is written and the output
        // is multiplied by 0, so skip the work (the resampling history then
        // misses these ticks, which only matters for the first ~40 ticks
        // after the reverb is turned on).
        if ((c.attr & 0x80u) == 0u && c.evolL == 0 && c.evolR == 0)
            return;

        const uint32_t pos = c.reverbPos;
        c.reverbDown[0][pos] = c.reverbDown[0][pos | 64u] = static_cast<int16_t>(clamp16(inL));
        c.reverbDown[1][pos] = c.reverbDown[1][pos | 64u] = static_cast<int16_t>(clamp16(inR));

        const bool right = (m_tick & 1u) != 0u;
        const ReverbRegs &r = c.reverb;
        const uint32_t start = c.esaWords & 0x3FFFFFu;
        const uint64_t size = static_cast<uint64_t>(c.eeaWords | 0xFFFFu) - start + 1u;
        const int64_t now = static_cast<int64_t>((m_tick >> 1) % size);
        auto at = [&](int64_t offset) -> uint32_t {
            int64_t x = now + offset;
            if (x < 0 || x >= static_cast<int64_t>(size)) // around the end: divide only then
            {
                x %= static_cast<int64_t>(size);
                if (x < 0)
                    x += static_cast<int64_t>(size);
            }
            return static_cast<uint32_t>((static_cast<uint64_t>(x) + start) & 0xFFFFFu);
        };
        auto off = [](uint32_t v) { return static_cast<int64_t>(v); };

        // Same-side reflection [mLSAME/dLSAME], different-side [mLDIFF/dRDIFF],
        // combs [mLCOMB1-4], all-pass filters [mLAPF1/2, dAPF1/2].
        const uint32_t sameSrc = at(off(right ? r.sameRSrc : r.sameLSrc));
        const uint32_t sameDst = at(off(right ? r.sameRDst : r.sameLDst));
        const uint32_t samePrv = at(off(right ? r.sameRDst : r.sameLDst) - 1);
        const uint32_t diffSrc = at(off(right ? r.diffLSrc : r.diffRSrc));
        const uint32_t diffDst = at(off(right ? r.diffRDst : r.diffLDst));
        const uint32_t diffPrv = at(off(right ? r.diffRDst : r.diffLDst) - 1);
        const uint32_t comb1 = at(off(right ? r.comb1RSrc : r.comb1LSrc));
        const uint32_t comb2 = at(off(right ? r.comb2RSrc : r.comb2LSrc));
        const uint32_t comb3 = at(off(right ? r.comb3RSrc : r.comb3LSrc));
        const uint32_t comb4 = at(off(right ? r.comb4RSrc : r.comb4LSrc));
        const uint32_t apf1Src = at(off(right ? r.apf1RDst : r.apf1LDst) - off(r.apf1Size));
        const uint32_t apf1Dst = at(off(right ? r.apf1RDst : r.apf1LDst));
        const uint32_t apf2Src = at(off(right ? r.apf2RDst : r.apf2LDst) - off(r.apf2Size));
        const uint32_t apf2Dst = at(off(right ? r.apf2RDst : r.apf2LDst));

        // The input: this channel, low-passed at the full rate.
        int64_t acc = 0;
        const uint32_t first = (pos - kReverbTaps) & 63u;
        for (int i = 0; i < kReverbTaps; ++i)
            acc += static_cast<int64_t>(c.reverbDown[right][first + i]) * kReverbDownCoefs[i];
        const int32_t down = clamp16(static_cast<int32_t>(acc >> 15));
        const int32_t in = mul15(right ? r.inCoefR : r.inCoefL, down);

        const int32_t samePrev = readWord(samePrv);
        const int32_t diffPrev = readWord(diffPrv);
        const int32_t same = mul15(r.iirVol, in + mul15(r.wallVol, readWord(sameSrc)) - samePrev) + samePrev;
        const int32_t diff = mul15(r.iirVol, in + mul15(r.wallVol, readWord(diffSrc)) - diffPrev) + diffPrev;
        int32_t out = mul15(r.comb1Vol, readWord(comb1)) + mul15(r.comb2Vol, readWord(comb2)) +
                      mul15(r.comb3Vol, readWord(comb3)) + mul15(r.comb4Vol, readWord(comb4));
        const int32_t apf1In = readWord(apf1Src);
        const int32_t apf1 = out - mul15(r.apf1Vol, apf1In);
        out = apf1In + mul15(r.apf1Vol, apf1);
        const int32_t apf2In = readWord(apf2Src);
        const int32_t apf2 = out - mul15(r.apf2Vol, apf2In);
        out = apf2In + mul15(r.apf2Vol, apf2);

        // ATTR bit 7: effects on. Off, the area is only read.
        if (c.attr & 0x80u)
        {
            writeWord(sameDst, same);
            writeWord(diffDst, diff);
            writeWord(apf1Dst, apf1);
            writeWord(apf2Dst, apf2);
        }
        out = clamp16(out);

        c.reverbUp[right][pos] = c.reverbUp[right][pos | 64u] = static_cast<int16_t>(out);
        c.reverbUp[!right][pos] = c.reverbUp[!right][pos | 64u] = 0;
        c.reverbPos = (pos + 1u) & 63u;

        // Back to the full rate: the same filter at twice the gain.
        const uint32_t upFirst = (c.reverbPos - kReverbTaps) & 63u;
        int64_t l = 0, rr = 0;
        for (int i = 0; i < kReverbTaps; ++i)
        {
            const int32_t coef = std::clamp<int32_t>(kReverbDownCoefs[i] * 2, -0x8000, 0x7FFF);
            l += static_cast<int64_t>(c.reverbUp[0][upFirst + i]) * coef;
            rr += static_cast<int64_t>(c.reverbUp[1][upFirst + i]) * coef;
        }
        outL = clamp16(static_cast<int32_t>(l >> 15));
        outR = clamp16(static_cast<int32_t>(rr >> 15));
    }

    void Model::setVoiceParam(int core, int voice, VoiceParam param, uint16_t value)
    {
        Voice &v = m_cores[core & 1].voices[voice % kVoicesPerCore];
        switch (param)
        {
        case VoiceParam::VolL: v.volL.write(value); break;
        case VoiceParam::VolR: v.volR.write(value); break;
        case VoiceParam::Pitch: v.pitch = value; break;
        case VoiceParam::Adsr1: v.env.adsr1 = value; break;
        case VoiceParam::Adsr2: v.env.adsr2 = value; break;
        case VoiceParam::Envx: v.env.level = std::min<int32_t>(value, 0x7FFF); break;
        case VoiceParam::VolXL:
        case VoiceParam::VolXR:
            break; // read only on the hardware
        }
    }

    uint16_t Model::voiceParam(int core, int voice, VoiceParam param) const
    {
        const Voice &v = m_cores[core & 1].voices[voice % kVoicesPerCore];
        switch (param)
        {
        case VoiceParam::VolL: return v.volL.reg;
        case VoiceParam::VolR: return v.volR.reg;
        case VoiceParam::Pitch: return v.pitch;
        case VoiceParam::Adsr1: return v.env.adsr1;
        case VoiceParam::Adsr2: return v.env.adsr2;
        case VoiceParam::Envx: return static_cast<uint16_t>(v.env.level);
        case VoiceParam::VolXL: return static_cast<uint16_t>(v.volL.value);
        case VoiceParam::VolXR: return static_cast<uint16_t>(v.volR.value);
        }
        return 0;
    }

    void Model::setVoiceAddr(int core, int voice, VoiceAddr which, uint32_t address)
    {
        Voice &v = m_cores[core & 1].voices[voice % kVoicesPerCore];
        const uint32_t aligned = address & (kRamSize - 1u) & ~0x0Fu; // whole blocks
        switch (which)
        {
        case VoiceAddr::Ssa:
            v.ssa = aligned;
            break;
        case VoiceAddr::Lsax:
            // A written loop address wins over the blocks' loop-start flags
            // until the next key on (PCSX2 "LoopMode").
            v.lsa = aligned;
            v.loopSetByWrite = true;
            break;
        case VoiceAddr::Nax:
            // The decoder continues at the new block (filter history kept).
            loadBlock(v, aligned);
            break;
        }
    }

    uint32_t Model::voiceAddr(int core, int voice, VoiceAddr which) const
    {
        const Voice &v = m_cores[core & 1].voices[voice % kVoicesPerCore];
        switch (which)
        {
        case VoiceAddr::Ssa: return v.ssa;
        case VoiceAddr::Lsax: return v.lsa;
        case VoiceAddr::Nax:
            // The hardware points at the next 16-bit word it decodes: one word
            // holds 4 samples, after the block's 2-byte header.
            return v.block + 2u + 2u * static_cast<uint32_t>(std::min(v.sampleInBlock, 27) / 4);
        }
        return 0;
    }

    void Model::setSwitch(int core, Switch which, uint32_t mask)
    {
        Core &c = m_cores[core & 1];
        mask &= kVoiceMask;
        switch (which)
        {
        case Switch::Pmon: c.pmon = mask & ~1u; break; // voice 0 has no previous voice
        case Switch::Non: c.non = mask; break;
        case Switch::Kon:
            c.endx &= ~mask;
            for (int i = 0; i < kVoicesPerCore; ++i)
                if (mask & (1u << i))
                    keyOn(c, i);
            break;
        case Switch::Koff:
            for (int i = 0; i < kVoicesPerCore; ++i)
                if (mask & (1u << i))
                    c.voices[i].env.keyOff();
            break;
        case Switch::Endx: c.endx = 0; break; // any write clears the flags
        case Switch::VmixL: c.vmixL = mask; break;
        case Switch::VmixEL: c.vmixEL = mask; break;
        case Switch::VmixR: c.vmixR = mask; break;
        case Switch::VmixER: c.vmixER = mask; break;
        }
    }

    uint32_t Model::getSwitch(int core, Switch which) const
    {
        const Core &c = m_cores[core & 1];
        switch (which)
        {
        case Switch::Pmon: return c.pmon;
        case Switch::Non: return c.non;
        case Switch::Kon:
        case Switch::Koff: return 0; // write only
        case Switch::Endx: return c.endx;
        case Switch::VmixL: return c.vmixL;
        case Switch::VmixEL: return c.vmixEL;
        case Switch::VmixR: return c.vmixR;
        case Switch::VmixER: return c.vmixER;
        }
        return 0;
    }

    void Model::setCoreParam(int core, CoreParam param, uint16_t value)
    {
        Core &c = m_cores[core & 1];
        const int32_t signedValue = static_cast<int16_t>(value);
        switch (param)
        {
        case CoreParam::Mmix: c.mmix = value; break;
        case CoreParam::MvolL: c.mvolL.write(value); break;
        case CoreParam::MvolR: c.mvolR.write(value); break;
        case CoreParam::EvolL: c.evolL = signedValue; break;
        case CoreParam::EvolR: c.evolR = signedValue; break;
        case CoreParam::AvolL: c.avolL = signedValue; break;
        case CoreParam::AvolR: c.avolR = signedValue; break;
        case CoreParam::BvolL: c.bvolL = signedValue; break;
        case CoreParam::BvolR: c.bvolR = signedValue; break;
        case CoreParam::MvolXL:
        case CoreParam::MvolXR:
            break; // read only
        }
    }

    uint16_t Model::coreParam(int core, CoreParam param) const
    {
        const Core &c = m_cores[core & 1];
        switch (param)
        {
        case CoreParam::Mmix: return c.mmix;
        case CoreParam::MvolL: return c.mvolL.reg;
        case CoreParam::MvolR: return c.mvolR.reg;
        case CoreParam::EvolL: return static_cast<uint16_t>(c.evolL);
        case CoreParam::EvolR: return static_cast<uint16_t>(c.evolR);
        case CoreParam::AvolL: return static_cast<uint16_t>(c.avolL);
        case CoreParam::AvolR: return static_cast<uint16_t>(c.avolR);
        case CoreParam::BvolL: return static_cast<uint16_t>(c.bvolL);
        case CoreParam::BvolR: return static_cast<uint16_t>(c.bvolR);
        case CoreParam::MvolXL: return static_cast<uint16_t>(c.mvolL.value);
        case CoreParam::MvolXR: return static_cast<uint16_t>(c.mvolR.value);
        }
        return 0;
    }

    void Model::loadBlock(Voice &v, uint32_t address)
    {
        v.block = address & (kRamSize - 1u) & ~0x0Fu;
        const uint8_t *data = m_ram.data() + v.block;
        v.blockFlags = data[1];
        if ((v.blockFlags & 0x04u) && !v.loopSetByWrite)
            v.lsa = v.block;
        decodeAdpcmBlock(data, v.decoded.data(), v.prev1, v.prev2);
        v.sampleInBlock = 0;
    }

    void Model::keyOn(Core &core, int index)
    {
        Voice &v = core.voices[index];
        v.env.keyOn();
        v.loopSetByWrite = false;
        v.position = 0;
        v.prev1 = 0;
        v.prev2 = 0;
        v.out = 0;
        loadBlock(v, v.ssa);
        // The window holds the next four samples; fill it from the start.
        for (int16_t &slot : v.window)
            if (!nextSample(core, index, slot))
                slot = 0;
    }

    // The decoder's next source sample. At the end of a block it follows the
    // block's flags; returns false when the flags stop the voice.
    bool Model::nextSample(Core &core, int index, int16_t &sample)
    {
        Voice &v = core.voices[index];
        if (v.env.phase == Envelope::Phase::Stopped)
            return false;
        if (v.sampleInBlock >= 28)
        {
            if (v.blockFlags & 0x01u)
            {
                core.endx |= 1u << index;
                const bool repeat = (v.blockFlags & 0x02u) != 0;
                loadBlock(v, v.lsa);
                if (!repeat)
                {
                    // Loop end without repeat: the voice stops at once.
                    v.env.phase = Envelope::Phase::Stopped;
                    v.env.level = 0;
                    return false;
                }
            }
            else
            {
                loadBlock(v, v.block + 16u);
            }
        }
        sample = v.decoded[v.sampleInBlock++];
        return true;
    }

    void Model::advance(Core &core, int index)
    {
        Voice &v = core.voices[index];
        v.window[0] = v.window[1];
        v.window[1] = v.window[2];
        v.window[2] = v.window[3];
        // Inside a block (27 of 28 times) there are no flags to follow.
        if (v.sampleInBlock < 28 && v.env.phase != Envelope::Phase::Stopped)
        {
            v.window[3] = v.decoded[v.sampleInBlock++];
            return;
        }
        int16_t sample = 0;
        v.window[3] = nextSample(core, index, sample) ? sample : 0;
    }

    // The noise generator (PCSX2 Mixer.cpp UpdateNoise): the core's clock
    // (ATTR bits 8-13) sets how often a 16-bit shift register steps.
    void Model::tickNoise(Core &core, const CoreRun &run)
    {
        static const uint8_t kNoiseAdd[64] = {
            1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0,
            0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1};
        core.noiseCount += 0x10000u;
        core.noiseCount += run.noiseAdd;
        if ((core.noiseCount & 0xFFFFu) >= kNoiseFreqAdd[4])
        {
            core.noiseCount += 0x10000u;
            core.noiseCount -= run.noiseAdd;
        }
        if (core.noiseCount >= run.noiseLevel)
        {
            while (core.noiseCount >= run.noiseLevel)
                core.noiseCount -= run.noiseLevel;
            core.noiseOut = static_cast<uint16_t>((core.noiseOut << 1) | kNoiseAdd[(core.noiseOut >> 10) & 63]);
        }
    }

    // Before a run of "frames" ticks (at least one): the voices that have
    // work to do in it, with what stays the same during the run.
    void Model::gatherVoices(Core &core, size_t frames, CoreRun &run)
    {
        run.count = 0;
        for (int i = 0; i < kVoicesPerCore; ++i)
        {
            Voice &v = core.voices[i];
            const uint32_t bit = 1u << i;
            // At most 0x3FFF: four source samples per tick.
            const int32_t pitch = std::min<int32_t>(v.pitch, 0x3FFF);
            // A stopped voice stays stopped until a key on, which comes
            // between runs. If its volumes do not slide, all its ticks do is
            // give 0 and move the fraction of its position (modulated: by
            // the previous voice's output, so those stay in).
            if (v.env.phase == Envelope::Phase::Stopped && !v.volL.sliding() && !v.volR.sliding() &&
                (core.pmon & bit) == 0u)
            {
                v.out = 0;
                v.position = (v.position + static_cast<uint32_t>(frames) * static_cast<uint32_t>(pitch)) & 0x0FFFu;
                continue;
            }
            VoiceRun &r = run.voices[run.count++];
            r.index = i;
            r.pitch = pitch;
            r.modulated = (core.pmon & bit) != 0u && i > 0;
            r.noise = (core.non & bit) != 0u;
            r.dryL = (core.vmixL & bit) ? -1 : 0;
            r.dryR = (core.vmixR & bit) ? -1 : 0;
            r.wetL = (core.vmixEL & bit) ? -1 : 0;
            r.wetR = (core.vmixER & bit) ? -1 : 0;
            r.envelopeStep = v.env.quietStep();
        }
        const uint32_t clock = (core.attr >> 8) & 0x3Fu;
        run.noiseLevel = (0x8000u >> (clock >> 2)) << 16;
        run.noiseAdd = kNoiseFreqAdd[clock & 3];
    }

    void Model::mixCore(int index, CoreRun &run, int32_t &dryL, int32_t &dryR, int32_t &wetL, int32_t &wetR)
    {
        Core &core = m_cores[index];
        const auto &gauss = gaussTable();
        int32_t sumDryL = 0, sumDryR = 0, sumWetL = 0, sumWetR = 0;
        for (int n = 0; n < run.count; ++n)
        {
            VoiceRun &r = run.voices[n];
            Voice &v = core.voices[r.index];
            v.volL.tick();
            v.volR.tick();

            int32_t value = 0;
            if (v.env.phase != Envelope::Phase::Stopped)
            {
                if (r.noise)
                {
                    value = static_cast<int16_t>(core.noiseOut);
                }
                else
                {
                    const auto &w = gauss[(v.position >> 4) & 0xFFu];
                    value = ((w[0] * v.window[0]) >> 15) + ((w[1] * v.window[1]) >> 15) +
                            ((w[2] * v.window[2]) >> 15) + ((w[3] * v.window[3]) >> 15);
                }
                // Most envelope ticks only count towards the next step.
                const uint32_t counter = v.env.counter + r.envelopeStep;
                if (counter < Envelope::kCounterEnd)
                {
                    v.env.counter = counter;
                }
                else
                {
                    if (!v.env.tick())
                    {
                        v.env.phase = Envelope::Phase::Stopped;
                        v.env.level = 0;
                    }
                    r.envelopeStep = v.env.quietStep();
                }
                value = applyVolume(value, v.env.level);
                const int32_t left = applyVolume(value, v.volL.value);
                const int32_t right = applyVolume(value, v.volR.value);
                sumDryL += left & r.dryL;
                sumDryR += right & r.dryR;
                sumWetL += left & r.wetL;
                sumWetR += right & r.wetR;
            }
            v.out = value;

            // Pitch: 0x1000 = one source sample per tick, at most 0x3FFF.
            int32_t pitch = r.pitch;
            if (r.modulated)
                pitch = std::clamp<int32_t>((v.pitch * (32768 + core.voices[r.index - 1].out)) >> 15, 0, 0x3FFF);
            v.position += static_cast<uint32_t>(pitch);
            if (v.env.phase == Envelope::Phase::Stopped)
            {
                v.position &= 0x0FFFu;
                continue;
            }
            while (v.position >= 0x1000u)
            {
                v.position -= 0x1000u;
                advance(core, r.index);
            }
        }
        dryL = clamp16(sumDryL);
        dryR = clamp16(sumDryR);
        wetL = clamp16(sumWetL);
        wetR = clamp16(sumWetR);
    }

    size_t Model::pushInput(int index, const int16_t *left, const int16_t *right, size_t frames)
    {
        Core &core = m_cores[index & 1];
        size_t accepted = 0;
        while (accepted < frames && core.inputCount < kInputCapacity)
        {
            const uint32_t at = (core.inputRead + core.inputCount) % kInputCapacity;
            core.input[2 * at + 0] = left[accepted];
            core.input[2 * at + 1] = right[accepted];
            ++core.inputCount;
            ++accepted;
        }
        return accepted;
    }

    void Model::clearInput(int index)
    {
        Core &core = m_cores[index & 1];
        core.inputRead = 0;
        core.inputCount = 0;
    }

    void Model::popInput(Core &core, int32_t &left, int32_t &right)
    {
        // An empty queue plays silence (a transfer that has not started, or
        // that ran dry).
        if (core.inputCount == 0u)
        {
            left = right = 0;
            return;
        }
        left = core.input[2 * core.inputRead + 0];
        right = core.input[2 * core.inputRead + 1];
        core.inputRead = (core.inputRead + 1u) % kInputCapacity;
        --core.inputCount;
    }

    void Model::mix(int16_t *out, size_t frames)
    {
        Core &core0 = m_cores[0];
        Core &core1 = m_cores[1];
        if (frames == 0u)
            return;
        // Registers are only written between calls, so what they decide is
        // worked out once here.
        CoreRun run0, run1;
        gatherVoices(core0, frames, run0);
        gatherVoices(core1, frames, run1);
        for (size_t f = 0; f < frames; ++f)
        {
            int32_t dry[2][2], wet[2][2];
            mixCore(0, run0, dry[0][0], dry[0][1], wet[0][0], wet[0][1]);
            mixCore(1, run1, dry[1][0], dry[1][1], wet[1][0], wet[1][1]);

            // The PCM input of each core, through its BVOL.
            int32_t in[2][2];
            popInput(core0, in[0][0], in[0][1]);
            popInput(core1, in[1][0], in[1][1]);
            in[0][0] = applyVolume(in[0][0], core0.bvolL);
            in[0][1] = applyVolume(in[0][1], core0.bvolR);
            in[1][0] = applyVolume(in[1][0], core1.bvolL);
            in[1][1] = applyVolume(in[1][1], core1.bvolR);

            // Core 0. MMIX bits (PCSX2 spu2sys.cpp REG_P_MMIX): 0x800/0x400
            // voices to dry L/R, 0x200/0x100 voices to wet (the reverb);
            // 0x80/0x40 the PCM input to dry L/R, 0x20/0x10 to wet L/R;
            // 0x8/0x4 and 0x2/0x1 the external input (core 1 only).
            core0.mvolL.tick();
            core0.mvolR.tick();
            tickNoise(core0, run0);
            const uint16_t mmix0 = core0.mmix & 0x0FF0u;
            int32_t rev0L = 0, rev0R = 0;
            reverbTick(0, ((mmix0 & 0x200u) ? wet[0][0] : 0) + ((mmix0 & 0x20u) ? in[0][0] : 0),
                       ((mmix0 & 0x100u) ? wet[0][1] : 0) + ((mmix0 & 0x10u) ? in[0][1] : 0), rev0L, rev0R);
            int32_t out0L = ((mmix0 & 0x800u) ? dry[0][0] : 0) + ((mmix0 & 0x80u) ? in[0][0] : 0) +
                            applyVolume(rev0L, core0.evolL);
            int32_t out0R = ((mmix0 & 0x400u) ? dry[0][1] : 0) + ((mmix0 & 0x40u) ? in[0][1] : 0) +
                            applyVolume(rev0R, core0.evolR);
            out0L = applyVolume(clamp16(out0L), core0.mvolL.value);
            out0R = applyVolume(clamp16(out0R), core0.mvolR.value);

            // Core 0's output is core 1's external input.
            const int32_t extL = applyVolume(out0L, core1.avolL);
            const int32_t extR = applyVolume(out0R, core1.avolR);

            core1.mvolL.tick();
            core1.mvolR.tick();
            tickNoise(core1, run1);
            const uint16_t mmix1 = core1.mmix;
            int32_t rev1L = 0, rev1R = 0;
            reverbTick(1, ((mmix1 & 0x200u) ? wet[1][0] : 0) + ((mmix1 & 0x20u) ? in[1][0] : 0) + ((mmix1 & 0x2u) ? extL : 0),
                       ((mmix1 & 0x100u) ? wet[1][1] : 0) + ((mmix1 & 0x10u) ? in[1][1] : 0) + ((mmix1 & 0x1u) ? extR : 0),
                       rev1L, rev1R);
            int32_t out1L = ((mmix1 & 0x800u) ? dry[1][0] : 0) + ((mmix1 & 0x80u) ? in[1][0] : 0) +
                            ((mmix1 & 0x8u) ? extL : 0) + applyVolume(rev1L, core1.evolL);
            int32_t out1R = ((mmix1 & 0x400u) ? dry[1][1] : 0) + ((mmix1 & 0x40u) ? in[1][1] : 0) +
                            ((mmix1 & 0x4u) ? extR : 0) + applyVolume(rev1R, core1.evolR);
            out1L = applyVolume(clamp16(out1L), core1.mvolL.value);
            out1R = applyVolume(clamp16(out1R), core1.mvolR.value);

            out[2 * f + 0] = static_cast<int16_t>(clamp16(out1L));
            out[2 * f + 1] = static_cast<int16_t>(clamp16(out1R));
            ++m_tick;
        }
    }
}
