// alasd_native.cpp: the game's sound driver ALASD as the port's own code
// (decision D18 step 3, findings/22 and findings/26).
//
// What the original is
//   ALASD.IRX ("Argonaut_Audio_Driver" 4.06) is an IOP module: an RPC server
//   (SID 0x01212121) for the EE's sound commands, and a 10 ms tick that turns
//   the voices' changes into libsd calls, keeps the reply's status block up
//   to date and streams music and ambience from the disc (through CDARB)
//   into SPU2 sound RAM. Until now it ran in the IOP interpreter (debt T1).
//
// What this file does
//   The same driver, rewritten in C++ from a reading of the module
//   (findings/26 lists every function by its .text offset). It registers a
//   native RPC server for SID 0x01212121 (patch 0085) and marks ALASD.IRX
//   as a native module (patch 0092), so the game's load of ALASD.IRX gets
//   a module ID without the IRX being loaded or run (findings/26 s.9).
//   It drives the SPU2 through the
//   port's native libsd (src/iop/libsd_api.h), reads its streams straight
//   from the disc (NativeImportCall::readDisc) and runs its tick as a timed
//   native callback on the IOP clock (patch 0082).
//
//   The behaviour follows the original closely, quirks included, because the
//   EE reads the reply's status block and the sound must match: the same
//   allocators (handles are IOP addresses in the heap, laid out as in the
//   original), the same list orders,
//   the same libsd calls in the same order (BEN10_TRACE_LIBSD=all compares
//   the two drivers line by line). Two timing differences, both inside a
//   tick's length: disc reads complete at once and are handled at the next
//   tick (CDARB's completion signal), and the SPU2 transfers that ALASD's
//   transfer thread does after the tick run at the end of the tick.
//
//   On the PC the game thread does not wait for the disk (findings/76): a
//   request tells the host's read-ahead thread what it and the stream's next
//   requests need, and takes its bytes when the next tick handles it.
//
// Switches
//   BEN10_NATIVE_ALASD=0 keeps the interpreted ALASD.IRX (the default is the
//   native driver whenever the native libsd is on).
//   BEN10_TRACE_ALASD_NATIVE=1 logs the RPC calls and stream requests.
//
// Records (sizes and offsets of the original, for reading the code side by side)
//   heap      0x1C  lo, curLo, hi, curHi, id, direction       (.bss 0x75B0/0x75CC)
//   state     0x140 allocated first from heap 1                 (.data 0x5118)
//   core      0x5C  two in the state: lists, key on/off masks, effect flags
//   hw voice  0x84  24 per core: register cache, its batch list
//   voice     0xB4  48: the EE's handles ("VVCE" voice, "VVCS" stream,
//                   "VVCA" stream with its own buffers)
//   reply     0x340 the RPC reply and status block (.bss 0x51F0)

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2x/iop/iop_native_imports.h"

#include "iop/libsd_api.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <deque>
#include <vector>

namespace ben10::alasd_native
{
    namespace
    {
        using Ctx = ps2x::iop::NativeImportCall;
        namespace sd = ben10::libsd;

        constexpr uint32_t kSid = 0x01212121u;
        constexpr uint32_t kReplySize = 0x340u;
        constexpr uint32_t kVersion = 0x0406u;            // .data 0x5120: version 4.06
        constexpr uint64_t kTickCycles = 368640u;         // 10 ms at the IOP's 36.864 MHz
        constexpr uint32_t kSectorSize = 2048u;
        constexpr uint32_t kVoiceRecords = 48u;           // 0x3C3C: 0x21C0 / 0xB4
        constexpr uint32_t kRecSize = 0xB4u;
        constexpr uint32_t kHwVoiceSize = 0x84u;

        // Record type words at voice +0x08 ("VVCE", "VVCS", "VVCA" as bytes).
        constexpr uint32_t kTypeVoice = 0x56564345u;
        constexpr uint32_t kTypeStream = 0x56564353u;
        constexpr uint32_t kTypeOwnBuffers = 0x56564341u;

        bool g_trace = false;

        // ------------------------------------------------- intrusive lists
        // ALASD's lists (0xAD4 push, 0xB00 unlink): a node's +0 is "next",
        // +4 is "prev"; the head is a node whose +0 is the first element, so
        // the first element's prev is the head itself. Push is at the front.
        struct Link
        {
            Link *next = nullptr;
            Link *prev = nullptr;
            void *owner = nullptr; // the record this link is part of (nullptr for a head)
        };

        template <typename T>
        T *ownerOf(Link *link)
        {
            return link ? static_cast<T *>(link->owner) : nullptr;
        }

        void push(Link *node, Link *head) // 0xAD4
        {
            node->next = head->next;
            node->prev = head;
            if (head->next)
                head->next->prev = node;
            head->next = node;
        }

        void unlink(Link *node) // 0xB00
        {
            if (node->next)
                node->next->prev = node->prev;
            if (node->prev)
                node->prev->next = node->next;
        }

        // ------------------------------------------------- heaps (0x3898-0x3A14)
        struct Heap
        {
            uint32_t lo = 0, curLo = 0, hi = 0, curHi = 0;
            uint32_t id = 0;
            uint32_t direction = 1; // 1 = from the bottom, else from the top
        };

        struct CoreRec;
        struct VoiceRec;

        // ------------------------------------------------- hardware voice (0x84)
        struct HwVoice
        {
            Link link;                 // +0x00
            CoreRec *core = nullptr;   // +0x08
            uint16_t pausedPitch = 0;  // +0x0C pitch kept while paused (0x2C8C)
            uint16_t voice = 0;        // +0x10
            uint16_t coreIndex = 0;    // +0x12
            uint32_t size14 = 0;       // +0x14 the sample's length (0x2F84)
            uint32_t dirty = 0;        // +0x18 changed registers; bit 31: stream waiting for data
            uint32_t mask = 0;         // +0x1C 1 << voice
            uint32_t nax = 0;          // +0x20 last NAX read
            std::vector<sd::BatchEntry> batch; // +0x24 count, +0x28 entries
            int16_t volTarget[2] = {}; // +0x68 / +0x6A
            uint16_t volMode[2] = {};  // +0x6C / +0x6E slide state (0x23FC)
            uint16_t pitch = 0;        // +0x70
            int16_t envx = 0;          // +0x72
            uint16_t adsr[2] = {};     // +0x74 / +0x76
            int16_t volCache[2] = {};  // +0x78 / +0x7A what the chip was given
            uint32_t ssa = 0;          // +0x7C
            uint32_t lsax = 0;         // +0x80
        };

        // ------------------------------------------------- transfer / request nodes (0x20)
        enum class Callback
        {
            None,
            Data,     // 0x11C4: disc data in the IOP ring
            LastData, // 0x1354: the last data of a non-looping stream
            Xfer,     // 0x314C: a ring-to-SPU2 transfer done
        };

        struct Node
        {
            uint32_t a8 = 0;    // +0x08 disc byte position / IOP source
            uint32_t ac = 0;    // +0x0C IOP destination / SPU2 destination
            uint32_t size = 0;  // +0x10
            uint32_t serial = 0; // +0x14 the stream start's serial
            Callback cb = Callback::None; // +0x18
            VoiceRec *rec = nullptr;      // +0x1C
            uint32_t sectorsDue = 0; // (not in the original) disc sectors that finishDiscReads still has to copy to `ac`
        };

        // A node pool with its queues (0xB48 and friends): `free` holds the
        // unused nodes (popped from the front, pushed at the back).
        struct NodeQueue
        {
            std::deque<Node *> items;
            Node *popFront()
            {
                if (items.empty())
                    return nullptr;
                Node *n = items.front();
                items.pop_front();
                return n;
            }
            void pushBack(Node *n) { items.push_back(n); }
        };

        // ------------------------------------------------- core (0x5C)
        struct CoreRec
        {
            uint32_t magic = 0xFEEDFACEu; // +0x00
            Link freeList;                // +0x04 hardware voices not in use
            Link busyList;                // +0x0C hardware voices in use
            int lock = 1;                 // +0x14 > 0: no flush (during an RPC)
            uint32_t core = 0;            // +0x18
            uint32_t active = 0;          // +0x1C keyed-on voices
            uint32_t kon = 0;             // +0x20 key-ons due at the next flush
            uint32_t koff = 0;            // +0x24 key-offs due
            uint32_t flags = 0;           // +0x28 bits 31/30/29: effect attr / VMIXE / EVOL due; low bits VMIXE
            NodeQueue xferDone, xferFree, xferTodo; // +0x2C, +0x38, +0x44 (core 0 only)
            uint32_t xferDoneSignals = 0; // +0x50 semaphore count
            std::array<HwVoice, 24> voices;
            uint32_t voicesAddress = 0;   // where the 0xC60 bytes of voices were allocated
            sd::EffectAttr attr;          // .bss 0x7530 (core 0) / 0x7570 (core 1)
        };

        // ------------------------------------------------- voice record (0xB4)
        struct Ring
        {
            int32_t filled = 0;  // +0x00 bytes of data in the ring
            int32_t space = 0;   // +0x04 bytes free
            uint32_t pos8 = 0;   // +0x08
            uint32_t readOff = 0;  // +0x0C
            uint32_t writeOff = 0; // +0x10
            uint32_t base = 0;   // +0x14
            uint32_t cursor = 0; // +0x18 (ring A: where the next flag patch goes)
            uint32_t size = 0;   // +0x1C
        };

