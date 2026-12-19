// settings_page.cpp: the "Game" and "Experimental" tabs of Settings (see settings_page.h).

#include "settings_page.h"

#include "process.h" // pathFromUtf8

#include "../../src/settings/option_table.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

namespace launcher
{
namespace
{
namespace fs = std::filesystem;
using ben10::option_table::Entry;
using ben10::option_table::kEntries;

const char *const kHeader = "# Set in the launcher's Settings page.";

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

// "name = value" -> the option's short name (lower case), or "" for a
// comment, a blank line or a name no option has. A variable's own name
// (BEN10_VSYNC = 0) counts as the option's.
std::string optionKeyOf(const std::string &line, std::string *value = nullptr)
{
    const std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';')
        return {};
    const size_t eq = t.find('=');
    if (eq == std::string::npos)
        return {};
    const std::string name = lower(trim(t.substr(0, eq)));
    for (const Entry &e : kEntries)
        if (name == e.key || (e.variable && name == lower(e.variable)))
        {
            if (value)
                *value = trim(t.substr(eq + 1));
            return e.key;
        }
    return {};
}

long long writeTime(const std::string &file)
{
    std::error_code ec;
    const auto t = fs::last_write_time(pathFromUtf8(file), ec);
    return ec ? -1 : static_cast<long long>(t.time_since_epoch().count());
}

// The heading an option goes under in a tab: in Experimental, the game's
// own sections (Fast VU Math is in its Graphics menu) count as Performance.
const char *headingOf(const Entry &e, bool experimental)
{
    if (experimental && std::strcmp(e.section, "Performance") != 0 && std::strcmp(e.section, "Diagnostics") != 0)
        return "Performance";
    return e.section;
}

std::string choiceLabel(const Entry &e, const std::string &value)
{
    for (size_t i = 0; i < e.choiceCount; ++i)
        if (value == e.choices[i].value)
            return e.choices[i].label;
    return value.empty() ? std::string("Default") : "Custom: " + value;
}
} // namespace

void SettingsPage::open(const std::string &settingsFile)
{
    if (settingsFile != m_file)
    {
        m_file = settingsFile;
        m_status.clear();
    }
    m_stamp = -2; // read at the next draw
}

void SettingsPage::load()
{
    m_values.clear();
    m_stamp = writeTime(m_file);
    std::ifstream in(pathFromUtf8(m_file), std::ios::binary);
    std::string line;
    while (std::getline(in, line))
    {
        std::string value;
        const std::string key = optionKeyOf(line, &value);
        if (!key.empty() && !value.empty())
            m_values[key] = value; // the last line wins, as in the game's parser
    }
}

bool SettingsPage::write(const char *key, const char *variable, const std::string &value, bool isDefault,
                         bool (*ensureFile)(void *), void *ensureContext)
{
    if (ensureFile)
        ensureFile(ensureContext);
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
    // The option's lines: the first one becomes the new value (or goes,
    // back to the default); any other goes.
    std::vector<std::string> out;
    bool written = false;
    bool header = false;
    for (const std::string &line : lines)
    {
        if (trim(line) == kHeader)
            header = true;
        if (optionKeyOf(line) == key)
        {
            if (!isDefault && !written)
                out.push_back(std::string(key) + " = " + value);
            written = written || !isDefault;
            continue;
        }
        out.push_back(line);
    }
    if (!isDefault && !written)
    {
        if (!header)
        {
            if (!out.empty() && !trim(out.back()).empty())
                out.push_back("");
            out.push_back(kHeader);
        }
        out.push_back(std::string(key) + " = " + value);
    }
    (void)variable;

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
    load();
    return true;
}

