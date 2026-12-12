// bink_snd_native.cpp: the Bink movie player's IOP sound module as the
// port's own code (findings/48; debt T1 in docs/KNOWN_ISSUES.md).
//
// What the original is
//   The game's movie player (CBinkPlayer, findings/25 s.3) carries its own
//   IOP module inside the game's ELF (EE 0x00249580, 0x1C08 bytes; .iopmod
//   name "RAD_IOP_SIDE", version 1.1). For every movie the EE copies it to
//   an IOP heap block and loads it with sceSifLoadModuleBuffer(args "1",
//   "0"), and unloads it after the movie (findings/25 s.8). It was the last
//   IOP module still run by the IOP interpreter.
//
//   The module talks to the EE with SIF commands (not RPC), on the command
//   number given as its first argument (1 in the game). The EE sends
//   (opcode at packet +0x0C, fields from +0x10):
//     0  read 4 KB: {file handle, EE destination, IOP buffer, 4 KB block}
//     1  open: {IOP address of the file name}
//     2  close: {file handle}
//     3  alarm period in milliseconds (at most 6000)
//     4  PCM out on/off for a core: {core, on, IOP buffer of 0x1000 bytes}
//     5  volumes: {core, MVOL L, MVOL R, BVOL L, BVOL R} (-1 = unchanged;
//        MVOL now, BVOL at the next transfer interrupt)
//   and the module sends the EE:
//     3  ready (once, after start)
//     4  the alarm's tick
//     5  {core, IOP address of the half to refill} from the core's block
//        transfer interrupt
//     1  the open reply {found, LSN | 0x80000000, error, size}
//     0  the read reply {bytes, -, EE destination}, the 4 KB as extra data
//     2  the close reply
//
// What this file does
//   The same module in C++, from a reading of the IRX (findings/48 lists
//   each routine by its .text offset). Patch 0108 lets the program serve a
//   module image by its .iopmod name (registerNativeModuleImage): the EE's
//   load gives it a module ID and calls start() here; nothing of the IRX
//   is copied to IOP RAM or run. Its SIF command handler is native
//   (setNativeSifCommandHandler) and so is its reply path
//   (NativeImportCall::sendSifCommand). The SPU2 is driven through the
//   port's native libsd (src/iop/libsd_api.h), with a native transfer
//   interrupt handler. Disc reads go straight to the IOP's disc view
//   (readDisc, findDiscFile).
//
//   The module's thread (woken by a semaphore from the command handler) is
//   a native callback scheduled on the IOP clock when a command sets one of
//   its three flags; it handles open, close and read in that order, as the
//   thread loop at .text+0xA3C. The alarm is a timed native callback.
//
//   Quirks kept: the read reply's byte count is 0x1000 only when the
//   reply's second word is 0 (an open writes a handle there; the game never
//   sends open, so it stays 0, and the EE takes a count of 0 as a failed
//   read); the reply block is one buffer shared by the ready, open and read
//   replies, as in the original.
//
//   One difference: the interpreted module was never told to stop (the
//   IOP emulator ends its threads but does not call its stop entry), so its
//   block transfers and alarm went on with handlers in freed IOP memory
//   until the next movie's module happened to load at the same place. The
//   native stop does what the module's own stop entry (.text+0xBD4) does:
//   both cores' transfers stopped, the alarm cancelled, the command
//   handler removed.
//
//   Not rewritten: files opened through ioman (names not on cdrom0:); the
//   game opens its movies on the disc. Such an open is answered "not found"
//   and logged.
//
// Switches
//   BEN10_NATIVE_BINK_SND=0 keeps the interpreted module (default: native
//   whenever the native libsd is on).
//   BEN10_TRACE_BINK_SND=1 logs the commands and replies.

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2x/iop/iop_native_imports.h"