        struct VoiceRec
        {
            Link link;              // +0x00
            uint32_t type = 0;      // +0x08
            uint32_t serial = 0;    // +0x0C stream start count
            HwVoice *hv[2] = {};    // +0x10 / +0x14
            Ring a;                 // +0x18 IOP ring (disc data)
            Ring b;                 // +0x38 SPU2 ring (what the voice loops over)
            uint32_t flags = 0;     // +0x58 1 stereo, 2 loop, 4 stream, 8 end of file, 0x10 paused,
                                    //       0x20 keyed, 0x100 prefer core 1, 0x200 preload
            uint32_t stateCode = 0; // +0x5C 0 idle, 1 started, 2 playing, 3 released
            uint32_t cdPriority = 0; // +0x60 (CDArb:6's first argument)
            uint32_t sampleAddr = 0; // +0x64 SPU2 address, or disc byte position of a stream
            uint32_t sampleSize = 0; // +0x68
            uint32_t preloadSrc = 0; // +0x6C
            uint32_t preloadLen = 0; // +0x70
            uint32_t discPos = 0;    // +0x74
            int32_t inFlight = 0;    // +0x78 transfers queued
            uint32_t heapDir = 0;    // +0x7C
            uint32_t heapSaved[2] = {}; // +0x80
            uint32_t index = 0;      // +0x88
            uint16_t pending = 0;    // +0x90 changes waiting for the tick
            uint16_t voiceFlags = 0; // +0x92
            uint16_t pitch = 0;      // +0x94
            uint16_t vol[2] = {};    // +0x96 / +0x98
            uint16_t adsr[2] = {};   // +0x9A / +0x9C
            int16_t effectSend = 0;  // +0x9E
            uint32_t a1c = 0;        // +0xA8
            uint32_t address = 0;    // the record's IOP address: the EE's handle
            uint32_t ownBuffer = 0;  // AllocSysMemory block of a "VVCA" record (+0x2C)
        };

        // ------------------------------------------------- the driver state
        struct State
        {
            bool running = false;           // .data 0x5118 != 0
            uint32_t generation = 0;        // stops the ticks of an earlier Init
            Heap heaps[2];                  // 0: SPU2 RAM, 1: IOP RAM
            uint32_t heap1Block = 0;        // AllocSysMemory of heap 1
            std::array<uint8_t, kReplySize> reply{};
            std::array<CoreRec, 2> cores;
            std::array<VoiceRec, kVoiceRecords> recs;
            Link freeVoices;   // +0xC4 "VVCE" records not given out
            Link usedVoices;   // +0xCC voices given out
            Link freeStreams;  // +0xD4 "VVCS" records not given out
            Link usedStreams;  // +0xDC streams given out
            uint32_t initWord = 0; // +0xE4 (Init's third word)
            uint32_t busy = 0;     // +0xF0 RPCs in progress: the tick waits
            uint32_t streamSerial = 0; // +0x11C
            NodeQueue discPending, discFree; // +0x120, +0x12C
            uint32_t discSignals = 0;        // +0x138 semaphore count
            std::vector<Node> discNodes, xferNodes;
        };

        State &st()
        {
            static State s;
            return s;
        }

        // ------------------------------------------------- reply helpers
        void put32(uint32_t at, uint32_t v)
        {
            auto &r = st().reply;
            for (int i = 0; i < 4; ++i)
                r[at + i] = static_cast<uint8_t>(v >> (8 * i));
        }
        void put16(uint32_t at, uint16_t v)
        {
            auto &r = st().reply;
            r[at] = static_cast<uint8_t>(v);
            r[at + 1] = static_cast<uint8_t>(v >> 8);
        }
        uint32_t get32(uint32_t at)
        {
            const auto &r = st().reply;
            return r[at] | (r[at + 1] << 8) | (r[at + 2] << 16) | (static_cast<uint32_t>(r[at + 3]) << 24);
        }

        // The status record of a hardware voice: reply + 0x3C + 12 * (core * 24 + voice).
        //   +0 the voice record's address, +4 low half ENVX (0xFFFF = just keyed on,
        //   0 = ended) and bit 18 "disc data on the way", +8 play position (0x25C8).
        uint32_t statusOf(const HwVoice &hv)
        {
            return 0x3Cu + 12u * (hv.coreIndex * 24u + hv.voice);
        }

        // ------------------------------------------------- heaps
        void heapInit(Heap &h, uint32_t id, uint32_t lo, uint32_t hi) // 0x3898
        {
            h.lo = lo;
            h.curLo = lo;
            h.hi = hi;
            h.curHi = hi;
            h.id = id;
            h.direction = 1;
        }

        void heapReport(const Heap &h) // the tail of 0x38E4 / 0x3A14
        {
            if (!st().running)
                return;
            put32(0x10u + 4u * h.id, h.hi - h.lo);
            put32(0x18u + 4u * h.id, h.curHi - h.curLo);
        }

        uint32_t heapAlloc(Heap &h, uint32_t size, uint32_t direction) // 0x38E4
        {
            const uint32_t rounded = (size + 0x3Fu) & ~0x3Fu;
            if (size == 0u)
                return 0u;
            if (direction == 2u)
                direction = h.direction;
            if (h.curHi - h.curLo < rounded)
            {
                std::fprintf(stderr, "[alasd] alMemAlloc[%s] failed [%u/%u]\n", h.id == 1u ? "IOP" : "SPU",
                             rounded, h.curHi - h.curLo);
                return 0u;
            }
            uint32_t address;
            if (direction == 1u)
            {
                address = h.curLo;
                h.curLo += rounded;
            }
            else
            {
                h.curHi -= rounded;
                address = h.curHi;
            }
            heapReport(h);
            return address;
        }

        void heapRestore(Heap &h, const uint32_t saved[2], uint32_t direction) // 0x3A14
        {
            if ((direction == 0u || direction == 2u) && static_cast<int32_t>(h.curHi) < static_cast<int32_t>(saved[1]))
                h.curHi = saved[1];
            if (direction - 1u < 2u && static_cast<int32_t>(saved[0]) < static_cast<int32_t>(h.curLo))
                h.curLo = saved[0];
            heapReport(h);
        }

        // ------------------------------------------------- hardware voice helpers
        void batchSet(HwVoice &hv, uint16_t func, uint16_t entry, uint32_t value) // 0x2C0C
        {
            for (sd::BatchEntry &e : hv.batch)
            {
                if (e.func == func && e.entry == entry)
                {
                    e.value = value;
                    return;
                }
            }
            hv.batch.push_back({func, entry, value});
        }

        uint16_t voiceEntry(const HwVoice &hv, uint16_t reg) // core | 0x3E (this voice) | reg
        {
            return static_cast<uint16_t>(hv.coreIndex | 0x3Eu | reg);
        }

        void pauseVoice(HwVoice *hv, bool on) // 0x2C8C: a paused voice plays at pitch 0
        {
            if (!hv)
                return;
            if (on)
            {
                if (hv->pitch == 0u)
                    return;
                hv->pausedPitch = hv->pitch;
                hv->pitch = 0;
                hv->dirty |= 0x10u;
                batchSet(*hv, 1u, voiceEntry(*hv, 0x200u), 0u);
            }
            else
            {
                if (hv->pausedPitch == 0u)
                    return;
                hv->pitch = hv->pausedPitch;
                hv->pausedPitch = 0;
                hv->dirty |= 0x10u;
                batchSet(*hv, 1u, voiceEntry(*hv, 0x200u), hv->pitch);
            }
        }

        void setPitch(HwVoice *hv, uint16_t pitch) // 0x2F18
        {
            if (!hv)
                return;
            if (hv->pausedPitch != 0u)
            {
                hv->pausedPitch = pitch;
                return;
            }
            if (hv->pitch == pitch)
                return;
            hv->pitch = pitch;
            hv->dirty |= 0x10u;
            batchSet(*hv, 1u, voiceEntry(*hv, 0x200u), pitch);
        }

        void setSsa(HwVoice *hv, uint32_t address, uint32_t size, uint32_t offset) // 0x2F84
        {
            if (!hv)
                return;
            hv->nax = address;
            hv->size14 = size;
            if (hv->ssa == address)
                return;
            hv->ssa = address;
            hv->dirty |= 0x2040u;
            batchSet(*hv, 3u, voiceEntry(*hv, 0x2040u), address - offset);
        }

        void setLsax(HwVoice *hv, uint32_t address) // 0x2FDC
        {
            if (!hv || hv->lsax == address)
                return;
            hv->lsax = address;
            hv->dirty |= 0x2140u;
            batchSet(*hv, 3u, voiceEntry(*hv, 0x2140u), address);
        }

        void setAdsr(HwVoice *hv, uint16_t adsr1, uint16_t adsr2) // 0x302C
        {
            if (!hv)
                return;
            if (hv->adsr[0] != adsr1)
            {
                hv->adsr[0] = adsr1;
                hv->dirty |= 0x20000u;
                batchSet(*hv, 1u, voiceEntry(*hv, 0x300u), adsr1);
            }
            if (hv->adsr[1] != adsr2)
            {
                hv->adsr[1] = adsr2;
                hv->dirty |= 0x40000u;
                batchSet(*hv, 1u, voiceEntry(*hv, 0x400u), adsr2);
            }
        }

        uint16_t voxEntry(const HwVoice &hv, uint16_t reg) // core | voice << 1 | reg
        {
            return static_cast<uint16_t>(hv.coreIndex | (hv.voice << 1) | reg);
        }

