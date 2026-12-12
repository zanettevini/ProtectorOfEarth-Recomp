// pad_native.cpp: the game's libpad as the port's own code, for up to four players (findings/40).
//
// WHAT IT IS FOR
//   The game's EE-side libpad (0x001C10C8-0x001C2088, compared with the
//   PS2SDK's in findings/15 s.11) talks to PADMAN on the IOP. Its 15
//   functions were bound to PS2Recomp's generic pad stubs
//   (ben10_poe.toml), which answer the game from the host's keyboard and
//   gamepads; PADMAN.IRX was still loaded and run by the IOP interpreter
//   although the EE never sent it a command.
//
// WHAT IT DOES
//   Replaces 13 of the 15 functions with the port's own (the other two,
//   the vibration calls, are src/overrides/vibration.cpp's), with the
//   behaviour of PS2Recomp's stubs that the game was played with: a
//   controller opens in digital mode, a mode or button-info change is
//   reported by GetState as "executing" once and then "stable", pressure
//   bytes are full while a button is held once the game turned pressure
//   on. The state is kept per port and multitap slot (2 x 4), and the
//   controllers come from src/input/players.cpp: player 1 at port 0 slot 0,
//   player 2 at port 1 slot 0, players 3 and 4 at slot 1 (multitap). Then
//   PADMAN.IRX is not loaded (PS2Recomp's native-module list, patch 0092).
//
// THE CONTROLLER BUS (findings/40 s.7)
//   MTAPMAN.IRX (the multitap) is not loaded either: the EE never binds its
//   RPC server (tools/analyzer/rpc_calls.py lists no multitap SID) and no
//   module imports it; the port answers every slot itself. SIO2MAN.IRX
//   (the controller and memory-card bus) is imported only by PADMAN, MCMAN
//   and MTAPMAN (tools/analyzer/irx_imports.py): with the three gone
//   (MCMAN: src/iop/memory_card_modules.cpp) it is not loaded either.
//
// The game calls these functions on its own thread only; the state is
// still guarded by a lock (a status line may read it).
//
// OPTIONS (environment, read once)
//   BEN10_NATIVE_PADMAN=0   PS2Recomp's stubs and PADMAN.IRX, as before

#include "input/players.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"
#include "runtime/ps2_memory.h"
#include "ps2x/iop/iop_native_imports.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>

namespace ben10::pad_native
{
    namespace
    {
        constexpr int32_t kStateDisconnected = 0;
        constexpr int32_t kStateExecuting = 5; // a command in progress (PAD_STATE_EXECCMD)
        constexpr int32_t kStateStable = 6;
        constexpr int32_t kTypeDigital = 4;    // mode IDs (PAD_MODECURID)
        constexpr int32_t kTypeDualShock = 7;
        constexpr uint8_t kModeDigital = 0x41; // the frame's mode byte
        constexpr uint8_t kModeDualShock = 0x73;

        struct Slot
        {
            bool open = false;
            bool analog = false;   // real pads open digital (mode ID 4)
            bool pressure = false; // scePadEnterPressMode
            uint16_t buttonMask = 0xFFFFu;
            uint32_t dmaAddress = 0;
            uint32_t requestState = 0;
            uint32_t transientState = 0;
        };

        std::mutex g_lock;
        std::array<std::array<Slot, input::kSlots>, input::kPorts> g_slots{};

        int arg(const R5900Context *ctx, int reg)
        {
            return static_cast<int32_t>(getRegU32(ctx, reg));
        }

        // The state of the port and slot in a0/a1, or null; g_lock held.
        Slot *slotOf(const R5900Context *ctx)
        {
            const int port = arg(ctx, 4);
            const int slot = arg(ctx, 5);
            if (port < 0 || port >= input::kPorts || slot < 0 || slot >= input::kSlots)
                return nullptr;
            return &g_slots[size_t(port)][size_t(slot)];
        }

        bool hasController(const R5900Context *ctx)
        {
            const int player = input::playerAt(arg(ctx, 4), arg(ctx, 5));
            return player >= 0 && input::connected(player);
        }

        // scePadInit (0x001C10C8)
        void padInit(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            for (auto &port : g_slots)
                port.fill(Slot{});
            setReturnS32(ctx, 1);
        }

        // scePadPortOpen (0x001C1478): a2 = the pad's DMA area (two 128-byte
        // frames); its first 32 bytes are cleared, as PS2Recomp's stub did.
        void padPortOpen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            const uint32_t dma = getRegU32(ctx, 6);
            uint8_t *area = dma != 0u ? getMemPtr(rdram, dma) : nullptr;
            std::lock_guard<std::mutex> lock(g_lock);
            Slot *slot = slotOf(ctx);
            if (!slot || (dma != 0u && !area))
            {
                setReturnS32(ctx, 0);
                return;
            }
            *slot = Slot{};
            slot->open = true;
            slot->dmaAddress = dma;
            if (area)
                std::memset(area, 0, 32);
            setReturnS32(ctx, 1);
        }

