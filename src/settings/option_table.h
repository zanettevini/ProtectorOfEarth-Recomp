// option_table.h: every option a player can set, shared by the game and the launcher (findings/41, 63).
//
// WHAT IT IS
//   The options of ben10_poe.ini: each one's short name, its environment
//   variable (BEN10_...), where it is shown, its label, a line of help, its
//   default and its choices. The game builds its option list from it
//   (live_settings.cpp: the file's parser, the PC Settings menu, the saved
//   file); the launcher's Settings page shows the "Game" and "Experimental"
//   ones and writes ben10_poe.ini (launcher/src/settings_page.cpp). Header
//   only, no dependencies, so the launcher (a project of its own) includes
//   it as ../src/settings/option_table.h.
//
// WHERE AN OPTION SHOWS (Entry::where, any combination)
//   kMenu          the game's PC Settings menu (pause and options screens)
//   kGame          the launcher's Settings > Game tab
//   kExperimental  the launcher's Settings > Experimental tab: performance
//                  and rendering choices for testing, and diagnostics that
//                  write more to the log
//   0              file only: a name the parser knows, shown nowhere
//
// DEFAULTS
//   byDefault is what the port does with the variable unset: the original
//   game's behaviour (AGENTS.md s.6), except where a decision says
//   otherwise (D22: fast VU math). The launcher writes no line for an
//   option at its default and removes the line when the player picks it
//   again, so flags that act when merely set (BEN10_PROFILE,
//   BEN10_FPS_LOG) are never written as "off".

#pragma once

#include <cstddef>

namespace ben10::option_table
{
    struct Choice
    {
        const char *value;
        const char *label;
    };

    enum Where : unsigned
    {
        kFileOnly = 0u,
        kMenu = 1u,
        kGame = 2u,
        kExperimental = 4u,
    };

    struct Entry
    {
        const char *key;       // the short name in ben10_poe.ini
        const char *variable;  // the environment variable (BEN10_...)
        const char *section;   // the group: "Display", "Graphics", "Controls"; "Performance", "Diagnostics" (Experimental)
        const char *label;     // shown name (nullptr: file only)
        const char *help;      // one line under the label (may be nullptr)
        const char *byDefault; // the value with the variable unset ("" none)
        const Choice *choices; // nullptr: free text (file only)
        size_t choiceCount;
        unsigned where;
    };

    // Shared choice lists.
    inline constexpr Choice kOnOff[] = {{"0", "Off"}, {"1", "On"}};
    inline constexpr Choice kOnOffDefaultOn[] = {{"1", "On"}, {"0", "Off"}};
    inline constexpr Choice kSmoothMotion[] = {{"0", "Off"},     {"120", "120 FPS"}, {"144", "144 FPS"},
                                               {"165", "165 FPS"}, {"240", "240 FPS"}, {"max", "Unlimited"}};
    inline constexpr Choice kPictureFilter[] = {{"auto", "Automatic"}, {"nearest", "Sharp"}, {"linear", "Smooth"}};
    inline constexpr Choice kScale[] = {{"screen", "Screen"}, {"1", "1x"}, {"2", "2x"}, {"3", "3x"}, {"4", "4x"}, {"6", "6x"}};
    inline constexpr Choice kSsaa[] = {{"1", "Off"}, {"smaa", "SMAA"}, {"2", "2x2"}, {"4", "4x4"}};
    inline constexpr Choice kMipBias[] = {{"0", "Off"}, {"auto", "On"}};
    inline constexpr Choice kPad[] = {{"0", "Pad 1"}, {"1", "Pad 2"}, {"2", "Pad 3"}, {"3", "Pad 4"}};
    inline constexpr Choice kCursorHide[] = {{"3000", "On"}, {"0", "Off"}};
    inline constexpr Choice kRenderer[] = {{"native", "Native"}, {"gpu", "paraLLEl-GS"}, {"cpu", "CPU GS"}};
    inline constexpr Choice kPresenter[] = {{"vulkan", "Vulkan"}, {"sdl", "SDL 2D"}};
    inline constexpr Choice kPresentation[] = {{"auto", "From the GPU"}, {"readback", "Copied back"}};
    inline constexpr Choice kReadback[] = {{"sync", "Wait"}, {"async", "Don't wait"}};
    inline constexpr Choice kSurfaceMb[] = {{"", "Automatic"}, {"1024", "1 GB"}, {"2048", "2 GB"}, {"4096", "4 GB"}};
    inline constexpr Choice kFlicker[] = {{"1", "Sharp"}, {"0", "Blend (PS2)"}};
    inline constexpr Choice kFallback[] = {{"1", "On"}, {"0", "Off"}};
    inline constexpr Choice kSmoothSave[] = {{"0", "Off"}, {"logs/motion", "On"}};
    // BEN10_PROFILE is the file's path; the game runs in the install folder.
    inline constexpr Choice kProfile[] = {{"0", "Off"}, {"logs/profile.txt", "On"}};

#define BEN10_CHOICES(list) list, sizeof(list) / sizeof(list[0])
#define BEN10_NO_CHOICES nullptr, 0