        // 0x2D28: volumes. A voice not keyed on gets them at once; a playing
        // one slides to them over the next ticks (0x23FC in the flush).
        void setVolume(Ctx &ctx, HwVoice *hv, const uint16_t vol[2])
        {
            if (!hv)
                return;
            const uint16_t left = vol[0] & 0x7FFFu;
            const uint16_t right = vol[1] & 0x7FFFu;
            if (hv->core->active & hv->mask)
            {
                if (hv->volTarget[0] != static_cast<int16_t>(left))
                {
                    hv->volTarget[0] = static_cast<int16_t>(left);
                    hv->volMode[0] = static_cast<uint16_t>(left >> 14);
                    const uint16_t now = static_cast<uint16_t>(sd::getParam(ctx, voxEntry(*hv, 0x600u)) >> 1);
                    if (static_cast<int32_t>(static_cast<int16_t>(vol[0])) < static_cast<int32_t>(now))
                        hv->volMode[0] |= 4u;
                }
                if (hv->volTarget[1] != static_cast<int16_t>(right))
                {
                    hv->volTarget[1] = static_cast<int16_t>(right);
                    hv->volMode[1] = static_cast<uint16_t>(right >> 14);
                    const uint16_t now = static_cast<uint16_t>(sd::getParam(ctx, voxEntry(*hv, 0x700u)) >> 1);
                    if (static_cast<int32_t>(static_cast<int16_t>(vol[1])) < static_cast<int32_t>(now))
                        hv->volMode[1] |= 4u;
                }
                return;
            }
            hv->volMode[0] = 0;
            hv->volMode[1] = 0;
            hv->volCache[0] = hv->volTarget[0] = static_cast<int16_t>(left);
            hv->volCache[1] = hv->volTarget[1] = static_cast<int16_t>(right);
            batchSet(*hv, 1u, voiceEntry(*hv, 0x000u), left);
            batchSet(*hv, 1u, voiceEntry(*hv, 0x100u), right);
            hv->dirty |= 3u;
        }

        // 0x23B4: the slide rate for a distance.
        uint16_t slideRate(int32_t distance)
        {
            int k = 0;
            if (((distance >> 1) & 0x2000) == 0)
            {
                for (k = 1; k < 4; ++k)
                {
                    if ((distance >> 1) & (0x2000 >> k))
                        break;
                }
                if (k == 4)
                    k = 4; // the loop leaves k = 4 when no bit is found
            }
            return static_cast<uint16_t>(((k * 4) + 0x23) & 0xFFF);
        }

        // 0x23FC: move a playing voice's volume towards its target. Returns
        // true when the target was written directly (the slide is over).
        // mode: bits 0-1 the phase state, bit 2 "decreasing" (0x2D28).
        bool slideVolume(HwVoice &hv, uint16_t param, int16_t target, int16_t current, uint16_t &mode)
        {
            const int16_t target2 = static_cast<int16_t>(target << 1);
            uint32_t low = mode & 3u;
            const uint32_t dec = mode & 4u;
            const uint16_t entry = voiceEntry(hv, param);
            bool checkBit1 = true;
            if (low == 1u)
            {
                if (current != 0)
                {
                    if ((current & 0x8000) == 0)
                    {
                        mode = static_cast<uint16_t>(dec | 3u);
                        batchSet(hv, 1u, entry, 0xA023u);
                        return false;
                    }
                }
            }
            else if (low == 0u)
            {
                if (current & 0x8000)
                {
                    mode = static_cast<uint16_t>(dec | 2u);
                    batchSet(hv, 1u, entry, 0xB023u);
                    return false;
                }
            }
            (void)checkBit1;
            if (low & 2u)
            {
                if (current != 0)
                    return false; // still crossing zero
                low &= ~2u;
                mode = static_cast<uint16_t>(low | dec);
            }
            int16_t diff = static_cast<int16_t>(current - target2);
            if (diff < 0)
                diff = static_cast<int16_t>(target2 - current);
            int32_t distance = diff;
            if ((dec == 0u && target2 < current) || (dec != 0u && current < target2))
                distance = 0;
            if (distance < 0x201)
            {
                batchSet(hv, 1u, entry, static_cast<uint16_t>(target));
                return true;
            }
            const uint16_t rate = slideRate(distance);
            uint16_t value;
            if (low == 0u)
                value = static_cast<uint16_t>(current < target2 ? (rate | 0x8000u) : (rate | 0xA000u));
            else
                value = static_cast<uint16_t>(target2 < current ? (rate | 0x9000u) : (rate | 0xB000u));
            batchSet(hv, 1u, entry, value);
            return false;
        }

        void keyOn(HwVoice *hv, bool stream) // 0x29F0
        {
            if (!hv)
                return;
            CoreRec &core = *hv->core;
            if (core.koff & hv->mask)
                core.koff &= ~hv->mask;
            hv->envx = -1;
            put16(statusOf(*hv) + 4u, 0xFFFFu);
            core.kon |= hv->mask;
            if (stream)
            {
                hv->dirty |= 0x80000000u;
                pauseVoice(hv, true);
            }
        }

        void keyOff(HwVoice *hv) // 0x2AB0
        {
            if (!hv)
                return;
            CoreRec &core = *hv->core;
            pauseVoice(hv, false);
            hv->dirty &= 0x7FFFFFFFu;
            if (core.kon & hv->mask)
                core.kon &= ~hv->mask;
            if (core.active & hv->mask)
            {
                core.koff |= hv->mask;
                setLsax(hv, 0x5000u);
            }
            else
            {
                hv->envx = 0;
                put16(statusOf(*hv) + 4u, 0u);
            }
        }

        void effectSend(HwVoice *hv, int16_t on) // 0x2B8C: reverb send, core 1 only
        {
            if (!hv)
                return;
            CoreRec &core = *hv->core;
            if (core.core == 0u)
                return;
            if (on)
            {
                if (!(core.flags & hv->mask))
                    core.flags |= 0x40000000u | hv->mask;
            }
            else if (core.flags & hv->mask)
            {
                core.flags = (core.flags & ~hv->mask) | 0x40000000u;
            }
        }

        // ------------------------------------------------- voice allocation (0x1F74 / 0x2228)
        uint32_t releaseVoices(VoiceRec &rec) // 0x2228
        {
            uint32_t mask = 0;
            for (int i = 0; i < 2; ++i)
            {
                HwVoice *hv = rec.hv[i];
                if (!hv)
                    continue;
                CoreRec &core = *hv->core;
                core.koff |= hv->mask;
                unlink(&hv->link);
                push(&hv->link, &core.freeList);
                if (i == 1)
                    hv->pausedPitch = 0; // (0x2360: the second voice clears +0x0C first)
                hv->volMode[0] = 0;
                hv->volMode[1] = 0;
                hv->pausedPitch = 0;
                hv->volTarget[0] = hv->volCache[0];
                hv->volTarget[1] = hv->volCache[1];
                const uint32_t s = statusOf(*hv);
                put32(s + 0u, 0u);
                put32(s + 8u, 0u);
                rec.hv[i] = nullptr;
                mask = i == 0 ? hv->mask : (mask | hv->mask);
            }
            return mask;
        }

        HwVoice *takeVoice(int preferred, int &usedCore)
        {
            State &s = st();
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                const int c = attempt == 0 ? preferred : (preferred ^ 1);
                CoreRec &core = s.cores[c];
                if (core.freeList.next)
                {
                    HwVoice *hv = ownerOf<HwVoice>(core.freeList.next);
                    unlink(&hv->link);
                    push(&hv->link, &core.busyList);
                    usedCore = c;
                    return hv;
                }
            }
            return nullptr;
        }

        void claimVoice(VoiceRec &rec, HwVoice *hv, int slot)
        {
            hv->dirty = 0;
            hv->envx = -1;
            hv->pitch = 0xFFFFu;
            hv->pausedPitch = 0;
            rec.hv[slot] = hv;
            const uint32_t s = statusOf(*hv);
            put32(s + 4u, 0u);
            put16(s + 4u, 0xFFFFu);
            put32(s + 8u, 0u);
            put32(s + 0u, rec.address);
        }

        void clearSlot(VoiceRec &rec)
        {
            put32(0x27Cu + 4u * rec.index, 0u);
        }

        // 0x1F74: give a record one or two hardware voices, the preferred
        // core first. Quirk kept: when no core has a free voice, the record
        // keeps the voice it had before (still on the free list).
        bool allocVoices(VoiceRec &rec, int count, bool preferCore1)
        {
            int preferred = preferCore1 ? 1 : 0;
            HwVoice *previous = rec.hv[0];
            releaseVoices(rec);
            HwVoice *hv = nullptr;
            int usedCore = preferred;
            hv = takeVoice(preferred, usedCore);
            if (!hv && previous)
                hv = previous;
            if (usedCore != preferred)
                preferred = usedCore; // 0x2004: the second voice prefers the core the first came from
            if (hv)
                claimVoice(rec, hv, 0);
            if (count != 2)
                return hv != nullptr;
            HwVoice *second = takeVoice(preferred, usedCore);
            if (second)
            {
                claimVoice(rec, second, 1);
                return true;
            }
            if (rec.hv[0])
            {
                clearSlot(rec);
                rec.stateCode = 0;
                rec.pending = 0;
                releaseVoices(rec);
            }
            return false;
        }

        // ------------------------------------------------- the transfers (rings)
        void markLoading(VoiceRec &rec, bool on) // 0x37E0: bit 18 of the status word +4
        {
            for (HwVoice *hv : rec.hv)
            {
                if (!hv)
                    continue;
                const uint32_t at = statusOf(*hv) + 4u;
                put32(at, (get32(at) & 0xFFFBFFFFu) | (on ? 0x40000u : 0u));
            }
        }

