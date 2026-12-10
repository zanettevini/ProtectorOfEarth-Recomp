// pause_pc_settings.cpp: a "PC Settings" item in the game's own pause menu.
//
// WHAT IT DOES
//   The game's menus are scripts ("strats", bytecode run by FUN_00193b00,
//   findings/42). When the game pauses, this file changes the loaded pause
//   script (strat type "PauseMenu") so that:
//     1. its item list gets one more item, "PC Settings", after the
//        options item: the game's own menu draws it and the cursor reaches
//        it like any other;
//     2. choosing it (index 7) runs a block of the port's: the same steps
//        as the options item (hide the pause menu, then show it again when
//        done), with the options screen replaced by the port's PC Settings
//        screen (pc_settings_screen.cpp), called every frame through the
//        game's own native-call opcode until it closes.
//
// HOW (findings/42 s.3-s.6)
//   Script words are 32 bits: opcode in the top byte, operand bytes c, b,
//   a below. The patch:
//     - the options item's five words "slot15 = 3; slot16 = GameText;
//       call add-item" become "call A; jump +2" (the other words are
//       skipped); block A adds the options item as before, then
//       "slot15 = 7; slot16 = the port's GameText; call add-item";
//     - the switch on the chosen index (opcode 0x84, low 0, high 6) gets
//       its default offset pointed at block D, a switch of the port's: 7
//       goes to block E, anything else to the original default;
//     - block E: the options case's first 15 words (hide the menus);
//       "PcEnterGuiMode()" (the port's: keeps slots 0x17-0x1F of the pause
//       strat, which the next words use); the options screen's own words
//       that spawn its green bars (strat type "HoverBoardUI", handle in
//       slot 0x17); a loop "slot1A = PcReadOption(); if slot1A == 0
//       leave; wait one frame; repeat" (one frame of the PC Settings
//       screen per call); the options screen's own words that send the
//       bars away and wait until they are gone; "PcExitGuiMode()" (puts
//       the slots back); the options case's 15 "show the menus" words; a
//       far jump (a switch with only a default) to the end of the switch,
//       where the options case goes (findings/44).
//   The blocks and the item's GameText live in the port's corner of guest
//   RAM (guest_ram.h). The native functions are empty leftovers of the
//   game's PC version (ass_PcReadOption 0x001959D8, ass_PcEnterGuiMode
//   0x001957D0, ass_PcExitGuiMode 0x001957D8: `jr $ra` on the PS2) that
//   the port replaces; they act only when called from the port's block
//   (the script position, $s0, is in guest_ram.h's code area).
//   The bars' words are copied from the loaded options screen script at
//   every patch, found by their shape (findings/44 s.3); without them the
//   screen works without bars.
//
//   The script is found by its words, not by address (it moves with the
//   heap): the options item's sequence whose GameText has the key
//   "Panel-Options-21", the switch near it, the options case's shape. If
//   any of them does not look as expected nothing is changed. The pack is
//   loaded again for every level, so the search runs at every pause
//   (ass_PauseTextures(1), which the game calls before it spawns the pause
//   menu, findings/41 s.2).
//
// OPTIONS (environment)
//   BEN10_PAUSE_PC_SETTINGS=0      the pause menu is left as it is
//   BEN10_TRACE_PAUSE_PC_SETTINGS=1  logs the search and the patch

#include "menus/guest_ram.h"
#include "menus/pc_settings_screen.h"

