// controls_page.cpp: the launcher's Controls page (see controls_page.h).

#include "controls_page.h"

#include "process.h" // pathFromUtf8

#include "../../src/input/controls.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace launcher
{
namespace
{
namespace fs = std::filesystem;
using ben10::controls::kControlCount;
using ben10::controls::kControls;

std::string lower(std::string s)
{
    for (char &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s)
{
    const size_t a = s.find_first_not_of(" \t\r\n");
    const size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// "X, Space" -> {"X", "Space"}; "none" -> {}.
std::vector<std::string> splitList(const std::string &value)
{
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= value.size())
    {
        size_t end = value.find(',', start);
        if (end == std::string::npos)
            end = value.size();
        const std::string item = trim(value.substr(start, end - start));
        if (!item.empty() && lower(item) != "none")
            out.push_back(item);
        start = end + 1;
    }
    return out;
}

std::string joinList(const std::vector<std::string> &items)
{
    if (items.empty())
        return "none";
    std::string out;
    for (const std::string &i : items)
        out += (out.empty() ? "" : ", ") + i;
    return out;
}

bool sameList(const std::vector<std::string> &a, const std::vector<std::string> &b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i]))
            return false;
    return true;
}

// SDL's gamepad names as the page shows them (Xbox names, then the
// PlayStation ones, the game's).
std::string padLabel(const std::string &name)
{
    static const struct
    {
        const char *name;
        const char *label;
    } kLabels[] = {
        {"a", "A / Cross"},
        {"b", "B / Circle"},
        {"x", "X / Square"},
        {"y", "Y / Triangle"},
        {"dpup", "D-pad up"},
        {"dpdown", "D-pad down"},
        {"dpleft", "D-pad left"},
        {"dpright", "D-pad right"},
        {"leftshoulder", "LB / L1"},
        {"rightshoulder", "RB / R1"},
        {"lefttrigger", "LT / L2"},
        {"righttrigger", "RT / R2"},
        {"back", "Back / Select"},
        {"start", "Start"},
        {"guide", "Guide"},
        {"leftstick", "Left stick click"},
        {"rightstick", "Right stick click"},
    };
    const std::string l = lower(name);
    for (const auto &x : kLabels)
        if (l == x.name)
            return x.label;
    return name;
}

// The gamepad buttons the game knows (players.cpp's gamepadButtonOf).
bool gameKnowsPadName(const std::string &name)
{
    static const char *const kKnown[] = {"a",           "b",          "x",           "y",       "dpup",
                                         "dpdown",      "dpleft",     "dpright",     "leftshoulder", "rightshoulder",
                                         "lefttrigger", "righttrigger", "back",      "start",   "guide",
                                         "leftstick",   "rightstick"};
    const std::string l = lower(name);
    for (const char *k : kKnown)
        if (l == k)
            return true;
    return false;
}

std::string shown(const std::vector<std::string> &items, bool pad)
{
    if (items.empty())
        return "-";
    std::string out;
    for (const std::string &i : items)
        out += (out.empty() ? "" : "  /  ") + (pad ? padLabel(i) : i);
    return out;
}

// "name = value" -> name (lower case), "" for a comment or another line.
std::string lineKey(const std::string &line)
{
    const std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';')
        return {};
    const size_t eq = t.find('=');
    return eq == std::string::npos ? std::string() : lower(trim(t.substr(0, eq)));
}
} // namespace

void ControlsPage::open(const std::string &settingsFile)
{
    if (settingsFile != m_file || m_rows.empty())
    {
        m_file = settingsFile;
        load();
        m_status.clear();
    }
    m_listen = Listen::None;
    m_pendingSet = false;
}

void ControlsPage::load()
{
    m_rows.assign(kControlCount, Row{});
    for (size_t i = 0; i < kControlCount; ++i)
    {
        m_rows[i].keys = splitList(kControls[i].keys);
        m_rows[i].pad = splitList(kControls[i].pad);
    }
    std::ifstream in(pathFromUtf8(m_file), std::ios::binary);
    std::string line;
    while (std::getline(in, line))
    {
        const std::string key = lineKey(line);
        if (key.empty())
            continue;
        const std::string value = trim(line.substr(line.find('=') + 1));
        if (value.empty())
            continue; // empty: the default (as the game reads it)
        for (size_t i = 0; i < kControlCount; ++i)
        {
            if (key == kControls[i].keyName || key == lower(kControls[i].keyVar))
                m_rows[i].keys = splitList(value);
            if (key == kControls[i].padName || key == lower(kControls[i].padVar))
                m_rows[i].pad = splitList(value);
        }
    }
}