        // 0x11C4 / 0x1354: disc data arrived in ring A. Mark the ADPCM blocks
        // that will land at the start and the end of ring B with the loop
        // flags (6 = loop start, 3 = loop end + repeat; 1 = end, for the last
        // data), so the voice loops over ring B.
        void dataArrived(Ctx &ctx, VoiceRec &rec, uint32_t serial, uint32_t bytes, bool last)
        {
            int32_t remain = static_cast<int32_t>((bytes + 0x7FFu) & ~0x7FFu);
            if (serial != rec.serial)
                return;
            rec.a.filled += remain;
            auto poke = [&](uint32_t address, uint8_t value) { (void)ctx.writeMemory(address, &value, 1); };
            while (remain > 0)
            {
                int32_t m = static_cast<int32_t>(rec.b.size);
                if (remain < m)
                    m = remain;
                const int32_t off = static_cast<int32_t>(rec.b.cursor - rec.b.base);
                if (static_cast<int32_t>(rec.b.size) < off + m)
                    m = static_cast<int32_t>(rec.b.size) - off;
                const int channels = static_cast<int>(rec.flags & 1u) + 1;
                int32_t chunkEnd = m;
                bool lastFlagDone = false;
                for (int k = 0; k < channels; ++k)
                {
                    if (off == 0)
                        poke(rec.a.cursor + (static_cast<uint32_t>(k) << 10) + 1u, 6u);
                    if (last)
                    {
                        // 0x1354: the data's very end (remain == m) gets "end";
                        // otherwise the ring B end gets "loop end + repeat".
                        if (remain - m == 0)
                        {
                            poke(rec.a.cursor + static_cast<uint32_t>(chunkEnd) - 0xFu, 1u);
                            lastFlagDone = true;
                        }
                        else if (off + m >= static_cast<int32_t>(rec.b.size))
                        {
                            poke(rec.a.cursor + static_cast<uint32_t>(chunkEnd) - 0xFu, 3u);
                        }
                    }
                    else if (off + m >= static_cast<int32_t>(rec.b.size))
                    {
                        poke(rec.a.cursor + static_cast<uint32_t>(chunkEnd) - 0xFu, 3u);
                    }
                    chunkEnd -= 0x400;
                }
                (void)lastFlagDone;
                rec.a.cursor += static_cast<uint32_t>(m);
                if (rec.a.cursor >= rec.a.base + rec.a.size)
                    rec.a.cursor = rec.a.base;
                rec.b.cursor += static_cast<uint32_t>(m);
                if (rec.b.cursor >= rec.b.base + rec.b.size)
                    rec.b.cursor = rec.b.base;
                remain -= m;
            }
        }

        void xferArrived(VoiceRec &rec, uint32_t serial, uint32_t bytes) // 0x314C
        {
            if (serial == rec.serial)
            {
                rec.b.filled += static_cast<int32_t>(bytes);
                rec.a.space += static_cast<int32_t>(bytes);
            }
            rec.inFlight -= 1;
            if (static_cast<int32_t>(rec.a.size) < rec.a.space)
                rec.a.space = static_cast<int32_t>(rec.a.size);
            if (static_cast<int32_t>(rec.b.size) < rec.b.filled)
                rec.b.filled = static_cast<int32_t>(rec.b.size);
        }

        void runCallback(Ctx &ctx, const Node &n)
        {
            if (!n.rec)
                return;
            switch (n.cb)
            {
            case Callback::Data: dataArrived(ctx, *n.rec, n.serial, n.size, false); break;
            case Callback::LastData: dataArrived(ctx, *n.rec, n.serial, n.size, true); break;
            case Callback::Xfer: xferArrived(*n.rec, n.serial, n.size); break;
            case Callback::None: break;
            }
        }

        constexpr uint32_t kRequestSectors = 8u; // half of ring A, one request
        // The two requests after the current one: at the least a few hundred
        // milliseconds of sound, longer than a slow disk takes.
        constexpr uint32_t kSectorsAhead = 2u * kRequestSectors;

        // Tells the host which sectors the stream needs next: the ones from
        // discPos on, not past its end.
        void prefetchAhead(Ctx &ctx, const VoiceRec &rec, uint32_t discPos)
        {
            const uint32_t end = rec.sampleAddr + rec.sampleSize;
            if (discPos >= end)
                return;
            ctx.prefetchDisc(discPos >> 11, std::min(kSectorsAhead, (end - discPos + 0x7FFu) >> 11));
        }

        // Copies the requested disc data into the rings, in the order of the
        // requests. streamRequest used to do it on the spot; now the host
        // has the time up to the next tick to load it. Nothing can tell the
        // difference, because everything here that touches IOP RAM or gives
        // it away calls this first: the tick (the loop flags), the RPCs that
        // could, a preload, and a transfer out of a requested part
        // (requestedOverlaps). The EE's own SIF DMA does not, and it writes
        // the buffers behind the rings: a request that runs past its ring's
        // end is copied on the spot (streamRequest).
        void finishDiscReads(Ctx &ctx)
        {
            for (Node *node : st().discPending.items)
            {
                if (node->sectorsDue == 0u)
                    continue;
                const uint32_t lsn = node->a8 >> 11;
                std::vector<uint8_t> data(static_cast<size_t>(node->sectorsDue) * kSectorSize);
                const bool ok = ctx.readDisc(lsn, node->sectorsDue, data.data());
                if (ok)
                    (void)ctx.writeMemory(node->ac, data.data(), data.size());
                if (g_trace)
                    std::fprintf(stderr, "[alasd] disc LSN %u x%u -> IOP 0x%X%s\n", lsn, node->sectorsDue, node->ac,
                                 ok ? "" : " (read failed)");
                node->sectorsDue = 0u;
            }
        }

        // Is part of this IOP RAM still to come from the disc? In a ring the
        // requests are for free space and the transfers for filled space,
        // so normally not. But a request that ends early for lack of nodes
        // (streams of a few sectors) puts the ring's halves out of step, and
        // later requests then run past its end, into the next ring; the
        // original does the same.
        bool requestedOverlaps(uint32_t address, uint32_t size)
        {
            for (const Node *node : st().discPending.items)
                if (node->sectorsDue != 0u && address < node->ac + node->sectorsDue * kSectorSize &&
                    node->ac < address + size)
                    return true;
            return false;
        }

        // 0x153C: ask for disc data into ring A when half of it is free.
        void streamRequest(Ctx &ctx, VoiceRec &rec)
        {
            State &s = st();
            if (rec.stateCode == 0u || (rec.flags & 8u))
                return;
            const uint32_t half = rec.a.size >> 1;
            if ((static_cast<uint32_t>(rec.a.space) & ~0x7FFu) < half || half == 0u)
                return;
            uint32_t chunk = half;
            while (chunk != 0u)
            {
                const uint32_t end = rec.sampleAddr + rec.sampleSize;
                uint32_t n = end - rec.discPos;
                if (rec.flags & 8u)
                    return;
                if (rec.flags & 0x40u)
                {
                    if (!(rec.flags & 0x80u))
                        return;
                }
                if (chunk < n)
                    n = chunk;
                Callback cb = Callback::Data;
                if (!(rec.discPos + n < end) && !(rec.flags & 2u))
                    cb = Callback::LastData;
                Node *node = s.discFree.popFront();
                if (!node)
                    return;
                node->a8 = rec.discPos;
                node->ac = rec.a.base + rec.a.writeOff;
                node->size = n;
                node->cb = cb;
                node->rec = &rec;
                node->serial = rec.serial;
                s.discPending.pushBack(node);
                const uint32_t rounded = (n + 0x7FFu) & ~0x7FFu;
                chunk -= rounded;
                rec.a.space -= static_cast<int32_t>(rounded);
                rec.a.writeOff += rounded;
                if (rec.a.writeOff >= rec.a.size)
                    rec.a.writeOff = 0u;
                if (rec.flags & 0x40u)
                {
                    ++s.discSignals; // (never set in this game: memory streams)
                    continue;
                }
                const uint32_t lsn = node->a8 >> 11;
                const uint32_t sectors = rounded >> 11;
                rec.discPos += rounded;
                if (rec.discPos >= end)
                {
                    if (cb == Callback::Data)
                        rec.discPos = rec.sampleAddr; // loop
                    else
                        rec.flags |= 8u; // end of file
                }
                markLoading(rec, true);
                // CDArb:6: CDARB reads the sectors into the IOP ring and
                // signals ALASD; here the read is done by the next tick,
                // which takes the signal.
                node->sectorsDue = sectors;
                ctx.prefetchDisc(lsn, sectors);
                if (node->ac + rounded > rec.a.base + rec.a.size)
                    finishDiscReads(ctx); // past the ring: before the EE can write there
                if (!(rec.flags & 8u))
                    prefetchAhead(ctx, rec, rec.discPos);
                if (g_trace)
                    std::fprintf(stderr, "[alasd] stream %u: disc LSN %u x%u -> IOP 0x%X\n", rec.index, lsn, sectors,
                                 node->ac);
                ++s.discSignals;
            }
        }

        // 0x1110: the disc reads that completed, oldest first.
        void streamService(Ctx &ctx)
        {
            State &s = st();
            while (s.discSignals > 0u)
            {
                --s.discSignals;
                Node *node = s.discPending.popFront();
                if (!node)
                    continue;
                if (node->cb != Callback::None && node->rec)
                {
                    markLoading(*node->rec, false);
                    runCallback(ctx, *node);
                }
                s.discFree.pushBack(node);
            }
        }

