// ui.h: the launcher window's look (decision D20): colours, fonts, the
// banner's starfield, the side rail's icons and a few widgets drawn on Dear
// ImGui. main.cpp lays the pages out with them; this file holds no setup
// logic.
//
// Everything here is the project's own: the fonts are free fonts built into
// the executable (assets/fonts, credited in CREDITS.md), the starfield is
// computed at run time from a fixed seed and the icons are a few lines each.
// No logo and no art from the game.

#pragma once

#include <imgui.h>

#include <string>

struct SDL_Renderer;
struct SDL_Texture;

namespace ui
{
// ---- Colours ----------------------------------------------------------------
// One dark palette, green accent (the design kept in the design canvas,
// "option B: side rail").
ImU32 rgb(int r, int g, int b, float a = 1.0f);
ImVec4 rgbv(int r, int g, int b, float a = 1.0f);

constexpr int kAccentR = 95, kAccentG = 216, kAccentB = 58; // #5fd83a
extern const ImVec4 kWindowBg; // #0b0d0c
extern const ImVec4 kRailBg;   // #070908
extern const ImVec4 kCardBg;   // #111513
extern const ImVec4 kBorder;   // #1f2622
extern const ImVec4 kText;     // #e8ece9
extern const ImVec4 kMuted;    // #8f9a94
extern const ImVec4 kAccent;   // #5fd83a
extern const ImVec4 kAmber;    // #e8b04a
extern const ImVec4 kRed;      // #f06c5f

// ---- Fonts ------------------------------------------------------------------
struct Fonts
{
    ImFont *body = nullptr;  // Inter Regular (+ Segoe UI for other scripts)
    ImFont *strong = nullptr; // Inter SemiBold
    ImFont *title = nullptr; // Space Grotesk Bold
};
// Loads the built-in fonts; `scale` is the display's content scale (the
// layout is in units of 1/96 inch, scaled by it).
Fonts loadFonts(float scale);
// The dark style with the palette above.
void applyStyle(float scale);

// ---- The banner's starfield ---------------------------------------------------
// A texture of `w` x `h` pixels: a dark sky, a green and a teal haze, about
// 250 stars per million pixels and a darker left side for the title. The same
// picture at every size (fixed seed, positions in 0..1 of the size).
SDL_Texture *makeStarfield(SDL_Renderer *renderer, int w, int h);

// ---- Icons (drawn, centred on `c`, `s` = the icon's size in pixels) -----------
void iconHome(ImDrawList *dl, ImVec2 c, float s, ImU32 col);
void iconSettings(ImDrawList *dl, ImVec2 c, float s, ImU32 col);
void iconBug(ImDrawList *dl, ImVec2 c, float s, ImU32 col);
void iconControls(ImDrawList *dl, ImVec2 c, float s, ImU32 col); // a gamepad
void iconPlay(ImDrawList *dl, ImVec2 c, float s, ImU32 col);

// ---- Widgets ------------------------------------------------------------------
// A button of the rail: an icon, a tooltip, highlighted when `selected`.
bool railButton(const char *id, const char *tooltip, bool selected, float size,
                void (*icon)(ImDrawList *, ImVec2, float, ImU32));
// The big green button (PLAY, INSTALL): `label` in the title font with a
// play triangle when `withTriangle`.
bool primaryButton(const char *label, ImVec2 size, bool enabled, bool withTriangle, const Fonts &f);
// The grey buttons; `width` 0 = fits the label.
bool button(const char *label, bool enabled = true, float width = 0.0f);
// Two or more choices side by side; returns true when `value` changed.
bool segmented(const char *id, int &value, const char *const *labels, int count, bool enabled);

// A card: a rounded panel with a border. Content inside is laid out as in any
// ImGui child window; end it with endCard().
void beginCard(const char *id, ImVec2 size, float scale, bool scroll = false);
void endCard();
// A card's small upper-case heading ("LAST SESSION").
void cardLabel(const char *text, const Fonts &f);
// Text in the muted colour, wrapped.
void mutedText(const std::string &text);
void colouredText(const ImVec4 &col, const std::string &text);
} // namespace ui