void SettingsPage::draw(unsigned tab, const ui::Fonts &fonts, float k, bool gameRunning, bool (*ensureFile)(void *),
                        void *ensureContext)
{
    const auto u = [k](float v) { return v * k; };
    if (m_stamp == -2 || writeTime(m_file) != m_stamp)
        load();

    const bool experimental = tab == ben10::option_table::kExperimental;
    if (experimental)
    {
        // What these are, before the list.
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = ImGui::GetTextLineHeight() * 2.0f + u(24.0f);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ui::rgb(232, 176, 74, 0.08f), u(10.0f));
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), ui::rgb(232, 176, 74, 0.45f), u(10.0f));
        ImGui::SetCursorScreenPos(ImVec2(p.x + u(18.0f), p.y + u(12.0f)));
        ImGui::PushTextWrapPos(p.x + w - u(18.0f) - ImGui::GetWindowPos().x);
        ImGui::PushFont(fonts.strong, 0.0f);
        ImGui::TextColored(ui::kAmber, "For testing and bug reports.");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextUnformatted("These can make the game slower, look different or stop it from starting. The "
                               "defaults are the tested ones; Reset puts them all back.");
        ImGui::PopTextWrapPos();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + u(12.0f)));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
    if (gameRunning)
        ui::colouredText(ui::kAmber, "The game is running: close it to change these (its own PC Settings menu saves "
                                     "over this file while it runs).");

    // The sections of this tab, in the table's order.
    std::vector<const char *> sections;
    for (const Entry &e : kEntries)
        if ((e.where & tab) && e.label &&
            std::find_if(sections.begin(), sections.end(),
                         [&](const char *s) { return std::strcmp(s, headingOf(e, experimental)) == 0; }) == sections.end())
            sections.push_back(headingOf(e, experimental));

    const float footer = ImGui::GetFrameHeightWithSpacing() + u(8.0f);
    ui::beginCard(experimental ? "##experimental" : "##game", ImVec2(0, -footer), k, true);
    ImGui::BeginDisabled(gameRunning);
    const float controlW = std::min(u(340.0f), ImGui::GetContentRegionAvail().x * 0.45f);
    bool firstSection = true;
    for (const char *section : sections)
    {
        if (!firstSection)
            ImGui::Dummy(ImVec2(0, u(8.0f)));
        firstSection = false;
        std::string heading = section;
        for (char &c : heading)
            c = char(std::toupper(static_cast<unsigned char>(c)));
        ui::cardLabel(heading.c_str(), fonts);
        for (const Entry &e : kEntries)
        {
            if (!(e.where & tab) || !e.label || std::strcmp(headingOf(e, experimental), section) != 0)
                continue;
            ImGui::PushID(e.key);
            const auto it = m_values.find(e.key);
            const std::string current = it != m_values.end() ? it->second : std::string(e.byDefault);
            const float rowY = ImGui::GetCursorPosY();

            // Label and help on the left.
            ImGui::PushFont(fonts.strong, 0.0f);
            ImGui::TextUnformatted(e.label);
            ImGui::PopFont();
            std::string help = e.help ? e.help : "";
            std::string def = choiceLabel(e, e.byDefault);
            if (def == "Default")
                def = "Off"; // a flag that acts when set: unset is off
            help += (help.empty() ? "" : ". ") + std::string("Default: ") + def;
            ImGui::PushFont(nullptr, 13.0f);
            ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x - controlW - u(24.0f));
            ImGui::TextColored(ui::kMuted, "%s", help.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            const float endY = ImGui::GetCursorPosY();

            // The control on the right: side by side for up to three
            // choices, a list for more.
            ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionMax().x - controlW, rowY + u(2.0f)));
            int index = -1;
            for (size_t i = 0; i < e.choiceCount; ++i)
                if (current == e.choices[i].value || (current.empty() && std::strcmp(e.choices[i].value, "0") == 0 &&
                                                      std::strlen(e.byDefault) == 0))
                    index = int(i);
            std::string chosen;
            bool changed = false;
            if (e.choiceCount <= 3 && index >= 0)
            {
                std::vector<const char *> labels;
                for (size_t i = 0; i < e.choiceCount; ++i)
                    labels.push_back(e.choices[i].label);
                int value = index;
                if (ui::segmented("##seg", value, labels.data(), int(labels.size()), !gameRunning))
                {
                    chosen = e.choices[size_t(value)].value;
                    changed = true;
                }
            }
            else
            {
                ImGui::SetNextItemWidth(controlW);
                if (ImGui::BeginCombo("##combo", choiceLabel(e, current).c_str()))
                {
                    for (size_t i = 0; i < e.choiceCount; ++i)
                        if (ImGui::Selectable(e.choices[i].label, int(i) == index))
                        {
                            chosen = e.choices[i].value;
                            changed = true;
                        }
                    ImGui::EndCombo();
                }
            }
            if (changed)
            {
                const bool isDefault = ben10::option_table::isDefault(e, chosen.c_str());
                if (write(e.key, e.variable, chosen, isDefault, ensureFile, ensureContext))
                {
                    m_status = std::string(e.label) + ": " + choiceLabel(e, chosen) + ". Used the next time the game starts.";
                    m_statusError = false;
                }
            }
            ImGui::SetCursorPosY(std::max(endY, ImGui::GetCursorPosY()) + u(6.0f));
            ImGui::Dummy(ImVec2(0.0f, 0.0f)); // the cursor move counts for the card's height
            ImGui::PopID();
        }
    }
    ImGui::EndDisabled();
    ui::endCard();

    // Reset this tab, and what the last change did.
    if (ui::button(experimental ? "Reset experimental options" : "Reset these to defaults", !gameRunning))
    {
        bool ok = true;
        for (const Entry &e : kEntries)
            if ((e.where & tab) && e.label && m_values.count(e.key))
                ok = write(e.key, e.variable, "", true, ensureFile, ensureContext) && ok;
        if (ok)
        {
            m_status = "Back to the defaults. Used the next time the game starts.";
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