        // 0x3398: queue ring A -> ring B transfers for ALASD's transfer thread.
        void streamToSpu(VoiceRec &rec)
        {
            State &s = st();
            CoreRec &core0 = s.cores[0];
            const uint32_t stereo = rec.flags & 1u;
            const uint32_t half = rec.b.size >> stereo;
            if (rec.b.space < 0x800 || rec.a.filled < 0x800)
                return;
            uint32_t readOff = rec.a.readOff;
            uint32_t writeOff = rec.b.writeOff;
            int32_t budget = static_cast<int32_t>(static_cast<uint32_t>(rec.b.space) & ~0x7FFu);
            while (budget != 0)
            {
                int32_t n = static_cast<int32_t>(rec.b.size) - static_cast<int32_t>(writeOff << stereo);
                if (rec.a.filled < n)
                    n = rec.a.filled;
                if (stereo && n > 0x800)
                    n = 0x800;
                if (static_cast<uint32_t>(budget) < static_cast<uint32_t>(n))
                    n = budget;
                if (n <= 0)
                    break;
                const uint32_t size = ((static_cast<uint32_t>(n) >> stereo) + 0x3Fu) & ~0x3Fu;
                uint32_t channelOffset = 0;
                for (uint32_t k = 0; k < stereo + 1u; ++k)
                {
                    Node *node = core0.xferFree.popFront();
                    if (!node)
                        return; // (the original returns here without saving the offsets)
                    node->cb = Callback::Xfer;
                    node->rec = &rec;
                    node->serial = rec.serial;
                    node->a8 = rec.a.base + readOff;
                    node->ac = rec.b.base + writeOff + channelOffset;
                    node->size = size;
                    readOff += size;
                    if (readOff >= rec.a.size)
                        readOff = 0u;
                    if (stereo == 0u || k == 1u)
                    {
                        writeOff += size;
                        if (writeOff >= half)
                            writeOff = 0u;
                    }
                    channelOffset += half;
                    rec.inFlight += 1;
                    core0.xferTodo.pushBack(node);
                }
                rec.a.filled -= n;
                budget -= n;
                rec.b.space -= n;
            }
            rec.a.readOff = readOff;
            rec.b.writeOff = writeOff;
        }

        // ALASD's transfer thread (0x326C): the queued transfers, IOP ring ->
        // SPU2 RAM; each done one is signalled to the next flush.
        void runTransfers(Ctx &ctx)
        {
            CoreRec &core0 = st().cores[0];
            while (Node *node = core0.xferTodo.popFront())
            {
                core0.xferDone.pushBack(node);
                if (requestedOverlaps(node->a8, node->size))
                    finishDiscReads(ctx);
                (void)sd::voiceTransStatus(ctx, 0u, 0u);
                (void)sd::voiceTrans(ctx, 0u, 0u, node->a8, node->ac, node->size);
                (void)sd::voiceTransStatus(ctx, 0u, 1u);
                ++core0.xferDoneSignals;
            }
        }

        void transfersDone(Ctx &ctx, CoreRec &core) // 0x31E0
        {
            while (core.xferDoneSignals > 0u)
            {
                --core.xferDoneSignals;
                Node *node = core.xferDone.popFront();
                if (!node)
                    continue;
                runCallback(ctx, *node);
                core.xferFree.pushBack(node);
            }
        }

        // 0x362C: a stream that starts with data already in IOP RAM.
        void preload(Ctx &ctx, VoiceRec &rec, uint32_t source, uint32_t length)
        {
            finishDiscReads(ctx); // this reads and writes IOP RAM
            uint32_t copied = 0;
            while (length != 0u)
            {
                const uint32_t end = rec.sampleAddr + rec.sampleSize;
                if (rec.flags & 8u)
                    return;
                uint32_t n = end - rec.discPos;
                if (length < n)
                    n = length;
                Callback cb = Callback::Data;
                if (!(rec.discPos + n < end) && !(rec.flags & 2u))
                    cb = Callback::LastData;
                n = (n + 0x7FFu) & ~0x7FFu;
                std::vector<uint8_t> data(n);
                if (ctx.readMemory(source + copied, data.data(), n))
                    (void)ctx.writeMemory(rec.a.base + rec.a.writeOff, data.data(), n);
                length -= n;
                rec.a.space -= static_cast<int32_t>(n);
                rec.a.writeOff += n;
                if (rec.a.writeOff >= rec.a.size)
                    rec.a.writeOff = 0u;
                copied += n;
                rec.discPos += n;
                if (rec.discPos >= end)
                {
                    if (cb == Callback::Data)
                        rec.discPos = rec.sampleAddr;
                    else
                        rec.flags |= 8u;
                }
                dataArrived(ctx, rec, rec.serial, n, cb == Callback::LastData);
            }
        }

        void streamStart(VoiceRec &rec, uint32_t priority) // 0x471C
        {
            State &s = st();
            rec.a.filled = 0;
            rec.a.space = static_cast<int32_t>(rec.a.size);
            rec.a.pos8 = 0;
            rec.a.readOff = 0;
            rec.a.writeOff = 0;
            rec.a.cursor = rec.a.base;
            rec.b.filled = 0;
            rec.b.space = static_cast<int32_t>(rec.b.size);
            rec.b.readOff = 0;
            rec.b.writeOff = 0;
            rec.b.pos8 = rec.b.base;
            rec.b.cursor = rec.b.base;
            rec.cdPriority = priority;
            rec.discPos = rec.sampleAddr;
            ++s.streamSerial;
            rec.serial = s.streamSerial;
            rec.stateCode = 1;
        }

        // ------------------------------------------------- the per-voice update (0x3F08)
        void updateVoice(Ctx &ctx, VoiceRec &rec)
        {
            const uint16_t m = rec.pending;
            const uint16_t f = rec.voiceFlags;
            rec.pending = 0;
            HwVoice *&hv0 = rec.hv[0];
            HwVoice *&hv1 = rec.hv[1];
            const auto stereo = [&] { return (rec.flags & 1u) != 0u; };

            if (m & 0x08u) // start
            {
                rec.flags = f & 1u;
                if (f & 2u)
                    rec.flags |= 4u;
                if (f & 4u)
                    rec.flags |= 2u;
                if (f & 0x10u)
                    rec.flags |= 0x100u;
                if (f & 0x20u)
                    rec.flags |= 0x200u;
                if ((rec.flags & 1u) && !(rec.flags & 4u))
                    return; // stereo only for streams
                if (!allocVoices(rec, static_cast<int>(rec.flags & 1u) + 1, (rec.flags & 0x100u) != 0u))
                    return;
                rec.stateCode = 1;
                if (rec.flags & 4u)
                {
                    uint32_t n = rec.b.size;
                    const bool st2 = (rec.flags & 1u) != 0u;
                    if (st2)
                        n >>= 1;
                    setLsax(hv0, rec.b.base);
                    setSsa(hv0, rec.b.base, n, 0u);
                    if (st2)
                    {
                        setLsax(hv1, rec.b.base + n);
                        setSsa(hv1, rec.b.base + n, n, 0u);
                    }
                    streamStart(rec, rec.a1c);
                    if (rec.flags & 0x200u)
                        preload(ctx, rec, rec.preloadSrc, rec.preloadLen);
                }
                else
                {
                    setLsax(hv0, (rec.flags & 2u) ? rec.sampleAddr : 0x5000u);
                    setSsa(hv0, rec.sampleAddr, rec.sampleSize, 0u);
                }
            }
            if (m & 0x01u)
            {
                if (stereo())
                {
                    const uint16_t left[2] = {rec.vol[0], 0};
                    const uint16_t right[2] = {0, rec.vol[1]};
                    setVolume(ctx, hv0, left);
                    setVolume(ctx, hv1, right);
                }
                else
                {
                    setVolume(ctx, hv0, rec.vol);
                }
            }
            if (m & 0x02u)
            {
                setPitch(hv0, rec.pitch);
                if (stereo())
                    setPitch(hv1, rec.pitch);
            }
            if (m & 0x04u)
            {
                setAdsr(hv0, rec.adsr[0], rec.adsr[1]);
                if (stereo())
                    setAdsr(hv1, rec.adsr[0], rec.adsr[1]);
            }
            if (m & 0x10u) // key on
            {
                if (rec.voiceFlags & 4u)
                    rec.flags |= 2u;
                else
                    rec.flags &= ~2u;
                if (rec.flags & 0x10u)
                {
                    rec.flags &= ~0x10u;
                    pauseVoice(hv0, false);
                    if (stereo())
                        pauseVoice(hv1, false);
                }
                if (!(rec.flags & 0x20u))
                {
                    keyOn(hv0, (rec.flags & 4u) != 0u);
                    if (stereo())
                        keyOn(hv1, (rec.flags & 4u) != 0u);
                    rec.flags |= 0x20u;
                }
                rec.stateCode = 2;
            }
            if (m & 0x80u)
            {
                effectSend(hv0, rec.effectSend);
                if (stereo())
                    effectSend(hv1, rec.effectSend);
            }
            if (m & 0x20u) // key off
            {
                keyOff(hv0);
                if (stereo())
                    keyOff(hv1);
                rec.stateCode = 3;
                return;
            }
            if (m & 0x40u) // pause
            {
                rec.flags |= 0x10u;
                pauseVoice(hv0, true);
                if (stereo())
                    pauseVoice(hv1, true);
            }
        }

        void endRecord(VoiceRec &rec)
        {
            clearSlot(rec);
            rec.stateCode = 0;
            rec.pending = 0;
            releaseVoices(rec);
        }