bool ControlsPage::save(bool (*ensureFile)(void *), void *ensureContext)
{
    if (ensureFile)
        ensureFile(ensureContext);
    // The lines wanted: one per binding that is not the default.
    std::vector<std::pair<std::string, std::string>> wanted; // name (lower), line
    for (size_t i = 0; i < kControlCount; ++i)
    {
        const ben10::controls::Control &c = kControls[i];
        if (!sameList(m_rows[i].keys, splitList(c.keys)))
            wanted.push_back({c.keyName, std::string(c.keyName) + " = " + joinList(m_rows[i].keys)});
        if (!sameList(m_rows[i].pad, splitList(c.pad)))
            wanted.push_back({c.padName, std::string(c.padName) + " = " + joinList(m_rows[i].pad)});
    }
    const auto isControlKey = [](const std::string &key) {
        for (size_t i = 0; i < kControlCount; ++i)
            if (key == kControls[i].keyName || key == kControls[i].padName || key == lower(kControls[i].keyVar) ||
                key == lower(kControls[i].padVar))
                return true;
        return false;
    };

    std::vector<std::string> lines;
    {
        std::ifstream in(pathFromUtf8(m_file), std::ios::binary);
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            lines.push_back(line);
        }
    }
    // Lines of bindings: replaced in place by the wanted one, or dropped
    // (back to the default, or a second line for the same binding).
    std::vector<std::string> out;
    std::vector<bool> written(wanted.size(), false);
    bool header = false;
    for (const std::string &line : lines)
    {
        if (trim(line) == "# Controls: set in the launcher's Controls page.")
            header = true;
        std::string key = lineKey(line);
        if (key.empty() || !isControlKey(key))
        {
            out.push_back(line);
            continue;
        }
        // BEN10_KEY_CROSS = ... counts as key_cross.
        for (size_t i = 0; i < kControlCount; ++i)
        {
            if (key == lower(kControls[i].keyVar))
                key = kControls[i].keyName;
            if (key == lower(kControls[i].padVar))
                key = kControls[i].padName;
        }
        for (size_t w = 0; w < wanted.size(); ++w)
            if (wanted[w].first == key && !written[w])
            {
                out.push_back(wanted[w].second);
                written[w] = true;
            }
    }
    bool more = false;
    for (bool w : written)
        more = more || !w;
    if (more)
    {
        if (!header)
        {
            if (!out.empty() && !trim(out.back()).empty())
                out.push_back("");
            out.push_back("# Controls: set in the launcher's Controls page.");
            out.push_back("# key_<input> = keys (player 1); pad_<input> = gamepad buttons; none = nothing.");
        }
        for (size_t w = 0; w < wanted.size(); ++w)
            if (!written[w])
                out.push_back(wanted[w].second);
    }

    // Written next to the file, then put in its place.
    const fs::path target = pathFromUtf8(m_file);
    fs::path temporary = target;
    temporary += ".new";
    {
        std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
        for (const std::string &l : out)
            f << l << "\n";
        if (!f)
        {
            m_status = "Could not write " + m_file + ".";
            m_statusError = true;
            return false;
        }
    }
    std::error_code ec;
    fs::rename(temporary, target, ec);
    if (ec)
    {
        m_status = "Could not save " + m_file + ": " + ec.message() + ".";
        m_statusError = true;
        fs::remove(temporary, ec);
        return false;
    }
    return true;
}

