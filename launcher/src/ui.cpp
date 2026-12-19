// ui.cpp: the launcher window's look (see ui.h).

#include "ui.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <vector>

// The fonts, built in by launcher/cmake/embed_files.cmake (assets/fonts).
extern const unsigned char kFontInterRegular[];
extern const unsigned int kFontInterRegular_size;
extern const unsigned char kFontInterSemiBold[];
extern const unsigned int kFontInterSemiBold_size;
extern const unsigned char kFontSpaceGrotesk[];
extern const unsigned int kFontSpaceGrotesk_size;

namespace ui
{
ImU32 rgb(int r, int g, int b, float a)
{
    return IM_COL32(r, g, b, int(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f)));
}
ImVec4 rgbv(int r, int g, int b, float a)
{
    return ImVec4(float(r) / 255.0f, float(g) / 255.0f, float(b) / 255.0f, a);
}

const ImVec4 kWindowBg = rgbv(11, 13, 12);
const ImVec4 kRailBg = rgbv(7, 9, 8);
const ImVec4 kCardBg = rgbv(17, 21, 19);
const ImVec4 kBorder = rgbv(31, 38, 34);
const ImVec4 kText = rgbv(232, 236, 233);
const ImVec4 kMuted = rgbv(143, 154, 148);
const ImVec4 kAccent = rgbv(kAccentR, kAccentG, kAccentB);
const ImVec4 kAmber = rgbv(232, 176, 74);
const ImVec4 kRed = rgbv(240, 108, 95);

namespace
{
// The base size of the body text, in units (scaled by the display's scale
// through style.FontScaleDpi).
constexpr float kBodySize = 15.0f;

ImFont *addBuiltIn(const unsigned char *data, unsigned int size)
{
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false; // the bytes are static: never freed
    cfg.OversampleH = 2;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(data), int(size), kBodySize, &cfg);
}
} // namespace

Fonts loadFonts(float)
{
    Fonts f;
    f.body = addBuiltIn(kFontInterRegular, kFontInterRegular_size);
#ifdef _WIN32
    // Letters Inter lacks (a folder name in Cyrillic, Greek, Japanese...)
    // from the system's font: ImGui takes a glyph from a merged font only
    // when the first one has none.
    const char *fallback = "C:\\Windows\\Fonts\\segoeui.ttf";
    if (std::filesystem::exists(fallback))
    {
        ImFontConfig cfg;
        cfg.MergeMode = true;
        ImGui::GetIO().Fonts->AddFontFromFileTTF(fallback, kBodySize, &cfg);
    }
#endif
    f.strong = addBuiltIn(kFontInterSemiBold, kFontInterSemiBold_size);
    f.title = addBuiltIn(kFontSpaceGrotesk, kFontSpaceGrotesk_size);
    return f;
}