#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ben10::menus
{
    namespace
    {
        constexpr uint32_t kPauseTextures = 0x00170A20u; // ass_PauseTextures (findings/41 s.2)
        constexpr uint32_t kFrameNative = 0x001959D8u;   // ass_PcReadOption: empty on the PS2
        constexpr uint32_t kEnterNative = 0x001957D0u;   // ass_PcEnterGuiMode: empty on the PS2
        constexpr uint32_t kExitNative = 0x001957D8u;    // ass_PcExitGuiMode: empty on the PS2

        // Slots 0x17-0x1F of the pause strat, used by the bars' words, are
        // kept here while the screen is open (guest_ram.h text area).
        constexpr uint32_t kFirstKeptSlot = 0x17u, kKeptSlots = 9u;
        constexpr uint32_t kKeptSlotsAt = kTextArea + 0x0F00u;
        constexpr uint32_t kObjectSlotBank = 0x1F8u; // strat object +0x1F8: its slot bank (findings/42 s.3)

        // The item's GameText and its strings (guest_ram.h layout).
        constexpr uint32_t kItemText = kTextArea + 0x000u;  // 10 x {text, 0}
        constexpr uint32_t kItemKey = kTextArea + 0x080u;   // language 0: the key
        constexpr uint32_t kItemLabel = kTextArea + 0x0C0u; // the shown text
        constexpr const char *kKey = "Panel-PcSettings-1";
        constexpr const char *kLabel = "PC Settings";

        // The script blocks.
        constexpr uint32_t kBlockA = kCodeArea + 0x000u; // add the items
        constexpr uint32_t kBlockD = kCodeArea + 0x040u; // the choice
        constexpr uint32_t kBlockE = kCodeArea + 0x080u; // the PC Settings case

        constexpr uint32_t kOurIndex = 7u; // after the debug items (5, 6)

        // The options case (findings/42 s.5): 15 words hide the menus, the
        // screen's spawn and wait loop follow, 15 words from kShowWords show
        // them again, and the word at kEndJump jumps to the switch's end.
        constexpr uint32_t kShowWords = 0x7Cu;
        constexpr uint32_t kEndJump = 0xB8u;

        // Instruction words (findings/42 s.3, s.5).
        constexpr uint32_t opSetInt(uint32_t slot, uint32_t value) { return 0x32000000u | (slot << 16) | 0xFF00u | (value & 0xFFu); }
        constexpr uint32_t kOpSetWord16 = 0x5A160000u;   // slot 0x16 = next word
        constexpr uint32_t kOpCall = 0x7E000000u;        // call: next word is the byte offset
        constexpr uint32_t kOpReturn = 0x88FFFFFFu;
        constexpr uint32_t kOpJumpOver2 = 0x78000002u;   // skip two words
        constexpr uint32_t kOpSwitchSlot4 = 0x84040000u;
        constexpr uint32_t kOpSwitchSlot1A = 0x841A0000u;
        constexpr uint32_t kOpNativeResult1A = 0x811A1A00u; // slot 0x1A = native(args at slot 0x1A)
        constexpr uint32_t kOpNative1A = 0x80FF1A00u;       // native(args at slot 0x1A), no result
        constexpr uint32_t kOpLeaveIfZero1A = 0x7A1A0002u;  // if slot 0x1A == 0: skip two words
        constexpr uint32_t kOpWaitFrame = 0x47FFFF00u;
        constexpr uint32_t kOpLoopBack5 = 0x7800FFFBu;      // back five words

        bool g_trace = false;
        PS2Runtime::RecompiledFunction g_originalPauseTextures = nullptr;
        uint32_t g_patchedAt = 0; // the options item's patched words (0: none)

        // A call's offset word at `at` reaching `target`: from the word after it.
        uint32_t offsetTo(uint32_t at, uint32_t target)
        {
            return target - (at + 4u);
        }

        uint32_t targetOf(const uint8_t *rdram, uint32_t at)
        {
            return at + 4u + readWord(rdram, at);
        }

        bool gameTextKeyIs(const uint8_t *rdram, uint32_t text, const char *key)
        {
            if (text < 0x00100000u || text >= PS2_RAM_SIZE)
                return false;
            return readString(rdram, readWord(rdram, text), 64) == key;
        }

        // The options item's five words: slot15 = 3; slot16 = <GameText
        // "Panel-Options-21">; call add-item.
        uint32_t findOptionsItem(const uint8_t *rdram)
        {
            const uint8_t *ram = getConstMemPtr(rdram, 0u);
            if (!ram)
                return 0;
            for (uint32_t at = 0x00100000u; at + 20u <= PS2_RAM_SIZE; at += 4u)
            {
                uint32_t w0;
                std::memcpy(&w0, ram + at, 4);
                if (w0 != opSetInt(0x15u, 3u))
                    continue;
                uint32_t w1, w2, w3;
                std::memcpy(&w1, ram + at + 4u, 4);
                std::memcpy(&w2, ram + at + 8u, 4);
                std::memcpy(&w3, ram + at + 12u, 4);
                if (w1 == kOpSetWord16 && w3 == kOpCall && gameTextKeyIs(rdram, w2, "Panel-Options-21"))
                    return at;
            }
            return 0;
        }

        // The switch on the chosen index (slot 4, low 0, high 6) near the item.
        uint32_t findSwitch(const uint8_t *rdram, uint32_t near)
        {
            const uint32_t from = near > 0x4000u ? near - 0x4000u : 0u;
            for (uint32_t at = from; at < near + 0x4000u && at + 48u <= PS2_RAM_SIZE; at += 4u)
            {
                if (readWord(rdram, at) == kOpSwitchSlot4 && readWord(rdram, at + 4u) == 0u &&
                    readWord(rdram, at + 8u) == 6u)
                    return at;
            }
            return 0;
        }

        // The options case has the shape findings/42 s.5 describes.
        bool optionsCaseLooksRight(const uint8_t *rdram, uint32_t c)
        {
            return readWord(rdram, c + 0x00u) == 0x811A0800u &&      // slot1A = GetStratAddr(slot8)
                   readWord(rdram, c + 0x08u) == 0x7A1A0006u &&      // if 0, skip the message
                   readWord(rdram, c + 0x1Cu) == 0x80FF1A00u &&      // SendByStratPtr (hide)
                   readWord(rdram, c + 0x34u) == 0x80FF1A00u &&
                   readWord(rdram, c + 0x68u) == 0x811A1700u &&      // slot1A = GetStratAddr(screen)
                   readWord(rdram, c + 0x70u) == 0x7A1A0002u &&
                   readWord(rdram, c + 0x74u) == kOpWaitFrame &&
                   readWord(rdram, c + 0x78u) == kOpLoopBack5 &&
                   readWord(rdram, c + kShowWords) == 0x0A1AFF03u && // show: slot1A = slot3
                   (readWord(rdram, c + kEndJump) >> 16) == 0x7800u; // jump to the end of the switch
        }

        // The options screen's words that spawn its bars (findings/44 s.3):
        // slot19 = <the "HoverBoardUI" type>; slot1A = 5 (arguments);
        // slots 1B-1C = (opcode 0x86); slot1D = 700.0; slot1E = 300.0;
        // slot1F = 1.0; slot17 = SpawnAfterS(...); then the flag 0x40000
        // set in the new strat (as the pause script does for the options
        // screen). 17 words; word 1 is the type record's address.
        constexpr uint32_t kBarsSpawnWords = 17u;
        constexpr uint32_t kBarsSpawn[kBarsSpawnWords] = {
            0x5A190000u, 0u, 0x321AFF05u, 0x861B1C00u, 0x5A1DFF00u, 0x442F0000u, 0x5A1EFF00u, 0x43960000u, 0x391FFF08u,
            0x81171900u, 0x00169320u, 0x0A19FF17u, 0x4219502Fu, 0x57191900u, 0x00040000u, 0x27010017u, 0x4319502Fu};
        // ... and the words that send them away (property 0x12B of the
        // strat in slot 0x17 = 3) and wait until GetStratAddr(slot17) is 0.
        constexpr uint32_t kBarsCloseWords = 7u;
        constexpr uint32_t kBarsClose[kBarsCloseWords] = {0x27010017u, 0x4403F12Bu, 0x81191700u, 0x0016FF88u,
                                                          0x7A190002u, 0x47FFFF00u, 0x7800FFFBu};

        bool strategyTypeNamed(const uint8_t *rdram, uint32_t record, const char *name)
        {
            // A strat type record (0x44 bytes): +4 the name's address.
            if (record < 0x00100000u || record + 0x44u > PS2_RAM_SIZE)
                return false;
            const uint32_t text = readWord(rdram, record + 4u);
            return text >= 0x00100000u && text < PS2_RAM_SIZE && readString(rdram, text, 32) == name;
        }

        uint32_t findWords(const uint8_t *rdram, uint32_t from, uint32_t to, const uint32_t *words, uint32_t count,
                           int wildcard)
        {
            for (uint32_t at = from; at < to && at + count * 4u <= PS2_RAM_SIZE; at += 4u)
            {
                uint32_t i = 0;
                for (; i < count; ++i)
                {
                    if (int(i) != wildcard && readWord(rdram, at + i * 4u) != words[i])
                        break;
                }
                if (i == count)
                    return at;
            }
            return 0;
        }

        void writeGameText(uint8_t *rdram)
        {
            writeString(rdram, kItemKey, kKey);
            writeString(rdram, kItemLabel, kLabel);
            for (uint32_t language = 0; language < 10u; ++language)
            {
                // Language 0 holds the key; every language shows the label
                // (the disc's other languages are empty, findings/42 s.2).
                writeWord(rdram, kItemText + language * 8u, language == 0u ? kItemKey : kItemLabel);
                writeWord(rdram, kItemText + language * 8u + 4u, 0u);
            }
        }

        void patch(uint8_t *rdram)
        {
            // Already done for the script now in memory?
            if (g_patchedAt != 0u && readWord(rdram, g_patchedAt) == kOpCall &&
                readWord(rdram, g_patchedAt + 4u) == offsetTo(g_patchedAt + 4u, kBlockA) &&
                readWord(rdram, g_patchedAt + 8u) == kOpJumpOver2)
                return;
            g_patchedAt = 0;

            const uint32_t item = findOptionsItem(rdram);
            if (item == 0u)
            {
                if (g_trace)
                    std::fprintf(stderr, "[pause-menu] the options item was not found: the pause menu is left as it is\n");
                return;
            }
            const uint32_t sw = findSwitch(rdram, item);
            if (sw == 0u)
            {
                std::fprintf(stderr, "[pause-menu] the choice's switch was not found near 0x%08X: not changed\n", item);
                return;
            }
            const uint32_t addItem = targetOf(rdram, item + 16u);
            const uint32_t defaultWord = sw + 12u;
            const uint32_t originalDefault = targetOf(rdram, defaultWord);
            const uint32_t optionsCase = targetOf(rdram, sw + 16u + 3u * 4u); // table entry 3
            if (!optionsCaseLooksRight(rdram, optionsCase))
            {
                std::fprintf(stderr, "[pause-menu] the options case at 0x%08X looks different: not changed\n", optionsCase);
                return;
            }
            const uint32_t switchEnd = (optionsCase + kEndJump) + 4u +
                                       uint32_t(int32_t(int16_t(readWord(rdram, optionsCase + kEndJump) & 0xFFFFu)) * 4);
            const uint32_t optionsText = readWord(rdram, item + 8u);

            writeGameText(rdram);

            // Block A: the options item as before, then the port's.
            uint32_t a = kBlockA;
            auto put = [&](uint32_t &at, uint32_t word) { writeWord(rdram, at, word); at += 4u; };
            put(a, opSetInt(0x15u, 3u));
            put(a, kOpSetWord16);
            put(a, optionsText);
            put(a, kOpCall);
            put(a, offsetTo(a, addItem));
            put(a, opSetInt(0x15u, kOurIndex));
            put(a, kOpSetWord16);
            put(a, kItemText);
            put(a, kOpCall);
            put(a, offsetTo(a, addItem));
            // Slot 5 is the item count the menu strat is given (7: indices
            // 0-6, set before the list is built); one more for index 7.
            put(a, opSetInt(0x05u, kOurIndex + 1u));
            put(a, kOpReturn);

            // Block D: 7 -> block E, anything else -> the original default.
            uint32_t d = kBlockD;
            put(d, kOpSwitchSlot4);
            put(d, kOurIndex);
            put(d, kOurIndex);
            put(d, offsetTo(d, originalDefault));
            put(d, offsetTo(d, kBlockE));

            // The options screen's bars, in the same pack (near the case).
            const uint32_t near0 = optionsCase > 0x10000u ? optionsCase - 0x10000u : 0u;
            uint32_t barsSpawn = 0, barsClose = 0;
            for (uint32_t from = near0; from < optionsCase + 0x10000u;)
            {
                const uint32_t at = findWords(rdram, from, optionsCase + 0x10000u, kBarsSpawn, kBarsSpawnWords, 1);
                if (at == 0u)
                    break;
                if (strategyTypeNamed(rdram, readWord(rdram, at + 4u), "HoverBoardUI"))
                {
                    barsSpawn = at;
                    break;
                }
                from = at + 4u;
            }
            if (barsSpawn != 0u)
                barsClose = findWords(rdram, barsSpawn, barsSpawn + 0x2000u, kBarsClose, kBarsCloseWords, -1);
            if (barsSpawn == 0u || barsClose == 0u)
            {
                std::fprintf(stderr, "[pause-menu] the options screen's bars were not found: PC Settings without them\n");
                barsSpawn = barsClose = 0;
            }

            // Block E: hide, keep slots, bars in, the screen's loop, bars
            // out, slots back, show, back to the switch's end.
            uint32_t e = kBlockE;
            for (uint32_t i = 0; i < 15u; ++i)
                put(e, readWord(rdram, optionsCase + i * 4u));
            put(e, kOpNative1A);
            put(e, kEnterNative);
            if (barsSpawn != 0u)
                for (uint32_t i = 0; i < kBarsSpawnWords; ++i)
                    put(e, readWord(rdram, barsSpawn + i * 4u));
            put(e, kOpNativeResult1A);
            put(e, kFrameNative);
            put(e, kOpLeaveIfZero1A);
            put(e, kOpWaitFrame);
            put(e, kOpLoopBack5);
            if (barsClose != 0u)
                for (uint32_t i = 0; i < kBarsCloseWords; ++i)
                    put(e, readWord(rdram, barsClose + i * 4u));
            put(e, kOpNative1A);
            put(e, kExitNative);
            for (uint32_t i = 0; i < 15u; ++i)
                put(e, readWord(rdram, optionsCase + kShowWords + i * 4u));
            put(e, kOpSwitchSlot1A); // low 1, high 0: always the default
            put(e, 1u);
            put(e, 0u);
            put(e, offsetTo(e, switchEnd));

            // Now the game's words: the item, then the switch's default.
            writeWord(rdram, item + 0u, kOpCall);
            writeWord(rdram, item + 4u, offsetTo(item + 4u, kBlockA));
            writeWord(rdram, item + 8u, kOpJumpOver2);
            writeWord(rdram, defaultWord, offsetTo(defaultWord, kBlockD));
            g_patchedAt = item;
            std::fprintf(stderr,
                         "[pause-menu] \"PC Settings\" added (item at 0x%08X, add-item 0x%08X, switch 0x%08X, options case "
                         "0x%08X, end 0x%08X, bars 0x%08X/0x%08X)\n",
                         item, addItem, sw, optionsCase, switchEnd, barsSpawn, barsClose);
        }

        // ass_PauseTextures(on): the pause menu is about to be spawned.
        // Natives called without a result (opcode 0x80) get the object in
        // a0 and their arguments' slots in a1; with a result (0x81) the
        // object in a0, the result slot in a1, the arguments in a2, and the
        // interpreter stores v0 in the result slot (findings/42 s.3).
        void pauseTextures(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t args = GPR_U32(ctx, 5);
            if (readWord(rdram, args) != 0u)
                patch(rdram);
            g_originalPauseTextures(rdram, ctx, runtime);
        }

        // True when a native is called from the port's block. The script VM
        // keeps the script position in $s0 while it runs (it writes object
        // +0x1F0 back only when the script waits), so $s0 points just past
        // the native call.
        bool fromOurBlock(R5900Context *ctx)
        {
            const uint32_t position = GPR_U32(ctx, 16);
            return position >= kCodeArea && position < kCodeAreaEnd;
        }

        // The port's native (the empty ass_PcReadOption): one frame of the
        // PC Settings screen; the result slot gets 1 while it stays open.
        void frameNative(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t object = GPR_U32(ctx, 4);
            const uint32_t result = GPR_U32(ctx, 5);
            bool open = false;
            if (fromOurBlock(ctx))
                open = screenFrame(rdram, ctx, runtime, object);
            if (result != 0u)
                writeWord(rdram, result, open ? 1u : 0u);
            setReturnS32(ctx, open ? 1 : 0);
            ctx->pc = GPR_U32(ctx, 31);
        }

        // ass_PcEnterGuiMode / ass_PcExitGuiMode from the port's block: keep
        // and put back the pause strat's slots 0x17-0x1F (0x80 natives: the
        // object in a0).
        void keepSlots(uint8_t *rdram, R5900Context *ctx, bool restore)
        {
            const uint32_t object = GPR_U32(ctx, 4);
            if (object < 0x00100000u || object + 0x200u > PS2_RAM_SIZE)
                return;
            const uint32_t bank = readWord(rdram, object + kObjectSlotBank);
            if (bank < 0x00100000u || bank + 0x100u > PS2_RAM_SIZE)
                return;
            for (uint32_t i = 0; i < kKeptSlots; ++i)
            {
                const uint32_t slot = bank + (kFirstKeptSlot + i) * 4u;
                const uint32_t kept = kKeptSlotsAt + i * 4u;
                if (restore)
                    writeWord(rdram, slot, readWord(rdram, kept));
                else
                    writeWord(rdram, kept, readWord(rdram, slot));
            }
        }

        void enterNative(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (fromOurBlock(ctx))
                keepSlots(rdram, ctx, false);
            ctx->pc = GPR_U32(ctx, 31);
        }

        void exitNative(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (fromOurBlock(ctx))
                keepSlots(rdram, ctx, true);
            ctx->pc = GPR_U32(ctx, 31);
        }

        void apply(PS2Runtime &runtime)
        {
            if (const char *off = std::getenv("BEN10_PAUSE_PC_SETTINGS"); off && off[0] == '0')
                return;
            g_trace = std::getenv("BEN10_TRACE_PAUSE_PC_SETTINGS") != nullptr;
            g_originalPauseTextures = runtime.lookupFunction(kPauseTextures);
            if (!g_originalPauseTextures || !runtime.lookupFunction(kFrameNative) ||
                !runtime.lookupFunction(kEnterNative) || !runtime.lookupFunction(kExitNative))
            {
                std::fprintf(stderr, "[pause-menu] script functions not found: no PC Settings item\n");
                return;
            }
            runtime.replaceFunction(kPauseTextures, &pauseTextures);
            runtime.replaceFunction(kFrameNative, &frameNative);
            runtime.replaceFunction(kEnterNative, &enterNative);
            runtime.replaceFunction(kExitNative, &exitNative);
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("PC Settings in the pause menu (BEN10_PAUSE_PC_SETTINGS)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::menus::apply);