bool ControlsPage::handleEvent(const SDL_Event &e)
{
    switch (e.type)
    {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (SDL_Gamepad *g = SDL_OpenGamepad(e.gdevice.which))
            m_gamepads.push_back(g);
        return false;
    case SDL_EVENT_GAMEPAD_REMOVED:
        for (size_t i = 0; i < m_gamepads.size(); ++i)
            if (SDL_GetGamepadID(m_gamepads[i]) == e.gdevice.which)
            {
                SDL_CloseGamepad(m_gamepads[i]);
                m_gamepads.erase(m_gamepads.begin() + long(i));
                break;
            }
        return false;
    case SDL_EVENT_KEY_DOWN:
        if (m_listen != Listen::Key || e.key.repeat)
            return m_listen == Listen::Key;
        if (const char *name = SDL_GetScancodeName(e.key.scancode); name && *name)
        {
            m_pending = name;
            m_pendingSet = true;
        }
        return true;
    case SDL_EVENT_KEY_UP:
        return m_listen == Listen::Key;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (m_listen != Listen::Pad)
            return false;
        if (const char *name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(e.gbutton.button));
            name && gameKnowsPadName(name))
        {
            m_pending = name;
            m_pendingSet = true;
        }
        return true;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        // The triggers are axes; past half way they bind as buttons.
        if (m_listen == Listen::Pad && e.gaxis.value > 16000 &&
            (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))
        {
            m_pending = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? "lefttrigger" : "righttrigger";
            m_pendingSet = true;
            return true;
        }
        return false;
    default:
        return false;
    }
}

void ControlsPage::closeGamepads()
{
    for (SDL_Gamepad *g : m_gamepads)
        SDL_CloseGamepad(g);
    m_gamepads.clear();
}

void ControlsPage::bind(const std::string &name)
{
    Row &row = m_rows[m_listenRow];
    std::vector<std::string> &list = m_listen == Listen::Key ? row.keys : row.pad;
    list.clear();
    if (!name.empty())
        list.push_back(name);
    // Say when the same key or button is on another input too (allowed:
    // it presses both).
    std::string others;
    if (!name.empty())
        for (size_t i = 0; i < kControlCount; ++i)
        {
            if (i == m_listenRow)
                continue;
            const std::vector<std::string> &o = m_listen == Listen::Key ? m_rows[i].keys : m_rows[i].pad;
            for (const std::string &x : o)
                if (lower(x) == lower(name))
                    others += (others.empty() ? "" : ", ") + std::string(kControls[i].label);
        }
    const std::string what = m_listen == Listen::Key ? name : padLabel(name);
    m_status = name.empty() ? std::string(kControls[m_listenRow].label) + ": nothing bound."
                            : std::string(kControls[m_listenRow].label) + ": " + what + "." +
                                  (others.empty() ? std::string() : " " + what + " is also on " + others + ".");
    m_statusError = false;
    m_listen = Listen::None;
}