void applyStyle(float scale)
{
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0.0f;
    s.WindowBorderSize = 0.0f;
    s.WindowPadding = ImVec2(0.0f, 0.0f);
    s.ChildRounding = 12.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameRounding = 8.0f;
    s.FrameBorderSize = 1.0f;
    s.PopupRounding = 8.0f;
    s.GrabRounding = 6.0f;
    s.ScrollbarRounding = 6.0f;
    s.ScrollbarSize = 10.0f;
    s.FramePadding = ImVec2(14.0f, 8.0f);
    s.ItemSpacing = ImVec2(10.0f, 10.0f);
    s.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    ImVec4 *c = s.Colors;
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kMuted;
    c[ImGuiCol_WindowBg] = kWindowBg;
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = kCardBg;
    c[ImGuiCol_Border] = kBorder;
    c[ImGuiCol_FrameBg] = rgbv(10, 13, 11);
    c[ImGuiCol_FrameBgHovered] = rgbv(14, 18, 16);
    c[ImGuiCol_FrameBgActive] = rgbv(14, 18, 16);
    c[ImGuiCol_Button] = rgbv(26, 32, 28);
    c[ImGuiCol_ButtonHovered] = rgbv(36, 44, 39);
    c[ImGuiCol_ButtonActive] = rgbv(22, 27, 24);
    c[ImGuiCol_Header] = rgbv(95, 216, 58, 0.14f);
    c[ImGuiCol_HeaderHovered] = rgbv(30, 37, 33);
    c[ImGuiCol_HeaderActive] = rgbv(95, 216, 58, 0.20f);
    c[ImGuiCol_CheckMark] = rgbv(7, 20, 10);
    c[ImGuiCol_CheckboxSelectedBg] = kAccent;
    c[ImGuiCol_PlotHistogram] = kAccent;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = rgbv(42, 51, 45);
    c[ImGuiCol_ScrollbarGrabHovered] = rgbv(56, 67, 60);
    c[ImGuiCol_ScrollbarGrabActive] = rgbv(66, 78, 70);
    c[ImGuiCol_TextSelectedBg] = rgbv(95, 216, 58, 0.30f);
    c[ImGuiCol_NavCursor] = kAccent;
    c[ImGuiCol_Separator] = kBorder;
    s.ScaleAllSizes(scale);
    s.FontSizeBase = kBodySize;
    s.FontScaleDpi = scale;
}

// ---- The starfield -------------------------------------------------------------

namespace
{
struct Rgb
{
    float r, g, b;
};

// "over" compositing of a colour with an alpha onto a pixel.
void over(Rgb &px, const Rgb &c, float a)
{
    px.r += (c.r - px.r) * a;
    px.g += (c.g - px.g) * a;
    px.b += (c.b - px.b) * a;
}

// A small, fixed random sequence (the same sky every time).
struct Lcg
{
    uint32_t state;
    float next()
    {
        state = state * 1664525u + 1013904223u;
        return float(state >> 8) / float(1u << 24);
    }
};

// One stop of a gradient: where (0..1), colour, alpha.
struct Stop
{
    float at;
    Rgb c;
    float a;
};

void sample(const Stop *stops, int n, float t, Rgb &c, float &a)
{
    t = std::clamp(t, 0.0f, 1.0f);
    for (int i = 0; i + 1 < n; ++i)
        if (t <= stops[i + 1].at)
        {
            const float u = (t - stops[i].at) / (stops[i + 1].at - stops[i].at);
            c = {stops[i].c.r + (stops[i + 1].c.r - stops[i].c.r) * u, stops[i].c.g + (stops[i + 1].c.g - stops[i].c.g) * u,
                 stops[i].c.b + (stops[i + 1].c.b - stops[i].c.b) * u};
            a = stops[i].a + (stops[i + 1].a - stops[i].a) * u;
            return;
        }
    c = stops[n - 1].c;
    a = stops[n - 1].a;
}
} // namespace

