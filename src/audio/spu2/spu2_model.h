// spu2_model.h: the port's own model of the PS2 sound chip, the SPU2
// (decision D18 step 1, findings/22 s.8, findings/23).
//
// What it is for
//   The game is silent because nothing turns its sound commands into
//   samples (findings/22 s.3). The SPU2 plays ADPCM samples from its own
//   2 MB RAM on 2 cores x 24 voices, each with a pitch, an ADSR envelope
//   and a stereo volume, and mixes them to 48 kHz stereo. This class is
//   that chip as the port's own code (like the GS rasteriser on the CPU):
//   no PS2 code runs here. The game reaches it through native libsd
//   functions (D18 step 2), which call the methods below.
//
// Units
//   - Addresses are SPU2 byte addresses (0 to 0x1FFFFF). The hardware keeps
//     16-bit word addresses; libsd's sceSdSetAddr/GetAddr use bytes, as
//     here.
//   - Voice parameters, core volumes and switches are the raw 16-bit /
//     24-bit register values libsd writes (same encodings as the chip).
//   - One output sample = one SPU2 tick at 48 kHz.
//
// Behaviour follows the documented hardware (psx-spx "Sound Processing
// Unit", which the SPU2's cores extend) and PCSX2's SPU2 (pcsx2/SPU2:
// Mixer.cpp, ADSR.cpp, spu2sys.cpp), used as references, not copied
// (CREDITS.md). The reverb follows PCSX2's Reverb.cpp/ReverbResample.cpp
// and psx-spx "SPU Reverb Formula" (findings/24). The cores' PCM input
// (sceSdBlockTrans, findings/25) is a queue of stereo frames the owner
// fills; the hardware keeps it in sound RAM (0x2000-0x27FF), which nothing
// in the game reads back. Not modelled yet: the SPU2 interrupt (IRQA), the
// capture buffers at the start of RAM. findings/23 lists the differences.
//
// Threads: the model has no lock of its own. The owner (src/audio/
// spu2_device.cpp) holds one lock around every call.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ben10::audio::spu2
{
    constexpr uint32_t kRamSize = 2u * 1024u * 1024u; // 2 MB of sound RAM
    constexpr uint32_t kSampleRate = 48000u;          // one tick per output sample
    constexpr uint32_t kInputCapacity = 4096u;        // PCM input frames a core can hold
    constexpr int kCores = 2;
    constexpr int kVoicesPerCore = 24;
    constexpr uint32_t kVoiceMask = 0x00FFFFFFu;      // one bit per voice in the switches

    // Voice parameters, numbered as libsd numbers them (SD_VPARAM_x >> 8).
    enum class VoiceParam : int
    {
        VolL = 0,  // left volume: fixed (bit 15 = 0) or a slide (bit 15 = 1)
        VolR = 1,  // right volume
        Pitch = 2, // 0x1000 = one source sample per output sample (48 kHz)
        Adsr1 = 3, // attack mode/rate, decay rate, sustain level
        Adsr2 = 4, // sustain mode/rate, release mode/rate
        Envx = 5,  // current envelope level (read; a write sets it)
        VolXL = 6, // current left volume (read only)
        VolXR = 7, // current right volume (read only)
    };

    // Voice addresses (SD_VADDR_x >> 8, minus 0x20).
    enum class VoiceAddr : int
    {
        Ssa = 0,  // start address (where key on starts)
        Lsax = 1, // loop address (written: the loop-start flags no longer move it)
        Nax = 2,  // next address the voice reads (read; a write moves the voice)
    };

    // Per-core 24-bit switches (SD_SWITCH_x >> 8, minus 0x13).
    enum class Switch : int
    {
        Pmon = 0,   // pitch modulation by the previous voice's output
        Non = 1,    // the voice plays the noise generator instead of its samples
        Kon = 2,    // key on (write only: starts the voices whose bits are set)
        Koff = 3,   // key off (write only: those voices go to their release)
        Endx = 4,   // a voice passed a block with the loop-end flag (read; a write clears)
        VmixL = 5,  // voice to the core's dry left mix
        VmixEL = 6, // voice to the core's wet (effect) left mix
        VmixR = 7,  // voice to the dry right mix
        VmixER = 8, // voice to the wet right mix
    };

    // Per-core 16-bit parameters (SD_PARAM_x, numbered from MMIX).
    enum class CoreParam : int
    {
        Mmix = 0,   // which sources go to the dry and wet mixes
        MvolL = 1,  // master volume (fixed or slide)
        MvolR = 2,
        EvolL = 3,  // effect return volume
        EvolR = 4,
        AvolL = 5,  // external input volume (core 1: core 0's output)
        AvolR = 6,
        BvolL = 7,  // PCM input volume (sceSdBlockTrans)
        BvolR = 8,
        MvolXL = 9, // current master volume (read only)
        MvolXR = 10,
    };

    // A volume register: fixed, or sliding by the envelope rules.
    struct VolumeSlide
    {
        uint16_t reg = 0;    // the value as written
        int32_t value = 0;   // the current volume, -0x8000..0x7FFF
        uint32_t counter = 0;

        bool sliding() const { return (reg & 0x8000u) != 0u; }

        void write(uint16_t value);
        // One 48 kHz step. A fixed volume (the usual case) has nothing to do.
        void tick()
        {
            if (sliding())
                slide();
        }

    private:
        void slide();
    };

    // The ADSR envelope generator.
    struct Envelope
    {
        enum class Phase : uint8_t { Stopped, Attack, Decay, Sustain, Release };

        uint16_t adsr1 = 0;
        uint16_t adsr2 = 0;
        int32_t level = 0;   // 0..0x7FFF
        uint32_t counter = 0;
        Phase phase = Phase::Stopped;

        void keyOn();
        void keyOff();
        // One 48 kHz step. Returns false when the envelope ends the voice.
        bool tick();
        // While counter + quietStep() stays below kCounterEnd, tick() only
        // adds quietStep() to the counter and returns true. kCounterEnd when
        // the next tick may do more (or the phase is Stopped). Valid until
        // the level, the phase or the ADSR registers change.
        uint32_t quietStep() const;
        static constexpr uint32_t kCounterEnd = 0x8000u;
    };

    struct Voice
    {
        VolumeSlide volL, volR;
        uint16_t pitch = 0x3FFF;
        Envelope env;

        uint32_t ssa = 0x5000;   // byte addresses, 16-byte aligned
        uint32_t lsa = 0x5000;
        bool loopSetByWrite = false; // LSAX written since key on

        // The ADPCM decoder: the block being decoded and its next sample.
        uint32_t block = 0x5000;
        int sampleInBlock = 28;  // 28 = the block is used up
        uint8_t blockFlags = 0;
        std::array<int16_t, 28> decoded{};
        int32_t prev1 = 0, prev2 = 0; // the ADPCM filter's history

        // The next four samples to play (oldest first) and the fractional
        // position between window[0] and window[1] (12 bits).
        std::array<int16_t, 4> window{};
        uint32_t position = 0;

        int32_t out = 0; // this tick's output after the envelope (PMON, VOLX)
    };

    // A core's reverb registers. Addresses and sizes are in 16-bit words of
    // sound RAM, relative to the effect area (libsd writes preset value v
    // as v * 4 words, i.e. v * 8 bytes). Names follow PCSX2's V_Reverb; the
    // PS1 names (psx-spx) are in spu2_model.cpp.
    struct ReverbRegs
    {
        uint32_t apf1Size = 0, apf2Size = 0;
        int16_t iirVol = 0, comb1Vol = 0, comb2Vol = 0, comb3Vol = 0, comb4Vol = 0;
        int16_t wallVol = 0, apf1Vol = 0, apf2Vol = 0;
        uint32_t sameLDst = 0, sameRDst = 0, comb1LSrc = 0, comb1RSrc = 0, comb2LSrc = 0, comb2RSrc = 0;
        uint32_t sameLSrc = 0, sameRSrc = 0, diffLDst = 0, diffRDst = 0, comb3LSrc = 0, comb3RSrc = 0;
        uint32_t comb4LSrc = 0, comb4RSrc = 0, diffLSrc = 0, diffRSrc = 0;
        uint32_t apf1LDst = 0, apf1RDst = 0, apf2LDst = 0, apf2RDst = 0;
        int16_t inCoefL = 0, inCoefR = 0;
    };

    struct Core
    {
        std::array<Voice, kVoicesPerCore> voices{};
        uint32_t pmon = 0, non = 0, endx = kVoiceMask;
        uint32_t vmixL = kVoiceMask, vmixEL = kVoiceMask, vmixR = kVoiceMask, vmixER = kVoiceMask;
        uint16_t mmix = 0;
        uint16_t attr = 0;
        VolumeSlide mvolL, mvolR;
        int32_t evolL = 0, evolR = 0;
        int32_t avolL = 0x7FFF, avolR = 0x7FFF;
        int32_t bvolL = 0x7FFF, bvolR = 0x7FFF;
        // Reverb: the effect area (word addresses; the end register only
        // holds bits 16-19, the low 16 bits read as 0xFFFF), the registers,
        // and the half-rate resampling buffers (64 entries, mirrored at +64).
        uint32_t esaWords = 0;
        uint32_t eeaWords = 0;
        ReverbRegs reverb{};
        std::array<std::array<int16_t, 128>, 2> reverbDown{};
        std::array<std::array<int16_t, 128>, 2> reverbUp{};
        uint32_t reverbPos = 0;
        uint32_t noiseCount = 0;
        uint16_t noiseOut = 0;
        // PCM input (sceSdBlockTrans): a ring of stereo frames (L, R), one
        // played per tick through BVOL and the MMIX input gates.
        std::array<int16_t, 2 * kInputCapacity> input{};
        uint32_t inputRead = 0, inputCount = 0;
    };

    class Model
    {
    public:
        Model();

        void reset();

        // Sound RAM.
        bool writeRam(uint32_t address, const uint8_t *data, size_t size);
        bool readRam(uint32_t address, uint8_t *data, size_t size) const;
        const uint8_t *ram() const { return m_ram.data(); }

        void setVoiceParam(int core, int voice, VoiceParam param, uint16_t value);
        uint16_t voiceParam(int core, int voice, VoiceParam param) const;
        void setVoiceAddr(int core, int voice, VoiceAddr which, uint32_t address);
        uint32_t voiceAddr(int core, int voice, VoiceAddr which) const;
        void setSwitch(int core, Switch which, uint32_t mask);
        uint32_t getSwitch(int core, Switch which) const;
        void setCoreParam(int core, CoreParam param, uint16_t value);
        uint16_t coreParam(int core, CoreParam param) const;
        void setCoreAttr(int core, uint16_t value) { m_cores[core & 1].attr = value; }

        // Reverb. ATTR bit 7 enables writing the effect area; the effect
        // output (EVOL) is mixed in either way, as the hardware does.
        void setReverb(int core, const ReverbRegs &regs) { m_cores[core & 1].reverb = regs; }
        const ReverbRegs &reverb(int core) const { return m_cores[core & 1].reverb; }
        // Byte addresses, as libsd passes them (ESA: start; EEA: the end,
        // of which only bits 17-20 count).
        void setEffectStart(int core, uint32_t address);
        void setEffectEnd(int core, uint32_t address);
        uint32_t effectStart(int core) const { return m_cores[core & 1].esaWords << 1; }
        uint32_t effectEnd(int core) const { return (m_cores[core & 1].eeaWords << 1) | 1u; }
        uint16_t coreAttr(int core) const { return m_cores[core & 1].attr; }

        // PCM input. Returns the frames accepted (the rest did not fit).
        size_t pushInput(int core, const int16_t *left, const int16_t *right, size_t frames);
        size_t inputQueued(int core) const { return m_cores[core & 1].inputCount; }
        void clearInput(int core);

        // Produces frames of interleaved stereo 16-bit samples (L, R).
        void mix(int16_t *out, size_t frames);

        const Core &core(int index) const { return m_cores[index & 1]; }

    private:
        // What stays the same for a voice during one mix() call: registers
        // are only written between calls. Only the voices that have work to
        // do get one (gatherVoices).
        struct VoiceRun
        {
            int index = 0;
            int32_t pitch = 0;       // without pitch modulation
            bool modulated = false;  // PMON
            bool noise = false;      // NON
            // All ones where the voice goes into a mix (VMIX), else 0.
            int32_t dryL = 0, dryR = 0, wetL = 0, wetR = 0;
            uint32_t envelopeStep = 0; // Envelope::quietStep, kept current
        };
        struct CoreRun
        {
            std::array<VoiceRun, kVoicesPerCore> voices;
            int count = 0;
            uint32_t noiseLevel = 0, noiseAdd = 0; // from ATTR bits 8-13
        };

        void gatherVoices(Core &core, size_t frames, CoreRun &run);
        void keyOn(Core &core, int voice);
        void loadBlock(Voice &voice, uint32_t address);
        bool nextSample(Core &core, int index, int16_t &sample);
        void advance(Core &core, int index);
        void tickNoise(Core &core, const CoreRun &run);
        void popInput(Core &core, int32_t &left, int32_t &right);
        void mixCore(int index, CoreRun &run, int32_t &dryL, int32_t &dryR, int32_t &wetL, int32_t &wetR);
        void reverbTick(int index, int32_t inL, int32_t inR, int32_t &outL, int32_t &outR);
        int16_t readWord(uint32_t word) const;
        void writeWord(uint32_t word, int32_t value);

        std::array<uint8_t, kRamSize> m_ram{};
        std::array<Core, kCores> m_cores{};
        uint64_t m_tick = 0; // output samples since reset (the reverb alternates L/R on it)
    };

    // The 4-point interpolation weights, 256 phases x 4 taps (gaussian), as
    // the hardware's table (spu2_gauss.cpp).
    const std::array<std::array<int16_t, 4>, 256> &gaussTable();

    // Decodes one 16-byte ADPCM block into 28 samples, updating the filter
    // history. Exposed for the tests.
    void decodeAdpcmBlock(const uint8_t *block, int16_t *samples, int32_t &prev1, int32_t &prev2);
}