    // In the PC Settings menu's order, by section.
    inline constexpr Entry kEntries[] = {
        // ---- Display
        {"fullscreen", "BEN10_FULLSCREEN", "Display", "Fullscreen", "Borderless, at the desktop's resolution (F11 also switches)",
         "0", BEN10_CHOICES(kOnOff), kMenu | kGame},
        {"vsync", "BEN10_VSYNC", "Display", "Vertical Sync", "Off: lower latency, the picture may tear", "1",
         BEN10_CHOICES(kOnOffDefaultOn), kMenu | kGame},
        {"present_filter", "BEN10_PRESENT_FILTER", "Display", "Picture", "How the picture is stretched to the window", "auto",
         BEN10_CHOICES(kPictureFilter), kMenu | kGame},
        {"widescreen", "BEN10_WIDESCREEN", "Display", "Widescreen", "The game's own 16:9 mode", "0", BEN10_CHOICES(kOnOff),
         kMenu | kGame},
        {"fps60", "BEN10_60FPS", "Display", "60 FPS", "The levels at 60 fps (30 when the PC cannot keep up)", "0",
         BEN10_CHOICES(kOnOff), kMenu | kGame},
        // findings/63: the five logo movies at boot (src/overrides/skip_intro_movies.cpp).
        {"skip_intro", "BEN10_SKIP_INTRO", "Display", "Skip Intro Videos", "The logo movies at boot (next start)", "0",
         BEN10_CHOICES(kOnOff), kMenu | kGame},
        {"aspect", "BEN10_ASPECT", "Display", nullptr, nullptr, "", BEN10_NO_CHOICES, kFileOnly},
        {"window", "BEN10_WINDOW", "Display", nullptr, nullptr, "", BEN10_NO_CHOICES, kFileOnly},
        // ---- Graphics
        {"scale", "BEN10_NATIVE_SCALE", "Graphics", "Resolution", "The screen's, or a multiple of the PS2's 640x448", "1",
         BEN10_CHOICES(kScale), kMenu | kGame},
        {"antialiasing", "BEN10_NATIVE_SSAA", "Graphics", "Anti-Aliasing",
         "SMAA is light; 2x2 and 4x4 draw 4 and 16 times the pixels", "1", BEN10_CHOICES(kSsaa),
         kMenu | kGame},
        {"mip_bias", "BEN10_NATIVE_MIP_BIAS", "Graphics", "Sharp Textures", "At a higher resolution", "0", BEN10_CHOICES(kMipBias),
         kMenu | kGame},
        {"full_colour", "BEN10_NATIVE_FULL_COLOUR", "Graphics", "Full Colour", "No 16-bit dithering", "0", BEN10_CHOICES(kOnOff),
         kMenu | kGame},
        // findings/65 s.6-8: closes sub-pixel gaps between polygons above 1x
        // (no effect at 1x). Off until it is seen to work on Windows.
        {"close_gaps", "BEN10_NATIVE_CLOSE_GAPS", "Graphics", "Close Gaps",
         "No thin lines between polygons above 1x (next start)", "0", BEN10_CHOICES(kOnOff),
         kMenu | kExperimental},
        // findings/82: the game's logic keeps its rate; the renderer draws
        // pictures between its frames. Off until it is seen to work on Windows.
        {"smooth_motion", "BEN10_SMOOTH_MOTION", "Graphics", "Smooth Motion",
         "More frames than the game makes; its speed stays the same", "0", BEN10_CHOICES(kSmoothMotion),
         kMenu | kExperimental},
        // On by default (decision D22, the maintainer's choice).
        {"fast_vu_math", "BEN10_VU_FAST_MATH", "Graphics", "Fast VU Math",
         "Faster effects; may differ slightly from the PS2 (next start)", "1", BEN10_CHOICES(kOnOffDefaultOn),
         kMenu | kExperimental},
        // ---- Controls
        {"vibration", "BEN10_VIBRATION", "Controls", "Vibration", nullptr, "1", BEN10_CHOICES(kOnOffDefaultOn), kMenu | kGame},
        {"player2", "BEN10_PLAYER2", "Controls", "Second Player", "A second gamepad as player 2's controller (co-op)", "0",
         BEN10_CHOICES(kOnOff), kMenu | kGame},
        {"player1_gamepad", "BEN10_PLAYER1_GAMEPAD", "Controls", "Player 1 Pad", "In the order they were connected", "0",
         BEN10_CHOICES(kPad), kMenu | kGame},
        {"player2_gamepad", "BEN10_PLAYER2_GAMEPAD", "Controls", "Player 2 Pad", "In the order they were connected", "1",
         BEN10_CHOICES(kPad), kMenu | kGame},
        // findings/62 s.1: the cursor hides when the mouse is idle (src/input/cursor_hide.cpp).
        {"cursor_hide", "BEN10_CURSOR_HIDE_MS", "Controls", "Hide Mouse", "After 3 seconds without moving it", "3000",
         BEN10_CHOICES(kCursorHide), kMenu | kGame},
        {"players", "BEN10_PLAYERS", "Controls", nullptr, nullptr, "", BEN10_NO_CHOICES, kFileOnly},
        {"player3_gamepad", "BEN10_PLAYER3_GAMEPAD", "Controls", nullptr, nullptr, "", BEN10_NO_CHOICES, kFileOnly},
        {"player4_gamepad", "BEN10_PLAYER4_GAMEPAD", "Controls", nullptr, nullptr, "", BEN10_NO_CHOICES, kFileOnly},
        {"save_folder", "BEN10_SAVE_DIR", "Controls", nullptr, nullptr, "", BEN10_NO_CHOICES, kFileOnly},
        // ---- Experimental: performance and rendering (launcher only)
        // The native renderer is the game's (findings/51); paraLLEl-GS and
        // the CPU GS stay for comparisons.
        {"renderer", "BEN10_GS_GPU", "Performance", "Renderer", "Native is the port's; the others are for comparisons", "native",
         BEN10_CHOICES(kRenderer), kExperimental},
        {"vu1_lean", "BEN10_VU1_LEAN", "Performance", "Lean VU1 Bodies", "Exact; measured no faster (findings/56)", "0",
         BEN10_CHOICES(kOnOff), kExperimental},
        {"gs_thread", "BEN10_GS_THREAD", "Performance", "GS Thread", "The GS front end on its own thread (findings/51 s.4)", "1",
         BEN10_CHOICES(kOnOffDefaultOn), kExperimental},
        {"fps60_fallback", "BEN10_60FPS_FALLBACK", "Performance", "60 FPS Fallback",
         "Off: never drops to 30 fps (a slow PC runs in slow motion)", "1", BEN10_CHOICES(kFallback), kExperimental},
        {"presenter", "BEN10_PRESENTER", "Performance", "Presenter", "SDL 2D: for a PC where the Vulkan window misbehaves", "vulkan",
         BEN10_CHOICES(kPresenter), kExperimental},
        {"gpu_presentation", "BEN10_NATIVE_PRESENT", "Performance", "Presentation",
         "Copied back: the picture goes through the CPU (findings/37)", "auto", BEN10_CHOICES(kPresentation), kExperimental},
        {"readback", "BEN10_NATIVE_READBACK", "Performance", "Picture Readback", "Don't wait: shown one VBlank later", "sync",
         BEN10_CHOICES(kReadback), kExperimental},
        {"surface_mb", "BEN10_NATIVE_SURFACE_MB", "Performance", "Render Target Memory",
         "GPU memory for render targets (automatic: a quarter of it)", "", BEN10_CHOICES(kSurfaceMb), kExperimental},
        // Off by default and not in the menu (the maintainer's choice,
        // 2026-12-18): the PS2's two-line blend was made to hide interlace
        // flicker on a CRT; on a PC screen at a higher resolution it only
        // blurs and doubles the picture.
        {"no_flicker_blur", "BEN10_NATIVE_SHARP", "Performance", "Anti-Flicker Blend", "The PS2's two-line blend, made for CRTs",
         "1", BEN10_CHOICES(kFlicker), kExperimental},
        // ---- Experimental: diagnostics (launcher only)
        {"fps_log", "BEN10_FPS_LOG", "Diagnostics", "Frame Rate Log", "A line per second with the frame rate", "",
         BEN10_CHOICES(kOnOff), kExperimental},
        {"profile", "BEN10_PROFILE", "Diagnostics", "Profiler",
         "The game, VIF1, GS and renderer threads, into logs/profile-*.txt (Windows; slower)", "", BEN10_CHOICES(kProfile),
         kExperimental},
        // findings/82 s.6: geometry only, no pictures; at most 40 files.
        {"smooth_save", "BEN10_SMOOTH_SAVE", "Diagnostics", "Motion Capture",
         "Smooth Motion's worst moments, into logs/motion", "", BEN10_CHOICES(kSmoothSave), kExperimental},
        {"vulkan_log", "BEN10_VULKAN_LOG", "Diagnostics", "Vulkan Messages", "Every [INFO] line of the Vulkan layer in the log", "",
         BEN10_CHOICES(kOnOff), kExperimental},
        {"trace_mc", "BEN10_TRACE_MC", "Diagnostics", "Memory Card Trace", "Every memory card call in the log", "",
         BEN10_CHOICES(kOnOff), kExperimental},
        {"raw_stdout", "BEN10_RAW_STDOUT", "Diagnostics", "Raw Log", "The log as printed, without the per-level sections", "",
         BEN10_CHOICES(kOnOff), kExperimental},
    };

#undef BEN10_CHOICES
#undef BEN10_NO_CHOICES

    inline constexpr size_t kEntryCount = sizeof(kEntries) / sizeof(kEntries[0]);

    // An option's value that means "the default": its byDefault, and for an
    // option whose variable acts when merely set (byDefault ""), "0" too.
    inline bool isDefault(const Entry &e, const char *value)
    {
        const char *a = value ? value : "";
        const char *b = e.byDefault ? e.byDefault : "";
        size_t i = 0;
        while (a[i] && a[i] == b[i])
            ++i;
        if (a[i] == b[i])
            return true;
        return b[0] == '\0' && a[0] == '0' && a[1] == '\0';
    }
}