SDL_Texture *makeStarfield(SDL_Renderer *renderer, int w, int h)
{
    if (w <= 0 || h <= 0)
        return nullptr;
    const Rgb base{5, 10, 7};
    const Rgb accent{float(kAccentR), float(kAccentG), float(kAccentB)};
    // The haze: a green cloud up and right, a teal one low in the middle.
    const Stop green[] = {{0.0f, accent, 0.42f}, {0.5f, {14, 107, 69}, 0.18f}, {1.0f, base, 0.0f}};
    const Stop teal[] = {{0.0f, {22, 179, 154}, 0.22f}, {1.0f, base, 0.0f}};
    // Darker to the left, where the title is.
    const Stop fade[] = {{0.0f, base, 0.96f}, {0.5f, base, 0.35f}, {1.0f, base, 0.0f}};

    std::vector<Rgb> px(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const float u = (float(x) + 0.5f) / float(w), v = (float(y) + 0.5f) / float(h);
            Rgb p = base, c;
            float a;
            sample(green, 3, std::hypot((u - 0.72f) / 0.55f, (v - 0.30f) / 0.55f), c, a);
            over(p, c, a);
            sample(teal, 2, std::hypot((u - 0.35f) / 0.45f, (v - 0.85f) / 0.45f), c, a);
            over(p, c, a);
            px[size_t(y) * size_t(w) + size_t(x)] = p;
        }

    // The stars: soft dots; a few brighter ones with a faint halo. Sizes
    // follow the height (the banner is 360 units tall in the design).
    const float unit = float(h) / 360.0f;
    Lcg rng{7u};
    const Rgb star{233, 255, 224};
    for (int i = 0; i < 110; ++i)
    {
        const float sx = rng.next() * float(w), sy = rng.next() * float(h);
        const float pick = rng.next();
        const float r = std::max(0.6f, (pick < 0.5f ? 0.7f : pick < 0.85f ? 1.0f : pick < 0.96f ? 1.3f : 1.7f) * unit);
        const float alpha = 0.25f + rng.next() * 0.65f;
        const float halo = pick >= 0.96f ? r * 4.0f : 0.0f;
        const float reach = std::max(r, halo) + 1.0f;
        for (int y = std::max(0, int(sy - reach)); y <= std::min(h - 1, int(sy + reach)); ++y)
            for (int x = std::max(0, int(sx - reach)); x <= std::min(w - 1, int(sx + reach)); ++x)
            {
                const float d = std::hypot(float(x) + 0.5f - sx, float(y) + 0.5f - sy);
                float a = std::clamp(r + 0.5f - d, 0.0f, 1.0f) * alpha;
                if (halo > 0.0f && d < halo)
                    a = std::max(a, (1.0f - d / halo) * (1.0f - d / halo) * 0.22f);
                if (a > 0.0f)
                    over(px[size_t(y) * size_t(w) + size_t(x)], star, a);
            }
    }

    // The left fade, then 8-bit RGBA with a little noise (no banding in the
    // dark gradient).
    std::vector<uint8_t> out(size_t(w) * size_t(h) * 4u);
    Lcg noise{12345u};
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            Rgb p = px[size_t(y) * size_t(w) + size_t(x)], c;
            float a;
            sample(fade, 3, (float(x) + 0.5f) / float(w), c, a);
            over(p, c, a);
            const float n = noise.next() - 0.5f;
            uint8_t *o = &out[(size_t(y) * size_t(w) + size_t(x)) * 4u];
            o[0] = uint8_t(std::clamp(p.r + n, 0.0f, 255.0f));
            o[1] = uint8_t(std::clamp(p.g + n, 0.0f, 255.0f));
            o[2] = uint8_t(std::clamp(p.b + n, 0.0f, 255.0f));
            o[3] = 255;
        }
    SDL_Texture *t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t)
        return nullptr;
    SDL_UpdateTexture(t, nullptr, out.data(), w * 4);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    return t;
}

// ---- Icons ----------------------------------------------------------------------
// Drawn on a 24-unit grid centred on c, as line art.

namespace
{
ImVec2 at(ImVec2 c, float s, float x, float y) // grid (0..24) to pixels
{
    return ImVec2(c.x + (x - 12.0f) * s / 24.0f, c.y + (y - 12.0f) * s / 24.0f);
}
} // namespace

void iconHome(ImDrawList *dl, ImVec2 c, float s, ImU32 col)
{
    const float t = s / 13.0f;
    const ImVec2 roof[] = {at(c, s, 3, 11), at(c, s, 12, 3.5f), at(c, s, 21, 11)};
    dl->AddPolyline(roof, 3, col, ImDrawFlags_None, t);
    const ImVec2 body[] = {at(c, s, 5.5f, 9.5f), at(c, s, 5.5f, 20), at(c, s, 18.5f, 20), at(c, s, 18.5f, 9.5f)};
    dl->AddPolyline(body, 4, col, ImDrawFlags_None, t);
    const ImVec2 door[] = {at(c, s, 10, 20), at(c, s, 10, 14), at(c, s, 14, 14), at(c, s, 14, 20)};
    dl->AddPolyline(door, 4, col, ImDrawFlags_None, t);
}