        // 0x43A4: every voice and stream given out, once per tick.
        void updateVoices(Ctx &ctx)
        {
            State &s = st();
            for (Link *l = s.usedStreams.next; l;)
            {
                VoiceRec &rec = *ownerOf<VoiceRec>(l);
                l = l->next;
                if (rec.stateCode == 0u)
                    continue;
                updateVoice(ctx, rec);
                if (rec.stateCode == 1u)
                    continue;
                HwVoice *hv = rec.hv[0];
                if (!hv || hv->envx == 0)
                {
                    if (rec.inFlight == 0)
                        endRecord(rec);
                    continue;
                }
                const uint32_t stereoShift = rec.flags & 1u;
                const uint32_t playPos = hv->nax;
                streamToSpu(rec);
                streamRequest(ctx, rec);
                if (static_cast<int32_t>(hv->dirty) < 0) // waiting for data before it plays
                {
                    bool ready = !(rec.b.filled < static_cast<int32_t>(rec.b.size));
                    if (!ready && rec.b.filled >= 0x800 && (rec.flags & 8u))
                        ready = true;
                    if (ready && !(rec.flags & 0x10u))
                    {
                        pauseVoice(hv, false);
                        HwVoice *hv1 = rec.hv[1];
                        if (hv1 && static_cast<int32_t>(hv1->dirty) < 0)
                            pauseVoice(hv1, false);
                    }
                    continue;
                }
                // Playing: what the voice consumed since the last tick
                // (its NAX, read at the last flush, against ring B).
                if (static_cast<int32_t>(playPos) < static_cast<int32_t>(rec.b.base))
                    continue;
                int32_t used;
                if (playPos < rec.b.pos8)
                    used = static_cast<int32_t>(playPos + hv->size14 - rec.b.pos8);
                else
                    used = static_cast<int32_t>(playPos - rec.b.pos8);
                if (used < 0)
                    used = 0;
                rec.b.filled -= used << stereoShift;
                rec.b.pos8 = playPos;
                rec.b.space += used << stereoShift;
                if (used == 0)
                    continue;
                if (static_cast<int32_t>(rec.b.size) < rec.b.space || rec.b.filled < 0)
                {
                    // Underrun: pause until the ring is full again.
                    if (!(rec.flags & 8u))
                    {
                        pauseVoice(hv, true);
                        hv->dirty |= 0x80000000u;
                        if (HwVoice *hv1 = rec.hv[1])
                        {
                            pauseVoice(hv1, true);
                            hv1->dirty |= 0x80000000u;
                        }
                    }
                    rec.b.space = static_cast<int32_t>(rec.b.size);
                    rec.b.filled = 0;
                }
            }
            for (Link *l = s.usedVoices.next; l;)
            {
                VoiceRec &rec = *ownerOf<VoiceRec>(l);
                l = l->next;
                if (rec.stateCode == 0u)
                    continue;
                updateVoice(ctx, rec);
                if (rec.stateCode == 1u)
                    continue;
                HwVoice *hv = rec.hv[0];
                if (!hv || hv->envx == 0)
                    endRecord(rec);
            }
        }