void ControlsPage::draw(const ui::Fonts &fonts, float k, bool gameRunning, bool (*ensureFile)(void *),
                        void *ensureContext)
{
    const auto u = [k](float v) { return v * k; };
    if (m_rows.empty())
        load();
    if (m_pendingSet && m_listen != Listen::None)
    {
        m_pendingSet = false;
        bind(m_pending);
        save(ensureFile, ensureContext);
    }

    ImGui::PushFont(fonts.title, 30.0f);
    ImGui::TextUnformatted("Controls");
    ImGui::PopFont();
    ui::mutedText(std::string("Click a key or a button, then press the new one. The keyboard is player 1's; the "
                              "gamepad buttons are every player's. Saved in ben10_poe.ini, used the next time the "
                              "game starts.") +
                  (gameRunning ? " The game is running: close it and start it again to use the changes." : ""));
    std::string pads;
    for (SDL_Gamepad *g : m_gamepads)
        pads += (pads.empty() ? "" : ", ") + std::string(SDL_GetGamepadName(g) ? SDL_GetGamepadName(g) : "gamepad");
    ImGui::PushFont(nullptr, 13.5f);
    ui::colouredText(pads.empty() ? ui::kMuted : ui::kAccent,
                     pads.empty() ? "No gamepad connected: connect one to bind its buttons." : "Gamepad: " + pads);
    ImGui::PopFont();

    // Waiting for a key or a button: what to press, and the ways out.
    const float footer = ImGui::GetFrameHeightWithSpacing() + u(8.0f);
    if (m_listen != Listen::None)
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = ImGui::GetFrameHeight() + u(20.0f);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ui::rgb(ui::kAccentR, ui::kAccentG, ui::kAccentB, 0.10f), u(10.0f));
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), ui::rgb(ui::kAccentR, ui::kAccentG, ui::kAccentB, 0.45f), u(10.0f));
        ImGui::SetCursorScreenPos(ImVec2(p.x + u(16.0f), p.y + u(10.0f)));
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(fonts.strong, 0.0f);
        const std::string ask = std::string(m_listen == Listen::Key ? "Press a key for " : "Press a gamepad button for ") +
                                kControls[m_listenRow].label + "...";
        ImGui::TextUnformatted(ask.c_str());
        ImGui::PopFont();
        const char *none = m_listen == Listen::Key ? "No key" : "No button";
        const float bw = u(110.0f);
        ImGui::SameLine(p.x + w - bw * 2.0f - u(16.0f) - ImGui::GetStyle().ItemSpacing.x - ImGui::GetWindowPos().x);
        if (ui::button(none, true, bw))
        {
            bind("");
            save(ensureFile, ensureContext);
        }
        ImGui::SameLine();
        if (ui::button("Cancel", true, bw))
            m_listen = Listen::None;
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + u(8.0f)));
    }

    // The table: input, keyboard, gamepad.
    ui::beginCard("##controls", ImVec2(0, -footer), k, true);
    const float labelW = u(200.0f);
    const float colW = (ImGui::GetContentRegionAvail().x - labelW - ImGui::GetStyle().ItemSpacing.x * 2.0f) * 0.5f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + labelW + ImGui::GetStyle().ItemSpacing.x);
    ui::cardLabel("KEYBOARD (PLAYER 1)", fonts);
    ImGui::SameLine(ImGui::GetStyle().WindowPadding.x + labelW + colW + ImGui::GetStyle().ItemSpacing.x * 2.0f);
    ui::cardLabel("GAMEPAD", fonts);
    for (size_t i = 0; i < kControlCount; ++i)
    {
        const ben10::controls::Control &c = kControls[i];
        if (i == 16) // the sticks after the buttons
        {
            ImGui::Dummy(ImVec2(0, u(4.0f)));
            ui::cardLabel("STICKS (KEYS GIVE FULL TILT; A GAMEPAD'S STICKS STAY ITS STICKS)", fonts);
        }
        ImGui::PushID(int(i));
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(fonts.strong, 0.0f);
        ImGui::TextUnformatted(c.label);
        ImGui::PopFont();
        ImGui::SameLine(ImGui::GetStyle().WindowPadding.x + labelW + ImGui::GetStyle().ItemSpacing.x);
        const bool listeningKey = m_listen == Listen::Key && m_listenRow == i;
        const bool listeningPad = m_listen == Listen::Pad && m_listenRow == i;
        if (listeningKey || listeningPad)
            ImGui::PushStyleColor(ImGuiCol_Border, ui::kAccent);
        const std::string keyText = listeningKey ? "Press a key..." : shown(m_rows[i].keys, false);
        if (ImGui::Button((keyText + "##key").c_str(), ImVec2(colW, 0)))
        {
            m_listen = Listen::Key;
            m_listenRow = i;
            m_pendingSet = false;
        }
        ImGui::SameLine();
        const std::string padText = listeningPad ? "Press a button..." : shown(m_rows[i].pad, true);
        if (ImGui::Button((padText + "##pad").c_str(), ImVec2(colW, 0)))
        {
            m_listen = Listen::Pad;
            m_listenRow = i;
            m_pendingSet = false;
        }
        if (listeningKey || listeningPad)
            ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ui::endCard();

    // Reset, and what the last change did.
    if (ui::button("Reset all to defaults"))
    {
        for (size_t i = 0; i < kControlCount; ++i)
        {
            m_rows[i].keys = splitList(kControls[i].keys);
            m_rows[i].pad = splitList(kControls[i].pad);
        }
        m_listen = Listen::None;
        if (save(ensureFile, ensureContext))
        {
            m_status = "Every input is back to its default key and button.";
            m_statusError = false;
        }
    }
    if (!m_status.empty())
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(m_statusError ? ui::kRed : ui::kMuted, "%s", m_status.c_str());
    }
}
} // namespace launcher