void iconSettings(ImDrawList *dl, ImVec2 c, float s, ImU32 col)
{
    const float t = s / 13.0f;
    // Two sliders.
    dl->AddLine(at(c, s, 3, 8), at(c, s, 21, 8), col, t);
    dl->AddLine(at(c, s, 3, 16), at(c, s, 21, 16), col, t);
    const float r = s * 2.6f / 24.0f;
    const ImU32 bg = rgb(7, 9, 8);
    dl->AddCircleFilled(at(c, s, 15, 8), r, bg);
    dl->AddCircle(at(c, s, 15, 8), r, col, 0, t);
    dl->AddCircleFilled(at(c, s, 9, 16), r, bg);
    dl->AddCircle(at(c, s, 9, 16), r, col, 0, t);
}

void iconBug(ImDrawList *dl, ImVec2 c, float s, ImU32 col)
{
    const float t = s / 13.0f;
    dl->AddEllipse(at(c, s, 12, 14), ImVec2(s * 5.0f / 24.0f, s * 6.5f / 24.0f), col, 0.0f, 0, t);
    dl->AddLine(at(c, s, 12, 9), at(c, s, 12, 20), col, t);
    // Head and antennae.
    dl->AddLine(at(c, s, 9.5f, 7.5f), at(c, s, 8, 4.5f), col, t);
    dl->AddLine(at(c, s, 14.5f, 7.5f), at(c, s, 16, 4.5f), col, t);
    // Legs.
    for (float y : {11.0f, 15.0f, 19.0f})
    {
        const float dy = y == 11.0f ? -1.5f : y == 19.0f ? 1.5f : 0.0f;
        dl->AddLine(at(c, s, 7, y), at(c, s, 3.5f, y + dy), col, t);
        dl->AddLine(at(c, s, 17, y), at(c, s, 20.5f, y + dy), col, t);
    }
}

void iconControls(ImDrawList *dl, ImVec2 c, float s, ImU32 col)
{
    const float t = s / 13.0f;
    // The body: a rounded bar with two grips.
    const ImVec2 body[] = {at(c, s, 6, 7),   at(c, s, 18, 7),  at(c, s, 21, 10), at(c, s, 22.5f, 17), at(c, s, 20, 19.5f),
                           at(c, s, 16, 16), at(c, s, 8, 16),  at(c, s, 4, 19.5f), at(c, s, 1.5f, 17), at(c, s, 3, 10)};
    dl->AddPolyline(body, 10, col, ImDrawFlags_Closed, t);
    // A D-pad on the left, two buttons on the right.
    dl->AddLine(at(c, s, 5.5f, 11.5f), at(c, s, 9.5f, 11.5f), col, t);
    dl->AddLine(at(c, s, 7.5f, 9.5f), at(c, s, 7.5f, 13.5f), col, t);
    dl->AddCircleFilled(at(c, s, 16, 10.5f), s * 1.2f / 24.0f, col);
    dl->AddCircleFilled(at(c, s, 18.5f, 13), s * 1.2f / 24.0f, col);
}

void iconPlay(ImDrawList *dl, ImVec2 c, float s, ImU32 col)
{
    dl->AddTriangleFilled(at(c, s, 6, 3), at(c, s, 21, 12), at(c, s, 6, 21), col);
}

// ---- Widgets ----------------------------------------------------------------------