        // ------------------------------------------------- the flush (0x25C8)
        void flushCore(Ctx &ctx, CoreRec &core)
        {
            State &s = st();
            transfersDone(ctx, core);
            put32(0x20u + 4u * core.core, sd::blockTransStatus(ctx, core.core, 0u) & 0xFFFFFFu);
            if (core.koff)
            {
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1600u), core.koff);
                core.active &= ~core.koff;
                core.koff = 0;
            }
            for (Link *l = core.busyList.next; l; l = l->next)
            {
                HwVoice &hv = *ownerOf<HwVoice>(l);
                for (int side = 0; side < 2; ++side)
                {
                    if (hv.volCache[side] == hv.volTarget[side])
                        continue;
                    const int16_t current = static_cast<int16_t>(
                        sd::getParam(ctx, voxEntry(hv, side == 0 ? 0x600u : 0x700u)));
                    if (slideVolume(hv, side == 0 ? 0x000u : 0x100u, hv.volTarget[side], current, hv.volMode[side]))
                        hv.volCache[side] = hv.volTarget[side];
                    hv.dirty |= side == 0 ? 1u : 2u;
                }
                if (hv.dirty & 0x7FFFFFFFu)
                {
                    (void)sd::procBatchEx(ctx, hv.batch.data(), static_cast<uint32_t>(hv.batch.size()), hv.mask);
                    hv.batch.clear();
                    hv.dirty &= 0x80000000u;
                }
                if (hv.pausedPitch != 0u || (core.kon & hv.mask))
                    continue;
                if (static_cast<int32_t>(hv.dirty) < 0)
                {
                    hv.dirty &= 0x7FFFFFFFu;
                    continue;
                }
                const uint32_t st8 = statusOf(hv);
                hv.envx = static_cast<int16_t>(sd::getParam(ctx, voxEntry(hv, 0x500u)));
                put16(st8 + 4u, static_cast<uint16_t>(hv.envx));
                if ((core.active & hv.mask) && hv.size14 != 0u)
                {
                    const uint32_t nax = sd::getAddr(ctx, voxEntry(hv, 0x2240u));
                    hv.nax = nax;
                    if (nax < 0x5010u)
                    {
                        hv.envx = 0;
                        put16(st8 + 4u, 0u);
                    }
                    if (hv.ssa < nax)
                        put32(st8 + 8u, ((nax - hv.ssa) << 12) / hv.size14);
                    else
                        put32(st8 + 8u, hv.ssa);
                }
            }
            if (core.flags & 0x20000000u)
            {
                core.flags &= ~0x20000000u;
                sd::setParam(ctx, static_cast<uint16_t>(core.core | 0xB80u), static_cast<uint16_t>(core.attr.depthL));
                sd::setParam(ctx, static_cast<uint16_t>(core.core | 0xC80u), static_cast<uint16_t>(core.attr.depthR));
            }
            if (static_cast<int32_t>(core.flags) < 0)
            {
                core.flags &= 0x7FFFFFFFu;
                (void)sd::setEffectAttr(ctx, static_cast<int>(core.core), core.attr);
            }
            if (core.flags & 0x40000000u)
            {
                core.flags &= ~0x40000000u;
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1900u), core.flags);
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1B00u), core.flags);
            }
            if (core.kon)
            {
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1500u), core.kon);
                core.active |= core.kon;
                core.kon = 0;
            }
            (void)s;
        }

        // ------------------------------------------------- the tick (0x47F0)
        void tick(Ctx &ctx, uint32_t generation)
        {
            State &s = st();
            if (!s.running || generation != s.generation)
                return;
            finishDiscReads(ctx);
            ctx.scheduleNativeCall([generation](Ctx &next) { tick(next, generation); }, kTickCycles);
            if (s.busy != 0u)
                return;
            ++s.busy;
            streamService(ctx);
            updateVoices(ctx);
            for (CoreRec &core : s.cores)
            {
                if (core.lock == 0)
                    flushCore(ctx, core);
            }
            put32(0x0Cu, 0u); // the tick's duration in ms (its 1 ms timer only runs with Init flag 0x20)
            --s.busy;
            runTransfers(ctx); // ALASD's transfer thread runs after the tick
        }

        // ------------------------------------------------- Init and its parts
        void initCore(Ctx &ctx, CoreRec &core, uint32_t index, int16_t streamCount) // 0x1A28
        {
            State &s = st();
            core.magic = 0xFEEDFACEu;
            core.core = index;
            core.lock = 1;
            core.active = core.kon = core.koff = core.flags = 0;
            core.freeList = Link{};
            core.busyList = Link{};
            core.voicesAddress = heapAlloc(s.heaps[1], 0xC60u, 2u);
            for (uint32_t v = 0; v < 24u; ++v)
            {
                HwVoice &hv = core.voices[v];
                hv = HwVoice{};
                hv.link.owner = &hv;
                const uint16_t base = static_cast<uint16_t>(index | (v << 1));
                hv.core = &core;
                hv.coreIndex = static_cast<uint16_t>(index);
                hv.voice = static_cast<uint16_t>(v);
                hv.mask = 1u << v;
                hv.volCache[0] = static_cast<int16_t>(sd::getParam(ctx, base));
                hv.volCache[1] = static_cast<int16_t>(sd::getParam(ctx, static_cast<uint16_t>(base | 0x100u)));
                hv.pitch = sd::getParam(ctx, static_cast<uint16_t>(base | 0x200u));
                hv.adsr[0] = 0x1AFFu;
                hv.adsr[1] = 0x1FC7u;
                sd::setParam(ctx, static_cast<uint16_t>(base | 0x300u), 0x1AFFu);
                sd::setParam(ctx, static_cast<uint16_t>(base | 0x400u), hv.adsr[1]);
                hv.ssa = 0;
                hv.lsax = 0;
                hv.nax = 0;
                hv.dirty = 0;
                hv.envx = -1;
                hv.pausedPitch = 0;
                hv.volMode[0] = hv.volMode[1] = 0;
                hv.volTarget[0] = hv.volCache[0];
                hv.volTarget[1] = hv.volCache[1];
                push(&hv.link, &core.freeList);
            }
            const uint16_t c = static_cast<uint16_t>(index);
            sd::setParam(ctx, static_cast<uint16_t>(c | 0x980u), 0x3FFFu);
            sd::setParam(ctx, static_cast<uint16_t>(c | 0xA80u), 0x3FFFu);
            sd::setParam(ctx, static_cast<uint16_t>(c | 0xF80u), 0u);
            sd::setParam(ctx, static_cast<uint16_t>(c | 0x1080u), 0u);
            sd::setParam(ctx, static_cast<uint16_t>(c | 0xB80u), 0u);
            sd::setParam(ctx, static_cast<uint16_t>(c | 0xC80u), 0u);
            core.attr = sd::EffectAttr{};
            core.attr.core = index;
            if (index == 1u)
            {
                sd::setParam(ctx, 0xD81u, 0x7FFFu);
                sd::setParam(ctx, 0xE81u, 0x7FFFu);
                sd::setSwitch(ctx, 0x1901u, 0u);
                sd::setSwitch(ctx, 0x1B01u, 0u);
                sd::setParam(ctx, 0x801u, 0xFCFu);
                // 0x3AC4: the effect area, 128 KB at the top of sound RAM.
                const uint32_t area = heapAlloc(s.heaps[0], 0x20000u, 0u);
                sd::setAddr(ctx, 0x1D01u, area + 0x20000u - 1u);
                (void)sd::clearEffectWorkArea(ctx, 1, 1u, 8u);
                (void)sd::setEffectAttr(ctx, 1, core.attr);
                sd::setCoreAttr(ctx, 3u, 1u);
            }
            else
            {
                sd::setSwitch(ctx, static_cast<uint16_t>(c | 0x1900u), 0u);
                sd::setSwitch(ctx, static_cast<uint16_t>(c | 0x1B00u), 0u);
                sd::setParam(ctx, static_cast<uint16_t>(c | 0x800u), 0xFC0u);
                (void)sd::clearEffectWorkArea(ctx, 0, 0u, 8u);
                (void)sd::setEffectAttr(ctx, 0, core.attr);
                sd::setCoreAttr(ctx, static_cast<uint16_t>(c | 2u), 0u);
            }
            core.xferDone.items.clear();
            core.xferFree.items.clear();
            core.xferTodo.items.clear();
            core.xferDoneSignals = 0;
            if (index == 0u)
            {
                // The transfer thread's nodes: streamCount << 7 of them.
                const uint32_t n = static_cast<uint32_t>(static_cast<int32_t>(streamCount) << 7);
                if (n)
                {
                    (void)heapAlloc(s.heaps[1], n * 0x20u, 1u);
                    s.xferNodes.assign(n, Node{});
                    for (Node &node : s.xferNodes)
                        core.xferFree.pushBack(&node);
                }
                (void)sd::setTransIntrHandler(ctx, 0u, 0u, 0u);
            }
            else
            {
                (void)sd::setTransIntrHandler(ctx, 1u, 0u, 0u);
            }
        }

        void initRecords(int16_t &streamCount) // 0x3C3C
        {
            State &s = st();
            if (streamCount > 0x30)
                streamCount = 0x30;
            const uint32_t base = heapAlloc(s.heaps[1], 0x21C0u, 2u);
            s.freeVoices = Link{};
            s.usedVoices = Link{};
            s.freeStreams = Link{};
            s.usedStreams = Link{};
            int remaining = streamCount;
            for (uint32_t i = 0; i < kVoiceRecords; ++i)
            {
                VoiceRec &rec = s.recs[i];
                rec = VoiceRec{};
                rec.link.owner = &rec;
                rec.index = i;
                rec.address = base + i * kRecSize;
                if (remaining != 0)
                {
                    --remaining;
                    rec.type = kTypeStream;
                    push(&rec.link, &s.freeStreams);
                    rec.a.size = 0x8000u;
                    rec.a.base = heapAlloc(s.heaps[1], 0x8000u, 2u);
                    rec.a.cursor = rec.a.base;
                    rec.b.size = 0x4000u;
                    rec.b.base = heapAlloc(s.heaps[0], 0x4000u, 1u);
                    rec.b.cursor = rec.b.base;
                }
                else
                {
                    rec.type = kTypeVoice;
                    push(&rec.link, &s.freeVoices);
                }
            }
        }

        void initStreams(int16_t &streamCount) // 0xFA0
        {
            State &s = st();
            if (streamCount > 0x30)
                streamCount = 0x30;
            s.discPending.items.clear();
            s.discFree.items.clear();
            s.discSignals = 0;
            const uint32_t n = static_cast<uint32_t>(streamCount) * 4u;
            if (n)
            {
                (void)heapAlloc(s.heaps[1], n * 0x20u, 1u);
                s.discNodes.assign(n, Node{});
                for (Node &node : s.discNodes)
                    s.discFree.pushBack(&node);
            }
        }

        // ------------------------------------------------- the RPC functions
        uint32_t word(const std::vector<uint8_t> &b, size_t at)
        {
            if (at + 4 > b.size())
                return 0u;
            return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (static_cast<uint32_t>(b[at + 3]) << 24);
        }
        uint16_t half(const std::vector<uint8_t> &b, size_t at)
        {
            if (at + 2 > b.size())
                return 0u;
            return static_cast<uint16_t>(b[at] | (b[at + 1] << 8));
        }

        VoiceRec *recordAt(uint32_t address)
        {
            State &s = st();
            for (VoiceRec &rec : s.recs)
                if (rec.address == address && address != 0u)
                    return &rec;
            return nullptr;
        }

        void rpcInit(Ctx &ctx, const std::vector<uint8_t> &a) // 0x0
        {
            State &s = st();
            if (s.running)
                return;
            const int16_t flags = static_cast<int16_t>(half(a, 0));
            int16_t streamCount = static_cast<int16_t>(half(a, 2));
            uint32_t size = (word(a, 4) + 0xFFu) & ~0xFFu;
            uint32_t freeMax = ctx.maxFreeMemory();
            if (static_cast<int32_t>(0x600000) < static_cast<int32_t>(freeMax))
                freeMax -= 0x600000u;
            const uint32_t usable = freeMax & ~0x3Fu;
            if (static_cast<int32_t>(usable) < static_cast<int32_t>(size))
                size = usable - 0x8000u;
            if (static_cast<int32_t>(size) <= 0)
                return;
            const uint32_t block = ctx.allocateMemory(size);
            if (block == 0u)
            {
                std::fprintf(stderr, "[alasd] IOP: AllocSysMemory FAILED\n");
                return;
            }
            s.heap1Block = block;
            heapInit(s.heaps[1], 1u, block, block + size);
            heapInit(s.heaps[0], 0u, 0x5010u, 0x200000u);
            s.reply.fill(0);
            (void)heapAlloc(s.heaps[1], 0x140u, 2u); // the state block
            s.running = true;
            ++s.generation;
            heapReport(s.heaps[0]);
            heapReport(s.heaps[1]);
            s.initWord = word(a, 8);
            put32(0x00u, kVersion);
            if (flags == 0)
            {
                (void)sd::init(ctx, 0u);
                sd::setCoreAttr(ctx, 0xAu, 0x800u);
            }
            for (uint32_t c = 0; c < 2u; ++c)
                initCore(ctx, s.cores[c], c, streamCount);
            initRecords(streamCount);
            initStreams(streamCount);
            // 0x49A0: the 10 ms tick (busy = 1 until the end of this call).
            s.busy = 1;
            const uint32_t generation = s.generation;
            ctx.scheduleNativeCall([generation](Ctx &next) { tick(next, generation); }, kTickCycles);
            if (g_trace)
                std::fprintf(stderr, "[alasd] Init: flags %d, %d streams, IOP heap 0x%X bytes at 0x%X\n", flags,
                             streamCount, size, block);
        }

        void rpcQuit(Ctx &ctx) // 0x20C
        {
            State &s = st();
            if (!s.running)
                return;
            ++s.generation; // the tick stops
            for (CoreRec &core : s.cores)
            {
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1600u), 0xFFFFFFu);
                (void)sd::setTransIntrHandler(ctx, core.core, 0u, 0u);
                core.attr.depthL = core.attr.depthR = 0;
                (void)sd::setEffectAttr(ctx, static_cast<int>(core.core), core.attr);
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1900u), 0u);
                sd::setSwitch(ctx, static_cast<uint16_t>(core.core | 0x1B00u), 0u);
                sd::setCoreAttr(ctx, static_cast<uint16_t>(core.core | 2u), 0u);
                sd::setParam(ctx, static_cast<uint16_t>(core.core | 0x980u), 0u);
                sd::setParam(ctx, static_cast<uint16_t>(core.core | 0xA80u), 0u);
            }
            s.running = false;
            (void)ctx.freeMemory(s.heap1Block);
            s.heap1Block = 0;
        }

        Heap &heapArg(const std::vector<uint8_t> &a)
        {
            return st().heaps[word(a, 0) & 1u];
        }

        bool handleFunction(Ctx &ctx, uint32_t function, const std::vector<uint8_t> &a)
        {
            State &s = st();
            // SetVoice, SetReverb and the two volumes change the driver's
            // records and the SPU2's registers only. The others may look at
            // IOP RAM, or give a ring's memory away.
            if (function != 11u && function != 12u && function != 14u && function != 16u)
                finishDiscReads(ctx);
            switch (function)
            {
            case 0u: rpcInit(ctx, a); break;
            case 1u: rpcQuit(ctx); break;
            case 2u: put32(0x34u, heapAlloc(heapArg(a), word(a, 4), word(a, 8))); break; // MemAlloc
            case 3u: // MemGetState
            {
                const Heap &h = heapArg(a);
                put32(0x34u, h.curLo);
                put32(0x38u, h.curHi);
                break;
            }
            case 4u: heapArg(a).direction = word(a, 4); break; // MemSetDirection
            case 5u: put32(0x34u, heapArg(a).direction); break; // MemGetDirection
            case 6u: // MemRestore(heap, direction, lo, hi)
            {
                const uint32_t saved[2] = {word(a, 8), word(a, 12)};
                heapRestore(heapArg(a), saved, word(a, 4));
                break;
            }
            case 7u: // VoiceAlloc(0)
            {
                VoiceRec *rec = nullptr;
                if (word(a, 0) == 0u && s.freeVoices.next)
                {
                    rec = ownerOf<VoiceRec>(s.freeVoices.next);
                    unlink(&rec->link);
                    push(&rec->link, &s.usedVoices);
                }
                put32(0x34u, rec ? rec->address : 0u);
                break;
            }
            case 8u: // VoiceFree(handle)
                if (VoiceRec *rec = recordAt(word(a, 0)))
                {
                    unlink(&rec->link);
                    push(&rec->link, &s.freeVoices);
                }
                break;
            case 9u: // StreamAlloc(kind)
            {
                VoiceRec *rec = nullptr;
                const uint32_t kind = word(a, 0);
                if (kind == 0u)
                {
                    if (s.freeStreams.next)
                    {
                        rec = ownerOf<VoiceRec>(s.freeStreams.next);
                        unlink(&rec->link);
                        push(&rec->link, &s.usedStreams);
                    }
                }
                else if (kind == 1u && s.freeVoices.next)
                {
                    rec = ownerOf<VoiceRec>(s.freeVoices.next);
                    unlink(&rec->link);
                    // 0x3D90: its own IOP ring and SPU2 ring.
                    rec->a.size = 0x8000u;
                    rec->ownBuffer = ctx.allocateMemory(0x8000u);
                    rec->a.base = rec->ownBuffer;
                    rec->a.cursor = rec->a.base;
                    bool ok = rec->ownBuffer != 0u;
                    if (ok)
                    {
                        rec->heapDir = 0u;
                        rec->heapSaved[0] = s.heaps[0].curLo;
                        rec->heapSaved[1] = s.heaps[0].curHi;
                        rec->b.size = 0x4000u;
                        rec->b.base = heapAlloc(s.heaps[0], 0x4000u, 0u);
                        rec->b.cursor = rec->b.base;
                        if (rec->b.base == 0u)
                        {
                            (void)ctx.freeMemory(rec->ownBuffer);
                            rec->ownBuffer = 0u;
                            rec->a.base = 0u;
                            ok = false;
                        }
                        else
                        {
                            rec->type = kTypeOwnBuffers;
                        }
                    }
                    if (ok)
                    {
                        push(&rec->link, &s.usedStreams);
                    }
                    else
                    {
                        push(&rec->link, &s.freeVoices);
                        rec = nullptr;
                    }
                }
                put32(0x34u, rec ? rec->address : 0u);
                break;
            }
            case 10u: // StreamFree(handle)
                if (VoiceRec *rec = recordAt(word(a, 0)))
                {
                    if (rec->type == kTypeOwnBuffers)
                    {
                        rec->type = kTypeVoice;
                        if (rec->ownBuffer)
                            (void)ctx.freeMemory(rec->ownBuffer);
                        rec->ownBuffer = 0u;
                        rec->a.base = 0u;
                        rec->b.base = 0u;
                        heapRestore(s.heaps[0], rec->heapSaved, rec->heapDir);
                        unlink(&rec->link);
                        push(&rec->link, &s.freeVoices);
                    }
                    else
                    {
                        unlink(&rec->link);
                        push(&rec->link, &s.freeStreams);
                    }
                }
                break;
            case 11u: // SetVoice
            {
                VoiceRec *rec = recordAt(word(a, 0));
                if (!rec)
                    break;
                const uint16_t mask = half(a, 4);
                if (mask & 8u)
                {
                    if (word(a, 0x18) == 0u || word(a, 0x1C) == 0xFFFFFFFFu)
                        break;
                    rec->sampleAddr = word(a, 0x14);
                    rec->sampleSize = word(a, 0x18);
                    rec->a1c = word(a, 0x1C);
                    rec->preloadSrc = word(a, 0x20);
                    rec->preloadLen = word(a, 0x24);
                    rec->stateCode = 1;
                    put32(0x27Cu + 4u * rec->index, rec->address);
                }
                if (rec->stateCode != 0u)
                {
                    rec->voiceFlags = half(a, 6);
                    rec->pending |= mask;
                    // A stream starts at the next tick, which asks for its
                    // first data (after what comes from IOP RAM, flag 0x20).
                    if ((mask & 8u) && (rec->voiceFlags & 2u))
                        prefetchAhead(ctx, *rec, rec->sampleAddr + ((rec->voiceFlags & 0x20u) ? rec->preloadLen : 0u));
                }
                if (mask & 2u)
                    rec->pitch = half(a, 8);
                if (mask & 4u)
                {
                    // Quirk kept: the original stores both envelope words at
                    // +0x9A, so ADSR1 gets the second one and ADSR2 is never set.
                    rec->adsr[0] = half(a, 0x0E);
                    rec->adsr[0] = half(a, 0x10);
                }
                if (mask & 1u)
                {
                    rec->vol[0] = half(a, 0x0A);
                    rec->vol[1] = half(a, 0x0C);
                }
                if (mask & 0x80u)
                    rec->effectSend = static_cast<int16_t>(half(a, 0x12));
                break;
            }
            case 12u: // SetReverb(core, mode, depthL, depthR, delay, feedback)
            {
                const uint32_t c = word(a, 0) ? 1u : 0u;
                CoreRec &core = s.cores[c];
                if (core.attr.mode != word(a, 4))
                {
                    core.attr.mode = word(a, 4);
                    core.attr.depthL = static_cast<int16_t>(half(a, 8));
                    core.attr.depthR = static_cast<int16_t>(half(a, 0xA));
                    core.attr.delay = word(a, 0xC);
                    core.attr.feedback = word(a, 0x10);
                    core.flags |= 0xA0000000u;
                }
                else if ((static_cast<uint16_t>(core.attr.depthL) |
                          (static_cast<uint32_t>(static_cast<uint16_t>(core.attr.depthR)) << 16)) != word(a, 8))
                {
                    core.attr.depthL = static_cast<int16_t>(half(a, 8));
                    core.attr.depthR = static_cast<int16_t>(half(a, 0xA));
                    core.flags |= 0x20000000u;
                }
                break;
            }
            case 13u: // Transfer(iop, spu, size): IOP RAM -> SPU2 RAM
            {
                (void)sd::voiceTransStatus(ctx, 1u, 1u);
                const int32_t r = sd::voiceTrans(ctx, 1u, 0u, word(a, 0), word(a, 4), word(a, 8));
                if (r >= 0)
                    (void)sd::voiceTransStatus(ctx, 1u, 1u);
                break;
            }
            case 14u: // MasterVol(v)
                if (s.running)
                {
                    const uint16_t v = half(a, 0);
                    sd::setParam(ctx, 0x980u, v);
                    sd::setParam(ctx, 0xA80u, v);
                    sd::setParam(ctx, 0x981u, v);
                    sd::setParam(ctx, 0xA81u, v);
                }
                break;
            case 15u: // BlockTrans(core, mode, iop, size, start)
                if (s.running)
                {
                    const int32_t r = sd::blockTrans(ctx, static_cast<uint32_t>(static_cast<int16_t>(half(a, 0))),
                                                     half(a, 4), word(a, 8), word(a, 0xC));
                    if (r >= 0)
                        put32(0x34u, static_cast<uint32_t>(r));
                }
                break;
            case 16u: // BlockVol(v)
                if (s.running)
                {
                    const uint16_t v = half(a, 0);
                    sd::setParam(ctx, 0xF81u, v);
                    sd::setParam(ctx, 0x1081u, v);
                }
                break;
            default:
                return false;
            }
            return true;
        }

        // 0x4900: during an RPC the cores' flush and the tick wait.
        void rpcLock(bool on)
        {
            State &s = st();
            if (!s.running)
                return;
            if (on)
            {
                ++s.busy;
                for (CoreRec &core : s.cores)
                    ++core.lock;
            }
            else
            {
                for (CoreRec &core : s.cores)
                    if (core.lock)
                        --core.lock;
                --s.busy;
            }
        }

        bool serve(Ctx &ctx, uint32_t function, const std::vector<uint8_t> &send, std::vector<uint8_t> &reply)
        {
            State &s = st();
            rpcLock(true);
            if (function < 17u)
            {
                if (g_trace)
                    std::fprintf(stderr, "[alasd] RPC %u (%zu bytes)\n", function, send.size());
                handleFunction(ctx, function, send);
            }
            else
            {
                // 0x11: a batch of (u16 command, u16 length in halfwords, payload).
                size_t at = 0;
                for (;;)
                {
                    const uint16_t command = half(send, at);
                    const uint16_t length = half(send, at + 2);
                    at += 4;
                    if (command >= 17u || at > send.size())
                    {
                        // The end marker: the next two halfwords form a word.
                        const uint32_t marker = static_cast<uint32_t>(half(send, at)) |
                                                (static_cast<uint32_t>(half(send, at + 2)) << 16);
                        if (marker)
                            put32(0x08u, marker);
                        break;
                    }
                    // The function gets a pointer into the buffer, as in the
                    // original: it may read past its own length.
                    const std::vector<uint8_t> payload(send.begin() + static_cast<std::ptrdiff_t>(at), send.end());
                    handleFunction(ctx, command, payload);
                    at += 2u * length;
                }
            }
            rpcLock(false);
            reply.assign(s.reply.begin(), s.reply.end());
            return true;
        }

        void apply(PS2Runtime &)
        {
            if (const char *v = std::getenv("BEN10_NATIVE_ALASD"); v && v[0] == '0')
            {
                std::fprintf(stderr, "[alasd] native ALASD off (BEN10_NATIVE_ALASD=0): ALASD.IRX runs interpreted\n");
                return;
            }
            // The native driver needs the native libsd (the order in which
            // the two overrides apply is not fixed, so read the switch).
            if (const char *v = std::getenv("BEN10_NATIVE_LIBSD"); v && v[0] == '0')
            {
                std::fprintf(stderr, "[alasd] native libsd is off, so is the native ALASD\n");
                return;
            }
            g_trace = std::getenv("BEN10_TRACE_ALASD_NATIVE") != nullptr;
            ps2x::iop::registerNativeRpcServer(kSid, &serve);
            // The game still loads ALASD.IRX by name (sceSifLoadModule of
            // cdrom0:\MODULES\ALASD.IRX;1); this gives it a module ID
            // without loading or starting the IRX (patch 0092): nothing of
            // the original runs and its IOP memory stays free. No other
            // module imports from ALASD (it has no export library;
            // findings/26 s.9).
            ps2x::iop::registerNativeModule("ALASD.IRX");
            std::fprintf(stderr, "[alasd] native ALASD serves SID 0x%08X; ALASD.IRX is not loaded\n", kSid);
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Native ALASD sound driver", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::alasd_native::apply);