#include "iop/libsd_api.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace ben10::bink_snd_native
{
    namespace
    {
        using Ctx = ps2x::iop::NativeImportCall;
        namespace sd = ben10::libsd;

        constexpr const char *kIopmodName = "RAD_IOP_SIDE"; // .iopmod name of the embedded IRX
        constexpr uint32_t kReadBytes = 0x1000u;             // one read: two 2048-byte sectors
        constexpr uint32_t kPcmBufferBytes = 0x1000u;        // the PCM double buffer (two 0x800 halves)
        constexpr uint32_t kHalfBytes = 0x800u;
        constexpr uint32_t kMaxAlarmUsec = 6000000u;         // opcode 3's cap (0x5B8D80)
        constexpr uint32_t kBvolDefault = 0x3FFFu;           // start(): the pending BVOLs
        constexpr uint32_t kTransStatusHalf = 0x01000000u;   // sceSdBlockTransStatus bit 24: half 1 playing
        // libsd entries the module writes (entry = core | register << 8 ...;
        // libsd_native.cpp's header): BVOL L/R and MVOL L/R.
        constexpr uint16_t kBvolL = 0x0F80u;
        constexpr uint16_t kBvolR = 0x1080u;
        constexpr uint16_t kMvolL = 0x0980u;
        constexpr uint16_t kMvolR = 0x0A80u;

        // The module's .bss, by the original's offsets.
        struct State
        {
            bool running = false;
            uint32_t generation = 0;     // bumped at start and stop: stale callbacks end
            uint32_t commandId = 0;      // 0xFC8: the SIF command number (argv[1])
            bool coldInit = false;       // 0xF50: argv[2] == "1" -> sceSdInit(0)
            uint32_t alarmPeriod = 0;    // 0x1090: the alarm's period, IOP clock cycles
            uint32_t alarmGeneration = 0;
            bool readPending = false;    // 0xF34
            bool openPending = false;    // 0xF38
            bool closePending = false;   // 0xF3C
            bool threadScheduled = false;
            uint32_t readHandle = 0;     // 0x1094
            uint32_t closeHandle = 0;    // 0x1098
            uint32_t readBlock = 0;      // 0x109C
            uint32_t readEeAddress = 0;  // 0x10A0
            uint32_t ioAddress = 0;      // 0x10A4: the read's IOP buffer, or the name to open
            std::array<uint8_t, 0x20> reply{}; // 0x10A8: shared by the ready, open and read replies
            uint32_t cdError = 0;        // 0x10BC
            std::array<uint32_t, 2> pcmBuffer{};     // 0xF48: per core, 0 = off
            std::array<bool, 2> bvolPending{};       // 0xF40
            std::array<uint32_t, 2> bvolLeft{};      // 0x10F8
            std::array<uint32_t, 2> bvolRight{};     // 0x1100
        };

        State &state()
        {
            static State s;
            return s;
        }

        bool g_trace = false;

        uint32_t get32(const uint8_t *p)
        {
            uint32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }

        void put32(uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4); }

        // Sends one packet of `size` bytes (16 or more) whose words from +0x0C
        // are `words`; the header is filled by sendSifCommand.
        void sendPacket(Ctx &ctx, uint32_t size, std::initializer_list<uint32_t> words, const void *extra = nullptr,
                        uint32_t extraSize = 0u, uint32_t extraDestination = 0u)
        {
            std::vector<uint8_t> packet(size, 0u);
            uint32_t at = 0x0Cu;
            for (uint32_t w : words)
            {
                if (at + 4u > size)
                    break;
                put32(packet.data() + at, w);
                at += 4u;
            }
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] -> EE opcode %u (%u bytes, extra %u)\n", get32(packet.data() + 0x0Cu),
                             size, extraSize);
            (void)ctx.sendSifCommand(state().commandId, packet.data(), packet.size(), extra, extraSize,
                                     extraDestination);
        }

        // The shared reply block (0x10A8) with its opcode, sent with `size` bytes.
        void sendReply(Ctx &ctx, uint32_t opcode, uint32_t size, const void *extra = nullptr, uint32_t extraSize = 0u,
                       uint32_t extraDestination = 0u)
        {
            State &s = state();
            put32(s.reply.data() + 0x0Cu, opcode);
            std::vector<uint8_t> packet(s.reply.begin(), s.reply.begin() + size);
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] -> EE reply opcode %u {0x%X, 0x%X, 0x%X, 0x%X}\n", opcode,
                             get32(s.reply.data() + 0x10u), get32(s.reply.data() + 0x14u),
                             get32(s.reply.data() + 0x18u), get32(s.reply.data() + 0x1Cu));
            (void)ctx.sendSifCommand(s.commandId, packet.data(), packet.size(), extra, extraSize, extraDestination);
        }

        // thbase USec2SysClock: the IOP's 36.864 MHz clock; the module keeps
        // the low word.
        uint32_t usecToSysClock(uint32_t usec)
        {
            return static_cast<uint32_t>(static_cast<uint64_t>(usec) * 36864u / 1000u);
        }

        // .text+0x174: the alarm sends opcode 4 and runs again after the
        // period then current.
        void alarmFired(Ctx &ctx, uint32_t generation, uint32_t alarmGeneration)
        {
            State &s = state();
            if (!s.running || generation != s.generation || alarmGeneration != s.alarmGeneration)
                return;
            sendPacket(ctx, 0x10u, {4u});
            ctx.scheduleNativeCall([generation, alarmGeneration](Ctx &next)
                                   { alarmFired(next, generation, alarmGeneration); },
                                   std::max<uint32_t>(s.alarmPeriod, 1u));
        }

        // iCancelAlarm + iSetAlarm(period, .text+0x174).
        void setAlarm(Ctx &ctx, uint32_t period)
        {
            State &s = state();
            s.alarmPeriod = period;
            const uint32_t generation = s.generation;
            const uint32_t alarmGeneration = ++s.alarmGeneration;
            ctx.scheduleNativeCall([generation, alarmGeneration](Ctx &next)
                                   { alarmFired(next, generation, alarmGeneration); },
                                   std::max<uint32_t>(period, 1u));
        }

        // .text+0x6C: a core's block transfer reached a half boundary: ask
        // the EE to refill the half not playing, then apply pending BVOLs.
        void transferInterrupt(Ctx &ctx, int core, uint32_t generation)
        {
            State &s = state();
            if (!s.running || generation != s.generation)
                return;
            const uint32_t buffer = s.pcmBuffer[core];
            if (buffer != 0u)
            {
                uint32_t half = buffer;
                if ((sd::blockTransStatus(ctx, static_cast<uint32_t>(core), 0u) & kTransStatusHalf) == 0u)
                    half += kHalfBytes; // half 0 plays: refill half 1
                sendPacket(ctx, 0x18u, {5u, static_cast<uint32_t>(core), half});
            }
            if (s.bvolPending[core])
            {
                s.bvolPending[core] = false;
                sd::setParam(ctx, static_cast<uint16_t>(kBvolL | core), static_cast<uint16_t>(s.bvolLeft[core]));
                sd::setParam(ctx, static_cast<uint16_t>(kBvolR | core), static_cast<uint16_t>(s.bvolRight[core]));
            }
        }

        // .text+0x55C: open the file named at the IOP address the EE gave.
        void openFile(Ctx &ctx)
        {
            State &s = state();
            std::string name;
            for (uint32_t i = 0; i < 256u; ++i)
            {
                uint8_t c = 0;
                if (!ctx.readMemory(s.ioAddress + i, &c, 1u) || c == 0u)
                    break;
                name.push_back(static_cast<char>(c));
            }
            // The original's test: "\..." or "?/..." go to the disc as they
            // are, "cdrom0:..." without its prefix; anything else to ioman.
            std::string discPath;
            bool disc = false;
            if (!name.empty() && (name[0] == '\\' || (name.size() > 1u && name[1] == '/')))
            {
                disc = true;
                discPath = name;
            }
            else if (name.rfind("cdrom0:", 0) == 0)
            {
                disc = true;
                discPath = name.substr(7);
            }

            uint8_t *r = s.reply.data();
            if (disc)
            {
                uint32_t lsn = 0u, size = 0u;
                const bool found = ctx.findDiscFile(discPath, lsn, size);
                put32(r + 0x10u, found ? 1u : 0u);   // sceCdSearchFile's result
                put32(r + 0x14u, lsn + 0x80000000u); // the handle: LSN with bit 31
                put32(r + 0x18u, 0u);                // sceCdGetError: none
                put32(r + 0x1Cu, size);
                if (!found)
                    std::fprintf(stderr, "[bink-snd] movie file '%s' not found on the disc\n", name.c_str());
            }
            else
            {
                // ioman open (not rewritten): answered as a failed open.
                std::fprintf(stderr, "[bink-snd] open of '%s' through ioman is not supported; answered as not found\n",
                             name.c_str());
                const uint32_t error = static_cast<uint32_t>(-1);
                put32(r + 0x10u, 0u);
                put32(r + 0x14u, error);
                put32(r + 0x18u, error);
                put32(r + 0x1Cu, 0u);
            }
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] open '%s'\n", name.c_str());
            sendReply(ctx, 1u, 0x20u);
        }

        // .text+0x728: close (a disc handle needs nothing) and acknowledge.
        void closeFile(Ctx &ctx)
        {
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] close 0x%X\n", state().closeHandle);
            sendPacket(ctx, 0x10u, {2u});
        }

        // .text+0x7AC: read 4 KB (two sectors) into the IOP buffer and send
        // them to the EE as the reply's extra data.
        void readBlock(Ctx &ctx)
        {
            State &s = state();
            uint8_t *r = s.reply.data();
            std::vector<uint8_t> data(kReadBytes, 0u);
            // A disc handle is LSN | 0x80000000: signed, below 0x81000000.
            if (static_cast<int32_t>(s.readHandle) < static_cast<int32_t>(0x81000000u))
            {
                // sceCdRead(block << 1, 2 sectors, buffer); the block number
                // the EE sends counts 4 KB from the start of the disc.
                const uint32_t lsn = s.readBlock << 1;
                if (ctx.readDisc(lsn, 2u, data.data()))
                {
                    s.cdError = 0u;
                    (void)ctx.writeMemory(s.ioAddress, data.data(), data.size());
                }
                else
                {
                    // The original retries 800 times, 500 us apart, then
                    // gives up with error 0xFFFF and sends what is there.
                    s.cdError = 0xFFFFu;
                    std::fprintf(stderr, "[bink-snd] disc read of sectors %u-%u failed\n", lsn, lsn + 1u);
                    (void)ctx.readMemory(s.ioAddress, data.data(), data.size());
                }
                // The original's count: 0x1000 only if the reply's second
                // word is 0 (no open has written a handle there).
                put32(r + 0x10u, get32(r + 0x14u) == 0u ? 0x1000u : 0u);
            }
            else
            {
                // An ioman handle (not rewritten): a failed lseek.
                put32(r + 0x10u, 0u);
                put32(r + 0x14u, static_cast<uint32_t>(-1));
            }
            put32(r + 0x18u, s.readEeAddress);
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] read block 0x%X -> EE 0x%08X\n", s.readBlock, s.readEeAddress);
            sendReply(ctx, 0u, 0x20u, data.data(), kReadBytes, s.readEeAddress);
        }

        // The module's thread, one pass after a wake (.text+0xA3C).
        void threadPass(Ctx &ctx, uint32_t generation)
        {
            State &s = state();
            if (!s.running || generation != s.generation)
                return;
            s.threadScheduled = false;
            if (s.openPending)
            {
                s.openPending = false;
                openFile(ctx);
            }
            if (s.closePending)
            {
                s.closePending = false;
                closeFile(ctx);
            }
            if (s.readPending)
            {
                s.readPending = false;
                readBlock(ctx);
            }
        }

        // iSignalSema: the thread runs once the handler is done.
        void wakeThread(Ctx &ctx)
        {
            State &s = state();
            if (s.threadScheduled)
                return;
            s.threadScheduled = true;
            const uint32_t generation = s.generation;
            ctx.scheduleNativeCall([generation](Ctx &next) { threadPass(next, generation); }, 0u);
        }

        // .text+0x1C0: the SIF command handler.
        void onCommand(Ctx &ctx, const std::vector<uint8_t> &packet, uint32_t generation)
        {
            State &s = state();
            if (!s.running || generation != s.generation || packet.size() < 0x10u)
                return;
            auto field = [&](uint32_t at) -> uint32_t { return at + 4u <= packet.size() ? get32(packet.data() + at) : 0u; };
            const uint32_t opcode = field(0x0Cu);
            const uint32_t core = field(0x10u) & 1u;
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] <- EE opcode %u {0x%X, 0x%X, 0x%X, 0x%X}\n", opcode, field(0x10u),
                             field(0x14u), field(0x18u), field(0x1Cu));
            switch (opcode)
            {
            case 0u: // read
                s.readHandle = field(0x10u);
                s.readEeAddress = field(0x14u);
                s.ioAddress = field(0x18u);
                s.readBlock = field(0x1Cu);
                s.readPending = true;
                wakeThread(ctx);
                break;
            case 1u: // open
                s.ioAddress = field(0x10u);
                s.openPending = true;
                wakeThread(ctx);
                break;
            case 2u: // close
                s.closeHandle = field(0x10u);
                s.closePending = true;
                wakeThread(ctx);
                break;
            case 3u: // alarm period, ms
            {
                const uint32_t ms = field(0x10u);
                const uint32_t usec = ms < 6001u ? ms * 1000u : kMaxAlarmUsec;
                setAlarm(ctx, usecToSysClock(usec));
                break;
            }
            case 4u: // PCM out on/off
                if (field(0x14u) != 0u)
                {
                    const uint32_t generationNow = s.generation;
                    sd::setNativeTransIntrHandler(ctx, core, [generationNow](Ctx &next, int c)
                                                  { transferInterrupt(next, c, generationNow); });
                    const uint32_t buffer = field(0x18u);
                    s.pcmBuffer[core] = buffer;
                    const std::vector<uint8_t> zero(kPcmBufferBytes, 0u); // _wmemset(buffer, 0, 0x1000)
                    (void)ctx.writeMemory(buffer, zero.data(), zero.size());
                    sd::blockTrans(ctx, core, 0x10u, buffer, kPcmBufferBytes); // loop mode, write
                    s.bvolPending[core] = true;
                }
                else
                {
                    s.pcmBuffer[core] = 0u;
                    sd::setParam(ctx, static_cast<uint16_t>(kBvolL | core), 0u);
                    sd::setParam(ctx, static_cast<uint16_t>(kBvolR | core), 0u);
                    sd::blockTrans(ctx, core, 2u, 0u, 0u); // stop
                    sd::setParam(ctx, static_cast<uint16_t>(kBvolL | core), 0u);
                    sd::setParam(ctx, static_cast<uint16_t>(kBvolR | core), 0u);
                }
                break;
            case 5u: // volumes
            {
                const uint32_t unchanged = 0xFFFFFFFFu;
                if (field(0x14u) != unchanged)
                    sd::setParam(ctx, static_cast<uint16_t>(kMvolL | core), static_cast<uint16_t>(field(0x14u)));
                if (field(0x18u) != unchanged)
                    sd::setParam(ctx, static_cast<uint16_t>(kMvolR | core), static_cast<uint16_t>(field(0x18u)));
                if (field(0x1Cu) != unchanged)
                {
                    s.bvolLeft[core] = field(0x1Cu);
                    s.bvolPending[core] = true;
                }
                if (field(0x20u) != unchanged)
                {
                    s.bvolRight[core] = field(0x20u);
                    s.bvolPending[core] = true;
                }
                break;
            }
            default: // not a command of this module: ignored, as the original
                break;
            }
        }

        // The module's own simple atoi (.text+0x0): an optional '-', digits.
        int32_t parseInt(const std::string &text)
        {
            size_t at = 0u;
            const bool negative = !text.empty() && text[0] == '-';
            if (negative)
                at = 1u;
            int32_t value = 0;
            for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at)
                value = value * 10 + (text[at] - '0');
            return negative ? -value : value;
        }

        // .text+0xAA4 start(argc, argv), then the thread's start (.text+0x954).
        int32_t start(Ctx &ctx, const std::vector<std::string> &argv)
        {
            if (argv.size() != 3u)
                return 1; // NO_RESIDENT_END
            State &s = state();
            const uint32_t generation = s.generation + 1u;
            s = State{};
            s.generation = generation;
            s.running = true;
            s.commandId = static_cast<uint32_t>(parseInt(argv[1]));
            if (s.commandId == 0xFFFFFFFFu)
                s.commandId = 0x0Bu; // -1: the module sets up its own command buffer on number 11
            s.coldInit = !argv[2].empty() && argv[2][0] == '1';
            s.bvolLeft = {kBvolDefault, kBvolDefault};
            s.bvolRight = {kBvolDefault, kBvolDefault};

            ps2x::iop::setNativeSifCommandHandler(
                s.commandId, [generation](Ctx &next, const std::vector<uint8_t> &packet)
                { onCommand(next, packet, generation); });

            // The thread: "ready" to the EE, the 6 s alarm, the cold init.
            ctx.scheduleNativeCall(
                [generation](Ctx &next)
                {
                    State &st = state();
                    if (!st.running || generation != st.generation)
                        return;
                    sendReply(next, 3u, 0x10u);
                    setAlarm(next, usecToSysClock(kMaxAlarmUsec));
                    if (st.coldInit)
                        (void)sd::init(next, 0u);
                },
                0u);
            std::fprintf(stderr, "[bink-snd] native Bink sound module started (SIF command %u%s)\n", s.commandId,
                         s.coldInit ? ", cold init" : "");
            return 2; // REMOVABLE_RESIDENT_END
        }

        // .text+0xBD4: the module's stop entry.
        void stop(Ctx &ctx)
        {
            State &s = state();
            if (!s.running)
                return;
            for (uint32_t core = 0; core < 2u; ++core)
            {
                if (s.pcmBuffer[core] != 0u)
                {
                    s.pcmBuffer[core] = 0u;
                    sd::blockTrans(ctx, core, 2u, 0u, 0u);
                }
                // The original leaves its handler set; a native one would
                // outlive the module, so clear it.
                sd::setNativeTransIntrHandler(ctx, core, nullptr);
            }
            ps2x::iop::setNativeSifCommandHandler(s.commandId, nullptr);
            s.running = false;
            ++s.generation; // the alarm and pending passes end
            if (g_trace)
                std::fprintf(stderr, "[bink-snd] stopped\n");
        }

        void apply(PS2Runtime &)
        {
            if (const char *v = std::getenv("BEN10_NATIVE_BINK_SND"); v && v[0] == '0')
            {
                std::fprintf(stderr, "[bink-snd] native Bink sound module off (BEN10_NATIVE_BINK_SND=0): "
                                     "the IRX runs interpreted\n");
                return;
            }
            if (const char *v = std::getenv("BEN10_NATIVE_LIBSD"); v && v[0] == '0')
            {
                std::fprintf(stderr, "[bink-snd] native libsd is off, so is the native Bink sound module\n");
                return;
            }
            g_trace = std::getenv("BEN10_TRACE_BINK_SND") != nullptr;
            ps2x::iop::registerNativeModuleImage(kIopmodName, &start, &stop);
            std::fprintf(stderr, "[bink-snd] native Bink sound module serves '%s'; its IRX is not loaded\n",
                         kIopmodName);
        }
    }
}

// The registration's line number names its descriptor: keep it unique
// across src/ (the Windows unity build puts files together).



PS2_REGISTER_GAME_OVERRIDE("Native Bink movie sound module", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::bink_snd_native::apply);