bool railButton(const char *id, const char *tooltip, bool selected, float size,
                void (*icon)(ImDrawList *, ImVec2, float, ImU32))
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float round = size * 0.22f;
    if (selected)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), rgb(kAccentR, kAccentG, kAccentB, 0.14f), round);
    else if (hovered)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), rgb(21, 26, 23), round);
    const ImU32 col = selected ? ImGui::GetColorU32(kAccent) : hovered ? ImGui::GetColorU32(kText) : ImGui::GetColorU32(kMuted);
    icon(dl, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.46f, col);
    if (hovered && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

bool primaryButton(const char *label, ImVec2 size, bool enabled, bool withTriangle, const Fonts &f)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(label, size);
    ImGui::EndDisabled();
    const bool hovered = enabled && ImGui::IsItemHovered();
    const bool held = enabled && ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImU32 bg = !enabled ? rgb(34, 46, 36) : held ? rgb(79, 194, 44) : hovered ? rgb(116, 230, 78) : rgb(kAccentR, kAccentG, kAccentB);
    const ImU32 fg = enabled ? rgb(7, 20, 10) : ImGui::GetColorU32(kMuted);
    const float round = size.y * 0.17f;
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, round);
    if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    ImGui::PushFont(f.title, 19.0f);
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const float tri = withTriangle ? ImGui::GetFontSize() * 0.72f : 0.0f;
    const float gap = withTriangle ? ImGui::GetFontSize() * 0.55f : 0.0f;
    const float x = p.x + (size.x - (tri + gap + ts.x)) * 0.5f;
    const float y = p.y + (size.y - ts.y) * 0.5f;
    if (withTriangle)
        iconPlay(dl, ImVec2(x + tri * 0.5f, p.y + size.y * 0.5f), tri, fg);
    dl->AddText(ImVec2(x + tri + gap, y), fg, label);
    ImGui::PopFont();
    return pressed && enabled;
}

bool button(const char *label, bool enabled, float width)
{
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::Button(label, ImVec2(width, 0.0f));
    ImGui::EndDisabled();
    if (enabled && ImGui::IsItemHovered())
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

bool segmented(const char *id, int &value, const char *const *labels, int count, bool enabled)
{
    ImGui::PushID(id);
    const ImGuiStyle &st = ImGui::GetStyle();
    const float pad = 4.0f * st.FontScaleDpi;
    float w = 0.0f;
    for (int i = 0; i < count; ++i)
        w = std::max(w, ImGui::CalcTextSize(labels[i]).x + st.FramePadding.x * 2.0f);
    const float h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 end(p.x + w * float(count) + pad * 2.0f, p.y + h + pad * 2.0f);
    dl->AddRectFilled(p, end, rgb(10, 13, 11), st.FrameRounding + pad);
    dl->AddRect(p, end, ImGui::GetColorU32(kBorder), st.FrameRounding + pad);
    bool changed = false;
    ImGui::BeginDisabled(!enabled);
    for (int i = 0; i < count; ++i)
    {
        const ImVec2 q(p.x + pad + w * float(i), p.y + pad);
        ImGui::SetCursorScreenPos(q);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(w, h)) && value != i)
        {
            value = i;
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (value == i)
            dl->AddRectFilled(q, ImVec2(q.x + w, q.y + h), rgb(kAccentR, kAccentG, kAccentB), st.FrameRounding);
        else if (hovered && enabled)
            dl->AddRectFilled(q, ImVec2(q.x + w, q.y + h), rgb(26, 32, 28), st.FrameRounding);
        const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
        const ImU32 fg = value == i ? rgb(7, 20, 10) : ImGui::GetColorU32(enabled ? kText : kMuted);
        dl->AddText(ImVec2(q.x + (w - ts.x) * 0.5f, q.y + (h - ts.y) * 0.5f), fg, labels[i]);
    }
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(end.x - p.x, end.y - p.y));
    ImGui::PopID();
    return changed;
}

void beginCard(const char *id, ImVec2 size, float scale, bool scroll)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, kBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f * scale, 18.0f * scale));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                      scroll ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void endCard()
{
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

void cardLabel(const char *text, const Fonts &f)
{
    ImGui::PushFont(f.strong, 12.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void mutedText(const std::string &text)
{
    colouredText(kMuted, text);
}

void colouredText(const ImVec4 &col, const std::string &text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}
} // namespace ui
