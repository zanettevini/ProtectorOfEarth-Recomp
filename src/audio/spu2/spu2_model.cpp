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
// Then the voices are summed into each core's dry and wet mixes (the VMIX
// switches), core 0's output goes through its master volume into core 1's
// external input (AVOL), and core 1's output through its master volume is
// the chip's output. Reverb (the wet path) is not modelled yet.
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

    void VolumeSlide::tick()
    {
        if ((reg & 0x8000u) == 0u)
            return;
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

    bool Envelope::tick()
    {
        Rate rate{};
        int32_t target = 0;
        switch (phase)
        {
        case Phase::Stopped:
            return false;
        case Phase::Attack:
            // ADSR1 bit 15 exponential, bits 10-14 shift, bits 8-9 step (7 - n).
            rate = {false, ((adsr1 >> 15) & 1) != 0, (adsr1 >> 10) & 0x1F, 7 - ((adsr1 >> 8) & 3)};
            target = 0x7FFF;
            break;
        case Phase::Decay:
            // ADSR1 bits 4-7 shift; always exponential, step -8; down to the
            // sustain level (bits 0-3 + 1) * 0x800.
            rate = {true, true, (adsr1 >> 4) & 0x0F, -8};
            target = ((adsr1 & 0x0F) + 1) << 11;
            break;
        case Phase::Sustain:
        {
            // ADSR2 bit 15 exponential, bit 14 decrease, bits 8-12 shift, bits 6-7 step.
            const bool decrease = ((adsr2 >> 14) & 1) != 0;
            const int step = 7 - ((adsr2 >> 6) & 3);
            rate = {decrease, ((adsr2 >> 15) & 1) != 0, (adsr2 >> 8) & 0x1F, decrease ? ~step : step};
            break;
        }
        case Phase::Release:
            // ADSR2 bit 5 exponential, bits 0-4 shift, step -8.
            rate = {true, ((adsr2 >> 5) & 1) != 0, adsr2 & 0x1F, -8};
            break;
        }

        const uint32_t inc = std::max<uint32_t>(1u, counterStep(rate, level));
        const int32_t delta = levelStep(rate, level);
        counter += inc;
        if (counter >= 0x8000u)
        {
            counter = 0;
            level = std::clamp<int32_t>(level + delta, 0, 0x7FFF);
        }

        // Sustain lasts until key off; a decreasing sustain that reaches 0
        // ends the voice.
        if (phase == Phase::Sustain)
            return level != 0;
        if ((!rate.decrease && level >= target) || (rate.decrease && level <= target))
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
        for (int c = 0; c < kCores; ++c)
        {
            Core &core = m_cores[c];
            core = Core{};
            // After sceSdInit the cores read 0xFF0 / 0xFFC (PCSX2 spu2sys.cpp,
            // "PS2 confirmed").
            core.mmix = c ? 0x0FFC : 0x0FF0;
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
        int16_t sample = 0;
        v.window[3] = nextSample(core, index, sample) ? sample : 0;
    }

    // The noise generator (PCSX2 Mixer.cpp UpdateNoise): the core's clock
    // (ATTR bits 8-13) sets how often a 16-bit shift register steps.
    void Model::tickNoise(Core &core)
    {
        static const uint8_t kNoiseAdd[64] = {
            1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0,
            0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1};
        static const uint16_t kFreqAdd[5] = {0, 84, 140, 180, 210};
        const uint32_t clock = (core.attr >> 8) & 0x3Fu;
        const uint32_t level = (0x8000u >> (clock >> 2)) << 16;
        core.noiseCount += 0x10000u;
        core.noiseCount += kFreqAdd[clock & 3];
        if ((core.noiseCount & 0xFFFFu) >= kFreqAdd[4])
        {
            core.noiseCount += 0x10000u;
            core.noiseCount -= kFreqAdd[clock & 3];
        }
        if (core.noiseCount >= level)
        {
            while (core.noiseCount >= level)
                core.noiseCount -= level;
            core.noiseOut = static_cast<uint16_t>((core.noiseOut << 1) | kNoiseAdd[(core.noiseOut >> 10) & 63]);
        }
    }

    void Model::mixCore(int index, int32_t &dryL, int32_t &dryR, int32_t &wetL, int32_t &wetR)
    {
        Core &core = m_cores[index];
        const auto &gauss = gaussTable();
        dryL = dryR = wetL = wetR = 0;
        for (int i = 0; i < kVoicesPerCore; ++i)
        {
            Voice &v = core.voices[i];
            const uint32_t bit = 1u << i;
            v.volL.tick();
            v.volR.tick();

            int32_t value = 0;
            if (v.env.phase != Envelope::Phase::Stopped)
            {
                if (core.non & bit)
                {
                    value = static_cast<int16_t>(core.noiseOut);
                }
                else
                {
                    const auto &w = gauss[(v.position >> 4) & 0xFFu];
                    value = ((w[0] * v.window[0]) >> 15) + ((w[1] * v.window[1]) >> 15) +
                            ((w[2] * v.window[2]) >> 15) + ((w[3] * v.window[3]) >> 15);
                }
                if (!v.env.tick())
                {
                    v.env.phase = Envelope::Phase::Stopped;
                    v.env.level = 0;
                }
                value = applyVolume(value, v.env.level);
                const int32_t left = applyVolume(value, v.volL.value);
                const int32_t right = applyVolume(value, v.volR.value);
                if (core.vmixL & bit) dryL += left;
                if (core.vmixR & bit) dryR += right;
                if (core.vmixEL & bit) wetL += left;
                if (core.vmixER & bit) wetR += right;
            }
            v.out = value;

            // Pitch: 0x1000 = one source sample per tick, at most 0x3FFF.
            int32_t pitch = v.pitch;
            if ((core.pmon & bit) && i > 0)
                pitch = std::clamp<int32_t>((pitch * (32768 + core.voices[i - 1].out)) >> 15, 0, 0x3FFF);
            pitch = std::min<int32_t>(pitch, 0x3FFF);
            v.position += static_cast<uint32_t>(pitch);
            if (v.env.phase == Envelope::Phase::Stopped)
            {
                v.position &= 0x0FFFu;
                continue;
            }
            while (v.position >= 0x1000u)
            {
                v.position -= 0x1000u;
                advance(core, i);
            }
        }
        dryL = clamp16(dryL);
        dryR = clamp16(dryR);
        wetL = clamp16(wetL);
        wetR = clamp16(wetR);
    }

    void Model::mix(int16_t *out, size_t frames)
    {
        Core &core0 = m_cores[0];
        Core &core1 = m_cores[1];
        for (size_t f = 0; f < frames; ++f)
        {
            int32_t dry[2][2], wet[2][2];
            mixCore(0, dry[0][0], dry[0][1], wet[0][0], wet[0][1]);
            mixCore(1, dry[1][0], dry[1][1], wet[1][0], wet[1][1]);

            // Core 0. MMIX bits (PCSX2 spu2sys.cpp REG_P_MMIX): 0x800/0x400
            // voices to dry L/R, 0x200/0x100 voices to wet; 0x80/0x40 and
            // 0x20/0x10 the PCM input; 0x8/0x4 and 0x2/0x1 the external
            // input (core 1 only). The PCM input and the wet path (reverb)
            // are not modelled yet.
            core0.mvolL.tick();
            core0.mvolR.tick();
            tickNoise(core0);
            const uint16_t mmix0 = core0.mmix & 0x0FF0u;
            int32_t out0L = (mmix0 & 0x800u) ? dry[0][0] : 0;
            int32_t out0R = (mmix0 & 0x400u) ? dry[0][1] : 0;
            out0L = applyVolume(clamp16(out0L), core0.mvolL.value);
            out0R = applyVolume(clamp16(out0R), core0.mvolR.value);

            // Core 0's output is core 1's external input.
            const int32_t extL = applyVolume(out0L, core1.avolL);
            const int32_t extR = applyVolume(out0R, core1.avolR);

            core1.mvolL.tick();
            core1.mvolR.tick();
            tickNoise(core1);
            const uint16_t mmix1 = core1.mmix;
            int32_t out1L = ((mmix1 & 0x800u) ? dry[1][0] : 0) + ((mmix1 & 0x8u) ? extL : 0);
            int32_t out1R = ((mmix1 & 0x400u) ? dry[1][1] : 0) + ((mmix1 & 0x4u) ? extR : 0);
            out1L = applyVolume(clamp16(out1L), core1.mvolL.value);
            out1R = applyVolume(clamp16(out1R), core1.mvolR.value);

            out[2 * f + 0] = static_cast<int16_t>(clamp16(out1L));
            out[2 * f + 1] = static_cast<int16_t>(clamp16(out1R));
        }
    }
}