        // scePadRead (0x001C17B8): a2 = 32 bytes for the frame.
        void padRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            uint8_t *out = getMemPtr(rdram, getRegU32(ctx, 6));
            const int player = input::playerAt(arg(ctx, 4), arg(ctx, 5));
            Slot slot;
            {
                std::lock_guard<std::mutex> lock(g_lock);
                const Slot *shared = slotOf(ctx);
                if (!out || !shared || !shared->open || player < 0)
                {
                    setReturnS32(ctx, 0);
                    return;
                }
                slot = *shared;
            }
            uint8_t frame[32];
            if (!input::read(player, frame))
            {
                setReturnS32(ctx, 0);
                return;
            }
            frame[0] = 0;
            frame[1] = slot.analog ? kModeDualShock : kModeDigital;
            // Pressure bytes, in PADMAN's order: full while held, once the
            // game turned pressure on and left the button in its mask.
            const uint16_t buttons = static_cast<uint16_t>(frame[2] | (frame[3] << 8));
            static constexpr uint16_t kPressureOrder[] = {0x0020u, 0x0080u, 0x0010u, 0x0040u, 0x1000u, 0x2000u,
                                                          0x4000u, 0x8000u, 0x0400u, 0x0100u, 0x0800u, 0x0200u};
            for (size_t i = 0; i < std::size(kPressureOrder); ++i)
            {
                const uint16_t mask = kPressureOrder[i];
                frame[8 + i] = (slot.pressure && (slot.buttonMask & mask) && (buttons & mask) == 0u) ? 0xFFu : 0u;
            }
            std::memcpy(out, frame, sizeof(frame));
            setReturnS32(ctx, 1);
        }

        // scePadGetState (0x001C1830)
        void padGetState(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            const bool present = hasController(ctx);
            std::lock_guard<std::mutex> lock(g_lock);
            Slot *slot = slotOf(ctx);
            int32_t state = kStateDisconnected;
            if (slot && slot->open && present)
            {
                state = slot->transientState != 0u ? int32_t(slot->transientState) : kStateStable;
                slot->transientState = 0u;
            }
            setReturnS32(ctx, state);
        }

        // Marks a command sent (scePadGetState says "executing" once).
        void commandSent(Slot &slot)
        {
            slot.transientState = uint32_t(kStateExecuting);
        }

        // scePadSetReqState (0x001C18B0)
        void padSetReqState(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            if (Slot *slot = slotOf(ctx); slot && slot->open)
            {
                slot->requestState = getRegU32(ctx, 6) != 0u ? 1u : 0u;
                commandSent(*slot);
            }
            setReturnS32(ctx, 1);
        }

        // scePadGetReqState (0x001C1968)
        void padGetReqState(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            const Slot *slot = slotOf(ctx);
            setReturnS32(ctx, int32_t(slot ? slot->requestState : 0u));
        }

        // scePadInfoAct (0x001C19C8): a2 = motor (-1: how many, 2), a3 = which
        // property (libpad's "term": 1 function, 2 subfunction, 3 size, 4
        // current). Before turning vibration on, the game's pad update
        // (FUN_00123348, 0x123630-0x123698) requires: 2 motors, function 1
        // for both, size 0 for motor 0 (the small one, on/off) and 1 for
        // motor 1 (the large one, a strength byte); otherwise it never sets
        // the motors up. PS2Recomp's stub answered 1 for every property, so
        // the game took the size check as failed and never vibrated. Terms
        // 2 and 4 are not read by the game: 0.
        void padInfoAct(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            const Slot *slot = slotOf(ctx);
            const int act = arg(ctx, 6);
            const int term = arg(ctx, 7);
            int32_t result = 0;
            if (slot && slot->open)
            {
                if (act < 0)
                    result = 2;
                else if (act < 2 && term == 1)
                    result = 1;           // a vibration motor
                else if (act < 2 && term == 3)
                    result = act == 0 ? 0 : 1; // size: small motor on/off, large motor 8 bits
            }
            setReturnS32(ctx, result);
        }

        // scePadInfoMode (0x001C1AE8): a2 = what (1 current ID, 2 current
        // extended ID, 3 current offset, 4 mode table), a3 = table index.
        void padInfoMode(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            const Slot *slot = slotOf(ctx);
            if (!slot || !slot->open)
            {
                setReturnS32(ctx, 0);
                return;
            }
            const int what = arg(ctx, 6);
            const int index = arg(ctx, 7);
            const int32_t id = slot->analog ? kTypeDualShock : kTypeDigital;
            int32_t result = 0;
            if (what == 1 || what == 2)
                result = id;
            else if (what == 4)
                result = index == -1 ? 1 : index == 0 ? id : 0;
            setReturnS32(ctx, result);
        }

        // scePadSetMainMode (0x001C1C20): a2 = 1 analog (DualShock), 0 digital.
        void padSetMainMode(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            Slot *slot = slotOf(ctx);
            if (!slot || !slot->open)
            {
                setReturnS32(ctx, 0);
                return;
            }
            slot->analog = getRegU32(ctx, 6) != 0u;
            slot->requestState = 0u;
            commandSent(*slot);
            setReturnS32(ctx, 1);
        }

        // scePadSetButtonInfo (0x001C1E78): a2 = the pressure-sensitive buttons.
        void padSetButtonInfo(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            if (Slot *slot = slotOf(ctx); slot && slot->open)
            {
                slot->buttonMask = static_cast<uint16_t>(getRegU32(ctx, 6));
                slot->requestState = 0u;
                commandSent(*slot);
            }
            setReturnS32(ctx, 1);
        }

        // scePadInfoPressMode (0x001C1F28): the pad has pressure buttons.
        void padInfoPressMode(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            const Slot *slot = slotOf(ctx);
            setReturnS32(ctx, slot && slot->open ? 1 : 0);
        }

        // scePadEnterPressMode (0x001C1FA8)
        void padEnterPressMode(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            std::lock_guard<std::mutex> lock(g_lock);
            Slot *slot = slotOf(ctx);
            if (!slot || !slot->open)
            {
                setReturnS32(ctx, 0);
                return;
            }
            slot->pressure = true;
            slot->requestState = 0u;
            commandSent(*slot);
            setReturnS32(ctx, 1);
        }

        // scePadGetModVersion (0x001C2018): the caller checks major version 4
        // is not exceeded; PS2Recomp's stub answered 0x0200.
        void padGetModVersion(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            setReturnS32(ctx, 0x0200);
        }

        void apply(PS2Runtime &runtime)
        {
            if (const char *off = std::getenv("BEN10_NATIVE_PADMAN"); off && off[0] == '0')
            {
                std::fprintf(stderr, "[pad-native] off (BEN10_NATIVE_PADMAN=0): PS2Recomp's pad stubs and PADMAN.IRX\n");
                return;
            }
            struct Binding
            {
                uint32_t address;
                PS2Runtime::RecompiledFunction function;
            };
            static constexpr Binding kBindings[] = {
                {0x001C10C8u, &padInit},           {0x001C1478u, &padPortOpen},     {0x001C17B8u, &padRead},
                {0x001C1830u, &padGetState},       {0x001C18B0u, &padSetReqState},  {0x001C1968u, &padGetReqState},
                {0x001C19C8u, &padInfoAct},        {0x001C1AE8u, &padInfoMode},     {0x001C1C20u, &padSetMainMode},
                {0x001C1E78u, &padSetButtonInfo},  {0x001C1F28u, &padInfoPressMode},
                {0x001C1FA8u, &padEnterPressMode}, {0x001C2018u, &padGetModVersion},
            };
            for (const Binding &b : kBindings)
            {
                if (!runtime.lookupFunction(b.address))
                {
                    std::fprintf(stderr, "[pad-native] libpad function 0x%08X not found: PS2Recomp's stubs stay\n",
                                 b.address);
                    return;
                }
            }
            for (const Binding &b : kBindings)
                runtime.replaceFunction(b.address, b.function);
            // The EE never talks to PADMAN now (the vibration calls never
            // did: PS2Recomp's stubs or vibration.cpp answer them).
            ps2x::iop::registerNativeModule("PADMAN.IRX");
            ps2x::iop::registerNativeModule("MTAPMAN.IRX");
            // SIO2MAN's other users: MCMAN (unless BEN10_NATIVE_MCSERV=0).
            const char *memoryCard = std::getenv("BEN10_NATIVE_MCSERV");
            const bool busUnused = !(memoryCard && memoryCard[0] == '0');
            if (busUnused)
                ps2x::iop::registerNativeModule("SIO2MAN.IRX");
            std::fprintf(stderr,
                         "[pad-native] libpad is the port's own (%zu functions); PADMAN.IRX, MTAPMAN.IRX%s are not "
                         "loaded\n",
                         std::size(kBindings), busUnused ? " and SIO2MAN.IRX" : "");
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Native libpad (BEN10_NATIVE_PADMAN)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::pad_native::apply);
