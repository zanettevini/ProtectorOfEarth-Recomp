// main.cpp: the launcher's window (decision D20).
//
// Protector of Earth Recomp is built on the player's own machine from their
// own disc: no release carries the game's code. This window walks a player
// through it (choose the disc image, install the build tools, download and
// build the source) and then starts the game, updates it, opens its saves and
// logs and sends bug reports. The work itself is in setup.cpp, on a worker
// thread; this file only draws (SDL3's 2D renderer and Dear ImGui) and
// forwards clicks.
//
// The window (the design canvas's "option B"): a side rail on the left with
// three pages, Home, Settings and Report a bug. Home has a banner (a starfield
// computed at run time, ui.cpp), the PLAY button (INSTALL before the game is
// built) with the version and the running task beside it, and three cards:
// this version, the last session, the folders. Before the install the cards
// are the setup steps and the install folder. The colours, fonts and widgets
// are in ui.h.
//
// The game's own options stay inside the game (PC Settings in its menus);
// the launcher has none of them.

#include "controls_page.h"
#include "process.h"
#include "settings_page.h"
#include "../../src/settings/option_table.h"
#include "report.h"
#include "setup.h"
#include "ui.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#endif
#include <mutex>
#include <string>
#include <vector>

#ifndef LAUNCHER_VERSION
#define LAUNCHER_VERSION "0.0.0"
#endif
#ifndef LAUNCHER_REPORT_URL
#define LAUNCHER_REPORT_URL "" // REPORT_URL.txt (CMakeLists.txt)
#endif

// The window's icon: 128 x 128 RGBA (assets/icons/launcher-128.rgba, built
// in by launcher/cmake/embed_files.cmake).
extern const unsigned char kWindowIcon128[];
extern const unsigned int kWindowIcon128_size;

namespace
{
using launcher::Setup;

// The file dialog answers on its own thread: the chosen path waits here.
std::mutex g_pickedMutex;
std::string g_picked;
std::string g_pickedFolder;

void SDLCALL onIsoPicked(void *, const char *const *files, int)
{
    if (files && files[0])
    {
        std::lock_guard<std::mutex> lock(g_pickedMutex);
        g_picked = files[0];
    }
}

void SDLCALL onFolderPicked(void *, const char *const *files, int)
{
    if (files && files[0])
    {
        std::lock_guard<std::mutex> lock(g_pickedMutex);
        g_pickedFolder = files[0];
    }
}

const char *const kDot = " \xC2\xB7 "; // " · " (U+00B7, in the built-in fonts)

enum class Page
{
    Home,
    Settings,
    Controls,
    Report,
};

// "Version 0.1.0 · Release" / "Development · main".
std::string versionLine(const Setup::Snapshot &s)
{
    if (s.channel == "release")
    {
        std::string v = s.wantedRef;
        if (!v.empty() && v[0] == 'v')
            v.erase(0, 1);
        return v.empty() ? std::string("Release") : "Version " + v + kDot + "Release";
    }
    return std::string("Development") + kDot + (s.wantedRef.empty() ? std::string("main") : s.wantedRef);
}

// Everything the window keeps between frames.
struct Window
{
    Setup &setup;
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    ui::Fonts fonts;
    float k = 1.0f; // layout units -> pixels (the display's content scale)

    Page page = Page::Home;

    // The setup's log ("Details").
    std::vector<std::string> logLines;
    size_t logIndex = 0;
    bool showLog = false;

    // The game sessions (logs folder), for the "Last session" card and the
    // report page; read again when a game session ends or the folder changes.
    std::vector<launcher::Session> sessions;
    bool wasRunning = false;
    std::string sessionsRoot;

    // The banner's starfield, made again when the banner's size changes.
    SDL_Texture *sky = nullptr;
    int skyW = 0, skyH = 0;

    // Controls (controls_page.h).
    launcher::ControlsPage controls;

    // Settings: the tab (0 General, 1 Game, 2 Experimental) and the two
    // option tabs (settings_page.h).
    int settingsTab = 0;
    launcher::SettingsPage settingsPage;

    // Report a bug.
    int chosen = 0;
    std::string text;
    std::string contact;
    bool includeSettings = true;
    launcher::ReportSender sender;

    explicit Window(Setup &s) : setup(s) {}

    float u(float units) const { return units * k; }

    void readSessions()
    {
        sessions = launcher::listSessions(setup.logsFolder());
#ifdef LAUNCHER_PREVIEW
        previewSessions();
#endif
    }

    const launcher::Session *lastGameSession() const
    {
        for (const launcher::Session &x : sessions)
            if (!x.setupLog)
                return &x;
        return nullptr;
    }

    void openReport(int index)
    {
        readSessions();
        chosen = std::clamp(index, 0, std::max(0, int(sessions.size()) - 1));
        sender.reset();
        page = Page::Report;
    }

    // ---- Pieces ------------------------------------------------------------

    // A page title in the title font.
    void pageTitle(const char *title)
    {
        ImGui::PushFont(fonts.title, 30.0f);
        ImGui::TextUnformatted(title);
        ImGui::PopFont();
    }

    // A thin progress bar: `progress` 0..1, or < 0 for "working".
    void progressBar(float progress, float width)
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = u(6.0f);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), ui::rgb(30, 37, 33), h * 0.5f);
        const ImU32 fill = ImGui::GetColorU32(ui::kAccent);
        if (progress >= 0.0f)
            dl->AddRectFilled(p, ImVec2(p.x + width * std::clamp(progress, 0.02f, 1.0f), p.y + h), fill, h * 0.5f);
        else
        {
            // A segment sliding along.
            const float t = float(SDL_GetTicks() % 1600) / 1600.0f;
            const float a = std::max(0.0f, t * 1.3f - 0.3f) * width, b = std::min(1.0f, t * 1.3f) * width;
            dl->AddRectFilled(ImVec2(p.x + a, p.y), ImVec2(p.x + b, p.y + h), fill, h * 0.5f);
        }
        ImGui::Dummy(ImVec2(width, h));
    }

    // A status dot, a title and a detail (the setup steps).
    void stepLine(bool ok, const char *title, const std::string &detail)
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float r = u(5.0f);
        const ImVec2 c(p.x + r + u(1.0f), p.y + ImGui::GetFrameHeight() * 0.5f);
        if (ok)
            dl->AddCircleFilled(c, r, ImGui::GetColorU32(ui::kAccent));
        else
            dl->AddCircle(c, r, ImGui::GetColorU32(ui::kMuted), 0, u(1.5f));
        ImGui::Dummy(ImVec2(r * 2.0f + u(8.0f), ImGui::GetFrameHeight()));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(fonts.strong, 0.0f);
        ImGui::TextUnformatted(title);
        ImGui::PopFont();
        if (!detail.empty())
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ok ? ui::kMuted : ui::kText);
            ImGui::TextUnformatted(detail.c_str());
            ImGui::PopStyleColor();
        }
    }

    // A button at the right end of the current line.
    bool rightButton(const char *label, bool enabled, float width)
    {
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - width);
        return ui::button(label, enabled, width);
    }

    // ---- The side rail -------------------------------------------------------
    void rail(const ImVec2 origin, float height)
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float w = u(76.0f);
        dl->AddRectFilled(origin, ImVec2(origin.x + w, origin.y + height), ImGui::GetColorU32(ui::kRailBg));
        dl->AddLine(ImVec2(origin.x + w - 1.0f, origin.y), ImVec2(origin.x + w - 1.0f, origin.y + height),
                    ui::rgb(26, 31, 28));
        const float size = u(48.0f);
        const float x = origin.x + (w - size) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + u(24.0f)));
        if (ui::railButton("##home", "Home", page == Page::Home, size, ui::iconHome))
            page = Page::Home;
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + u(80.0f)));
        if (ui::railButton("##settings", "Settings", page == Page::Settings, size, ui::iconSettings))
            page = Page::Settings;
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + u(136.0f)));
        if (ui::railButton("##controls", "Controls", page == Page::Controls, size, ui::iconControls) && page != Page::Controls)
        {
            controls.open(setup.settingsFile());
            page = Page::Controls;
        }
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + height - u(24.0f) - size));
        if (ui::railButton("##report", "Report a bug", page == Page::Report, size, ui::iconBug) && page != Page::Report)
            openReport(0);
    }

    // ---- Home ------------------------------------------------------------------

    // The banner: the starfield, a line above the title, the title and a line
    // below it.
    void banner(float height, bool ready, bool readyMade)
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const ImVec2 end(p.x + width, p.y + height);
        const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
        const int pw = int(std::lround(width * fb.x)), ph = int(std::lround(height * fb.y));
        if (pw != skyW || ph != skyH)
        {
            if (sky)
                SDL_DestroyTexture(sky);
            sky = ui::makeStarfield(renderer, pw, ph);
            skyW = pw;
            skyH = ph;
        }
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float round = u(14.0f);
        if (sky)
            dl->AddImageRounded(ImTextureRef(ImTextureID(intptr_t(sky))), p, end, ImVec2(0, 0), ImVec2(1, 1),
                                IM_COL32_WHITE, round);
        else
            dl->AddRectFilled(p, end, ui::rgb(5, 10, 7), round);
        dl->AddRect(p, end, ImGui::GetColorU32(ui::kBorder), round);

        const std::string eyebrowText = std::string("NATIVE PC PORT") + kDot + "PLAYSTATION 2";
        const char *title = "Protector of Earth";
        const char *line = ready && readyMade ? "A native PC game, with the levels, models and sound of your own disc."
                           : readyMade ? "Choose your own disc's image and press Install: it takes a few minutes."
                           : ready ? "Recompiled from your own disc and built on this PC."
                                 : "Built on this PC from your own disc: the first time takes 20 to 60 minutes "
                                   "and about 20 GB.";
        // A short banner (Details open) gets smaller text and margins.
        const bool compact = height < u(230.0f);
        const float eyebrowSize = u(compact ? 11.5f : 12.5f);
        const float titleSize = u(compact ? 36.0f : ready ? 54.0f : 46.0f), lineSize = u(compact ? 14.0f : 15.0f);
        const float pad = u(compact ? 26.0f : 40.0f);
        float y = end.y - pad - lineSize;
        dl->AddText(fonts.body, lineSize, ImVec2(p.x + pad, y), ImGui::GetColorU32(ui::rgbv(190, 200, 194)), line);
        y -= titleSize * 1.12f;
        dl->AddText(fonts.title, titleSize, ImVec2(p.x + pad - u(2.0f), y), ImGui::GetColorU32(ui::kText), title);
        y -= eyebrowSize + u(8.0f);
        dl->AddText(fonts.strong, eyebrowSize, ImVec2(p.x + pad, y), ImGui::GetColorU32(ui::kAccent), eyebrowText.c_str());
        ImGui::Dummy(ImVec2(width, height));
    }

    // PLAY or INSTALL, what is happening beside it, and a button on the right.
    void actionRow(const Setup::Snapshot &s, bool ready)
    {
        const float rowH = u(58.0f);
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const bool canInstall = !s.busy && (s.discReady || !s.discPath.empty());
        if (ready)
        {
            if (ui::primaryButton(s.running ? "RUNNING" : "PLAY", ImVec2(u(240.0f), rowH), !s.running && !s.busy,
                                  !s.running, fonts))
                setup.play();
        }
        else if (ui::primaryButton(s.wasBuilt ? "BUILD" : "INSTALL", ImVec2(u(240.0f), rowH), canInstall, false, fonts))
        {
            setup.installAll();
            showLog = true;
        }

        // The buttons on the right (at most two): Cancel while working;
        // Details after an error; Finish update while an update waits to be
        // built; Update now when a newer version is out.
        struct RightButton
        {
            const char *label;
            int action; // 1 cancel, 2 details, 3 releases page, 4 update
        };
        std::vector<RightButton> rights;
        if (s.busy)
            rights.push_back({"Cancel", 1});
        else
        {
            if (!s.error.empty())
                rights.push_back({showLog ? "Hide details" : "Details", 2});
            if (ready && s.previousBuild)
                rights.push_back({"Finish update", 4});
            else if (ready && !s.updateNote.empty())
                rights.push_back({s.updateIsLauncher ? "Releases page" : "Update now", s.updateIsLauncher ? 3 : 4});
        }
        const float gapR = ImGui::GetStyle().ItemSpacing.x;
        float rightW = 0.0f;
        for (const RightButton &r : rights)
            rightW += ImGui::CalcTextSize(r.label).x + ImGui::GetStyle().FramePadding.x * 2.0f + u(8.0f) + (rightW > 0.0f ? gapR : 0.0f);
        const bool right = !rights.empty();

        // The text between them.
        const float textX = start.x + u(240.0f) + u(18.0f);
        const float textW = width - u(240.0f) - u(18.0f) - (right ? rightW + u(18.0f) : 0.0f);
        std::string first, second;
        ImVec4 secondCol = ui::kMuted;
        bool bar = false;
        if (s.busy)
        {
            first = s.task.empty() ? "Working..." : s.task;
            bar = true;
        }
        else if (!s.error.empty())
        {
            first = "Something went wrong";
            second = s.error;
            secondCol = ui::kRed;
        }
        else if (ready)
        {
            first = versionLine(s);
            if (s.running)
                second = "The game is running.", secondCol = ui::kAccent;
            else if (s.previousBuild)
                second = "An update is downloaded but not built yet: PLAY starts the build you had.", secondCol = ui::kAmber;
            else if (!s.updateNote.empty())
                second = s.updateNote, secondCol = ui::kAmber;
            else
                second = std::string("Launcher ") + LAUNCHER_VERSION;
        }
        else
        {
            first = !s.discReady && s.discPath.empty() ? "Choose your disc image to begin"
                    : s.wasBuilt                        ? "The game needs to be built again"
                                                        : "Ready to install";
            second = !s.discReady && s.discPath.empty() ? "Step 1 below: your game disc as a .iso image."
                     : s.wasBuilt                        ? "BUILD builds this version (the last build was removed or failed)."
                                                         : "Every missing step below, in order.";
        }
        ImGui::PushClipRect(ImVec2(textX, start.y), ImVec2(textX + std::max(0.0f, textW), start.y + rowH), true);
        const float lineH = ImGui::GetTextLineHeight();
        const float blockH = lineH + u(4.0f) + (bar ? u(6.0f) : lineH);
        ImGui::SetCursorScreenPos(ImVec2(textX, start.y + (rowH - blockH) * 0.5f));
        ImGui::PushFont(fonts.strong, 0.0f);
        ImGui::TextUnformatted(first.c_str());
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(textX, ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y + u(4.0f)));
        if (bar)
            progressBar(s.progress, std::min(textW, u(420.0f)));
        else
        {
            ImGui::PushFont(nullptr, 13.5f);
            ImGui::PushStyleColor(ImGuiCol_Text, secondCol);
            ImGui::TextUnformatted(second.c_str());
            if (!second.empty() && ImGui::CalcTextSize(second.c_str()).x > textW && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", second.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        ImGui::PopClipRect();

        if (right)
        {
            ImGui::SetCursorScreenPos(ImVec2(start.x + width - rightW, start.y + (rowH - ImGui::GetFrameHeight() * 1.25f) * 0.5f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, ImGui::GetStyle().FramePadding.y * 1.6f));
            for (size_t i = 0; i < rights.size(); ++i)
            {
                if (i > 0)
                    ImGui::SameLine(0.0f, gapR);
                const RightButton &r = rights[i];
                const float w = ImGui::CalcTextSize(r.label).x + ImGui::GetStyle().FramePadding.x * 2.0f + u(8.0f);
                if (ui::button(r.label, true, w))
                {
                    if (r.action == 1)
                        setup.cancel();
                    else if (r.action == 2)
                        showLog = !showLog;
                    else if (r.action == 3)
                        launcher::openWithSystem(launcher::kReleasesUrl);
                    else if (r.action == 4)
                    {
                        setup.update();
                        showLog = true;
                    }
                }
            }
            ImGui::PopStyleVar();
        }
        ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + rowH));
        ImGui::Dummy(ImVec2(width, 0.0f));
    }

    // The setup's log, over the cards ("Details").
    void detailsCard(ImVec2 size)
    {
        ui::beginCard("##details", size, k);
        ui::cardLabel("DETAILS", fonts);
        const float bw = u(90.0f);
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - bw * 2.0f - ImGui::GetStyle().ItemSpacing.x);
        if (ui::button("Copy", true, bw))
        {
            std::string all;
            for (const std::string &l : logLines)
                all += l + "\n";
            SDL_SetClipboardText(all.c_str());
        }
        ImGui::SameLine();
        if (ui::button("Hide", true, bw))
            showLog = false;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::rgbv(10, 13, 11));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(u(10.0f), u(8.0f)));
        ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PushFont(nullptr, 13.5f);
        // Log lines close together, as in a terminal (more of them fit).
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, u(2.0f)));
        ImGuiListClipper clip;
        clip.Begin(int(logLines.size()));
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
            {
                const std::string &l = logLines[size_t(i)];
                const bool bad = l.rfind("FAILED", 0) == 0 || l.find(": error") != std::string::npos ||
                                 l.find("error:") != std::string::npos;
                const bool step = l.rfind("==", 0) == 0;
                ImGui::PushStyleColor(ImGuiCol_Text, bad ? ui::kRed : step ? ui::kAccent : ui::kMuted);
                ImGui::TextUnformatted(l.c_str());
                ImGui::PopStyleColor();
            }
        ImGui::PopStyleVar();
        ImGui::PopFont();
        // Follow new lines while the view is at the bottom.
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f)
            ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ui::endCard();
    }

    // The three cards under PLAY.
    void readyCards(const Setup::Snapshot &s, float height)
    {
        const float gap = u(18.0f);
        const float w = (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f;

        ui::beginCard("##version", ImVec2(w, height), k);
        ui::cardLabel("THIS VERSION", fonts);
        ImGui::PushFont(fonts.strong, 0.0f);
        ImGui::TextUnformatted(versionLine(s).c_str());
        ImGui::PopFont();
        ui::mutedText(std::string("Launcher ") + LAUNCHER_VERSION + kDot +
                      (s.channel == "release" ? "Release channel" : "Development channel"));
        ui::mutedText("Graphics, controls and frame rate are in the game: PC Settings, in its menus.");
        ui::endCard();

        ImGui::SameLine(0.0f, gap);
        ui::beginCard("##session", ImVec2(w, height), k);
        ui::cardLabel("LAST SESSION", fonts);
        if (const launcher::Session *last = lastGameSession())
        {
            ImGui::PushFont(fonts.strong, 0.0f);
            ImGui::TextUnformatted((last->started + kDot + launcher::durationText(last->seconds)).c_str());
            ImGui::PopFont();
            const std::string levels = launcher::levelsText(*last, 5);
            ui::mutedText(levels.empty() ? std::string("No level opened") : levels);
            if (!last->problems.empty())
            {
                std::string p = "Seen in the log:";
                for (const std::string &x : last->problems)
                    p += " " + x;
                ui::colouredText(ui::kRed, p);
                if (ui::button("Report it"))
                    openReport(int(last - sessions.data()));
            }
        }
        else
            ui::mutedText("No game session yet. Each time the game runs it writes a log; the last one shows here.");
        ui::endCard();

        ImGui::SameLine(0.0f, gap);
        ui::beginCard("##folders", ImVec2(w, height), k);
        ui::cardLabel("FOLDERS", fonts);
        const float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ui::button("Saves", true, bw))
            launcher::openWithSystem(setup.savesFolder());
        ImGui::SameLine();
        if (ui::button("Logs", true, bw))
            launcher::openWithSystem(setup.logsFolder());
        ui::mutedText("Your saves, and each session's log.");
        ui::endCard();
    }

    // Before the install: the steps, and the install folder.
    void setupCards(const Setup::Snapshot &s, float height)
    {
        const float gap = u(18.0f);
        const float avail = ImGui::GetContentRegionAvail().x;
        const float left = std::floor((avail - gap) * 0.6f);
        const float bw = u(150.0f);

        ui::beginCard("##steps", ImVec2(left, height), k, true);
        ui::cardLabel("SETUP", fonts);
        stepLine(s.discReady, "Your game disc",
                 s.discReady ? "ready" : s.discPath.empty() ? "USA (SLUS-21661), as a .iso" : s.discPath);
        if (rightButton("Choose .iso...", !s.busy, bw))
        {
            const SDL_DialogFileFilter filter{"PS2 disc image (*.iso)", "iso"};
            SDL_ShowOpenFileDialog(onIsoPicked, nullptr, window, &filter, 1, nullptr, false);
        }
        if (s.readyMade)
        {
            const std::string size = s.downloadBytes ? " (" + std::to_string((s.downloadBytes + 500000u) / 1000000u) + " MB)" : "";
            stepLine(s.built, "The game", s.built ? "installed" : "to download" + size);
            ui::mutedText("The program comes ready-made; its levels, models and sound come from your disc.");
            ui::endCard();
            ImGui::SameLine(0.0f, gap);
            ui::beginCard("##folder", ImVec2(avail - left - gap, height), k, true);
            installFolder(s, true);
            ui::endCard();
            return;
        }
        stepLine(s.toolsReady, "Build tools", s.toolsReady ? "installed" : "to install");
        if (!s.toolsReady && s.canInstallTools && rightButton("Install them", !s.busy, bw))
        {
            setup.installTools();
            showLog = true;
        }
        if (!s.toolsReady)
        {
            ImGui::Indent(u(26.0f));
            ImGui::PushFont(nullptr, 13.5f);
            for (const launcher::Tool &t : s.tools)
                ui::colouredText(t.path.empty() ? ui::kRed : ui::kMuted, t.name + ": " + t.detail);
            ImGui::PopFont();
            ImGui::Unindent(u(26.0f));
        }
        stepLine(s.sourceReady, "The source",
                 (s.sourceReady ? "" : "to download: ") + (s.wantedRef.empty() ? std::string("the newest release") : s.wantedRef));
        stepLine(s.built, "The game", s.built ? "built" : "to build");
        ui::endCard();

        ImGui::SameLine(0.0f, gap);
        ui::beginCard("##folder", ImVec2(avail - left - gap, height), k, true);
        installFolder(s, true);
        ui::endCard();
    }

    // The install folder, its free space and a button to choose another
    // (Home before the install; Settings after).
    void installFolder(const Setup::Snapshot &s, bool beforeInstall)
    {
        ui::cardLabel("INSTALL FOLDER", fonts);
        ImGui::PushStyleColor(ImGuiCol_Text, ui::kText);
        ImGui::TextWrapped("%s", s.root.c_str());
        ImGui::PopStyleColor();
        if (ui::button("Change...", !s.busy && !s.running))
            SDL_ShowOpenFolderDialog(onFolderPicked, nullptr, window, s.root.c_str(), false);
        ImGui::SameLine();
        std::error_code ec;
        if (ui::button("Open", std::filesystem::exists(launcher::pathFromUtf8(s.root), ec)))
            launcher::openWithSystem(s.root);
        if (s.freeGb >= 0.0)
        {
            const int needed = s.readyMade ? 4 : 20; // the disc's files; the tools and the build
            const bool low = beforeInstall && s.freeGb < double(needed);
            char t[96];
            std::snprintf(t, sizeof t, "%.0f GB free there", s.freeGb);
            if (low)
                std::snprintf(t, sizeof t, "%.0f GB free there: the first install needs about %d GB", s.freeGb, needed);
            ui::colouredText(low ? ui::kRed : ui::kMuted, t);
        }
#ifdef _WIN32
        if (!s.readyMade && s.root.size() > Setup::kLongRootWarning)
            ui::colouredText(ui::kRed, "This path is long: the build can fail on Windows' path length limit. A short "
                                       "folder such as C:\\Games\\Ben10 is safer.");
#endif
        ui::mutedText(beforeInstall && s.readyMade ? "The game goes here; the launcher can stay anywhere."
                      : beforeInstall ? "The game, its source and its build go here; the launcher can stay anywhere."
                                    : "Choosing another folder moves nothing: the launcher uses what is there. To "
                                      "move this install, move its folder and choose it here.");
    }

    void home(const Setup::Snapshot &s, bool ready)
    {
        const float availH = ImGui::GetContentRegionAvail().y;
        const float gap = u(18.0f), row = u(58.0f);
        // With "Details" open the log gets the room: a short banner (a
        // quarter of the page, 150 to 240 units) and the rest for the log.
        // Otherwise the cards keep their height and the banner takes what
        // is left, up to 460 units (a large window gives the rest to the
        // cards).
        float bannerH;
        if (showLog)
            bannerH = std::clamp(availH * 0.25f, u(150.0f), u(240.0f));
        else
        {
            const float cards = ready ? u(176.0f) : std::max(u(260.0f), availH * 0.5f);
            bannerH = std::clamp(availH - row - cards - gap * 2.0f, u(170.0f), u(460.0f));
        }
        banner(bannerH, ready, s.readyMade);
        ImGui::Dummy(ImVec2(0.0f, gap - ImGui::GetStyle().ItemSpacing.y * 2.0f));
        actionRow(s, ready);
        ImGui::Dummy(ImVec2(0.0f, gap - ImGui::GetStyle().ItemSpacing.y * 2.0f));
        const float rest = ImGui::GetContentRegionAvail().y;
        if (showLog)
            detailsCard(ImVec2(0.0f, rest));
        else if (ready)
            readyCards(s, rest);
        else
            setupCards(s, rest);
    }

    // ---- Settings ------------------------------------------------------------

    void settings(const Setup::Snapshot &s)
    {
        // The title, and the tabs at its right.
        const float titleY = ImGui::GetCursorPosY();
        pageTitle("Settings");
        const char *const tabs[] = {"General", "Game", "Experimental"};
        ImGui::SetCursorPos(ImVec2(ImGui::GetContentRegionMax().x - u(380.0f), titleY + u(2.0f)));
        const int before = settingsTab;
        ui::segmented("##tabs", settingsTab, tabs, 3, true);
        if (settingsTab != before)
            settingsPage.open(setup.settingsFile());
        ImGui::Dummy(ImVec2(0.0f, u(4.0f)));
        if (settingsTab != 0)
        {
            settingsPage.draw(settingsTab == 1 ? ben10::option_table::kGame : ben10::option_table::kExperimental, fonts, k,
                              s.running, [](void *c) { return static_cast<Setup *>(c)->ensureSettingsFile(); }, &setup);
            return;
        }
        generalSettings(s);
    }

    void generalSettings(const Setup::Snapshot &s)
    {
        const float gap = u(18.0f);
        const float noteH = u(52.0f);
        const float w = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        // Cards as tall as their content needs (about 190 units), not the
        // whole page.
        const float h = std::clamp((ImGui::GetContentRegionAvail().y - noteH - gap * 2.0f - u(30.0f)) * 0.5f, u(170.0f),
                                   u(200.0f));

        ui::beginCard("##folder", ImVec2(w, h), k, true);
        installFolder(s, false);
        ui::endCard();

        ImGui::SameLine(0.0f, gap);
        ui::beginCard("##channel", ImVec2(w, h), k, true);
        ui::cardLabel("CHANNEL", fonts);
        ui::mutedText("Release is tested. Development has the newest changes, is built on this PC and can break more often.");
        int channel = s.channel == "release" ? 0 : 1;
        const char *const labels[] = {"Release", "Development"};
        if (ui::segmented("##channel", channel, labels, 2, !s.busy && !s.running))
            setup.setChannel(channel == 0 ? "release" : "development");
        ui::endCard();

        ImGui::Dummy(ImVec2(0.0f, gap - ImGui::GetStyle().ItemSpacing.y * 2.0f));
        ui::beginCard("##updates", ImVec2(w, h), k, true);
        ui::cardLabel("UPDATES", fonts);
        if (!s.updateNote.empty())
            ui::colouredText(ui::kAmber, s.updateNote);
        else
            ui::mutedText("No newer version found for " + versionLine(s) + ". The launcher checks when it starts.");
        if (ui::button("Check now", !s.busy))
            setup.refresh();
        ImGui::SameLine();
        if (ui::button(s.readyMade ? "Install again" : "Build again", !s.busy && !s.running))
        {
            setup.rebuild();
            showLog = true;
            page = Page::Home;
        }
        ImGui::SameLine();
        if (ui::button("Show details"))
        {
            showLog = true;
            page = Page::Home;
        }
        ui::endCard();

        ImGui::SameLine(0.0f, gap);
        ui::beginCard("##folders", ImVec2(w, h), k, true);
        ui::cardLabel("FOLDERS", fonts);
        ui::mutedText("Your saves, each session's log, and the bug reports you sent.");
        if (ui::button("Saves"))
            launcher::openWithSystem(setup.savesFolder());
        ImGui::SameLine();
        if (ui::button("Logs"))
            launcher::openWithSystem(setup.logsFolder());
        ImGui::SameLine();
        if (ui::button("Reports"))
        {
            std::error_code ec;
            std::filesystem::create_directories(launcher::pathFromUtf8(setup.reportsFolder()), ec);
            launcher::openWithSystem(setup.reportsFolder());
        }
        ui::endCard();

        // The game's own options are in the game.
        ImGui::Dummy(ImVec2(0.0f, gap - ImGui::GetStyle().ItemSpacing.y * 2.0f));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float nw = ImGui::GetContentRegionAvail().x;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + nw, p.y + noteH), tint(kAccentRGB(0.06f)), u(10.0f));
        dl->AddRect(p, ImVec2(p.x + nw, p.y + noteH), tint(kAccentRGB(0.28f)), u(10.0f));
        ImGui::SetCursorScreenPos(ImVec2(p.x + u(20.0f), p.y + (noteH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextUnformatted("Graphics, display and controls: the Game tab here, or");
        ImGui::SameLine(0.0f, u(4.0f));
        ImGui::PushFont(fonts.strong, 0.0f);
        ImGui::TextUnformatted("PC Settings");
        ImGui::PopFont();
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextUnformatted(" in the game's pause and options menus (changes there apply at once).");
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + noteH + u(12.0f)));
        ImGui::PushFont(nullptr, 13.0f);
        ui::mutedText(std::string("Launcher ") + LAUNCHER_VERSION);
        ImGui::PopFont();
    }

    // Helper for the green tints: the accent's r, g, b and an alpha.
    struct Tint
    {
        int r, g, b;
        float a;
    };
    static Tint kAccentRGB(float a) { return {ui::kAccentR, ui::kAccentG, ui::kAccentB, a}; }
    static ImU32 tint(const Tint &t) { return ui::rgb(t.r, t.g, t.b, t.a); }

    // ---- Report a bug (report.h) ------------------------------------------------
    // The player picks a session, says what happened, and the report goes to
    // the project's relay.

    bool haveSessionChosen() const { return chosen >= 0 && chosen < int(sessions.size()); }

    void report(const Setup::Snapshot &s)
    {
        using State = launcher::ReportSender::State;
        const State state = sender.state();
        const bool sending = state == State::Sending;
        const bool relay = std::string(LAUNCHER_REPORT_URL).size() > 0;

        pageTitle("Report a bug");
        ui::mutedText(std::string("Choose the session where the problem happened and tell what you saw. ") +
                      (relay ? "The report goes to the project's private Discord channel."
                             : "This launcher has no report server built in: the report is saved in a folder for "
                               "you to send by hand."));
        ImGui::Dummy(ImVec2(0.0f, u(2.0f)));

        // The form scrolls; the status line and the buttons stay below it.
        const float footer = u(46.0f) + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        ui::beginCard("##form", ImVec2(0, -footer), k, true);
        if (sessions.empty())
            ui::mutedText("No game session yet: each time the game is played, it writes a log here. Play until the "
                          "problem happens, close the game, then come back.");
        else
        {
            ui::cardLabel("1. THE SESSION", fonts);
            const float rowH = ImGui::GetTextLineHeightWithSpacing() * 2.1f;
            const float listH = rowH * float(std::min<size_t>(sessions.size(), 4)) + u(12.0f);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::rgbv(10, 13, 11));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(u(6.0f), u(6.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, u(8.0f));
            ImGui::BeginChild("##sessions", ImVec2(0, listH), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            for (int i = 0; i < int(sessions.size()); ++i)
            {
                const launcher::Session &ss = sessions[size_t(i)];
                ImGui::PushID(i);
                const std::string title = ss.setupLog ? ss.started + kDot + "Install and build log"
                                                      : ss.started + kDot + launcher::durationText(ss.seconds) + kDot +
                                                            launcher::levelsText(ss);
                if (ImGui::Selectable("##pick", chosen == i, ImGuiSelectableFlags_None, ImVec2(0, rowH - ImGui::GetStyle().ItemSpacing.y)))
                    chosen = i;
                ImGui::SameLine(u(12.0f));
                ImGui::BeginGroup();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + u(3.0f));
                ImGui::PushFont(fonts.strong, 0.0f);
                ImGui::TextUnformatted(title.c_str());
                ImGui::PopFont();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - u(8.0f));
                ImGui::PushFont(nullptr, 13.0f);
                ImGui::TextColored(ui::kMuted, "%s", ss.version.empty() ? ss.fileName.c_str() : ss.version.c_str());
                if (ss.seal != launcher::SealState::Valid)
                {
                    ImGui::SameLine();
                    ImGui::TextColored(ss.seal == launcher::SealState::Changed ? ui::kRed : ui::kMuted, "%s",
                                       ss.seal == launcher::SealState::Changed ? "changed after the session: cannot be sent"
                                                                               : "not sealed: cannot be sent");
                }
                else if (!ss.problems.empty())
                {
                    std::string p = "seen in the log:";
                    for (const std::string &x : ss.problems)
                        p += " " + x;
                    ImGui::SameLine();
                    ImGui::TextColored(ui::kRed, "%s", p.c_str());
                }
                ImGui::PopFont();
                ImGui::EndGroup();
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();

            ImGui::Dummy(ImVec2(0.0f, u(4.0f)));
            ui::cardLabel("2. WHAT HAPPENED", fonts);
            ui::mutedText("What you were doing, what you expected and what happened instead. The level and the "
                          "moment help (\"the boss fight at the dam, after the second phase\").");
            ImGui::BeginDisabled(sending);
            ImGui::InputTextMultiline("##text", &text, ImVec2(-1.0f, ImGui::GetTextLineHeight() * 5.5f));
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##contact", "Contact (optional): your Discord name or e-mail, for an answer", &contact);
            ImGui::Checkbox("Include my settings (ben10_poe.ini)", &includeSettings);
            ImGui::EndDisabled();
            ImGui::PushFont(nullptr, 13.5f);
            ui::mutedText(std::string("Sent: this session's log, your text, ") + (includeSettings ? "your settings, " : "") +
                          "the game's, the launcher's and Windows' versions. Your user folder in them is replaced by "
                          "%USERPROFILE%. Nothing from the game disc.");
            ImGui::PopFont();
        }
        ui::endCard();

        // Status of the last report.
        switch (state)
        {
        case State::Sending:
            ui::colouredText(ui::kAccent, "Sending...");
            break;
        case State::Sent:
            ui::colouredText(ui::kAccent, "Sent, thank you! Report " + sender.id() + ": mention it if you talk about this bug.");
            break;
        case State::Saved:
            ui::colouredText(ui::kAmber, "Saved. Send the folder's files to the project (Discord or GitHub).");
            break;
        case State::Failed:
            ui::colouredText(ui::kRed, sender.error() + " The report is saved in a folder: you can send its files by hand.");
            break;
        case State::Refused:
            ui::colouredText(ui::kRed, sender.error());
            break;
        case State::Idle:
            break;
        }
        const std::string sealWhy = haveSessionChosen() ? launcher::sealProblem(sessions[size_t(chosen)]) : std::string();
        size_t letters = 0;
        for (char c : text)
            letters += std::isspace(static_cast<unsigned char>(c)) ? 0u : 1u;
        if (!sealWhy.empty() && state == State::Idle)
            ui::colouredText(ui::kRed, "The chosen session: " + sealWhy + ". Only logs the game wrote, unchanged, can be sent.");
        else if (haveSessionChosen() && letters < 10 && state == State::Idle)
            ui::mutedText("Write a few words about the problem first.");
        else if (state == State::Idle)
            ImGui::NewLine();

        const bool canSend = haveSessionChosen() && sealWhy.empty() && letters >= 10 && !sending && state != State::Sent;
        if (ui::primaryButton(relay ? "SEND" : "SAVE THE REPORT", ImVec2(u(220.0f), u(46.0f)), canSend, false, fonts))
        {
            launcher::ReportInput in;
            in.endpoint = LAUNCHER_REPORT_URL;
            in.reportsFolder = setup.reportsFolder();
            in.settingsFile = setup.settingsFile();
            in.includeSettings = includeSettings;
            in.session = sessions[size_t(chosen)];
            in.description = text;
            in.contact = contact;
            in.launcherVersion = std::string(LAUNCHER_VERSION) + ", " + s.channel + " channel";
            sender.start(in);
        }
        const bool saved = state == State::Saved || state == State::Failed;
        const float bw = u(150.0f);
        const float rowY = ImGui::GetItemRectMin().y + (u(46.0f) - ImGui::GetFrameHeight()) * 0.5f;
        float x = ImGui::GetWindowContentRegionMax().x - (bw + ImGui::GetStyle().ItemSpacing.x) * (saved ? 3.0f : 2.0f) +
                  ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetWindowPos().x + x, rowY));
        if (ui::button("Open this log", haveSessionChosen(), bw) && haveSessionChosen())
            launcher::openWithSystem(sessions[size_t(chosen)].path);
        if (saved)
        {
            ImGui::SameLine();
            if (ui::button("Open the folder", true, bw))
                launcher::openWithSystem(sender.folder());
        }
        ImGui::SameLine();
        if (ui::button(state == State::Sent ? "Done" : "Back", !sending, bw))
        {
            if (state == State::Sent)
                text.clear();
            sender.reset();
            page = Page::Home;
        }
    }

#ifdef LAUNCHER_PREVIEW
    // Builds with -DLAUNCHER_PREVIEW=ON show made-up states for screenshots
    // of the window without an install: BEN10_LAUNCHER_PREVIEW = ready, busy,
    // error, setup, download or pending; BEN10_LAUNCHER_PAGE = settings, controls or report.
    static const char *previewMode()
    {
        const char *m = std::getenv("BEN10_LAUNCHER_PREVIEW");
        return m ? m : "";
    }
    void preview(Setup::Snapshot &s)
    {
        const std::string m = previewMode();
        if (m.empty())
            return;
        s.channel = "release";
        s.wantedRef = "v0.1.0";
        s.root = "C:\\Users\\Player\\Games\\Protector of Earth Recomp";
        s.freeGb = 412.0;
        s.discReady = s.toolsReady = s.sourceReady = s.built = m != "setup" && m != "download";
        if (m == "download") // before the install, with a ready-made game
        {
            s.readyMade = s.toolsReady = s.sourceReady = true;
            s.downloadBytes = 19100000u;
            s.discPath.clear();
        }
        s.busy = m == "busy";
        s.error.clear();
        s.updateNote.clear();
        if (m == "ready")
            s.updateNote = "Version 0.1.1 is out: Update now builds it (about 5 minutes).";
        if (m == "busy")
        {
            s.task = "Building the game (1834 of 2410)";
            s.progress = 0.76f;
        }
        if (m == "pending") // an update downloaded, its build failed
        {
            s.built = false;
            s.previousBuild = s.wasBuilt = true;
            s.error = "Compiling the game failed. The log says why; it is also in logs/setup.log.";
        }
        if (m == "error")
            s.error = "The build failed: see the details. The log is in logs\\setup.log.";
        if (m == "setup")
        {
            s.discReady = true;
            s.discPath = "D:\\Games\\PS2\\Ben 10 - Protector of Earth (USA).iso";
            s.tools = {{"Git", "C:\\Program Files\\Git\\cmd\\git.exe", "found"},
                       {"CMake", "", "not found: \"Install them\" installs it"},
                       {"Ninja", "", "not found"},
                       {"Clang", "", "not found"}};
            s.canInstallTools = true;
            s.toolsReady = false;
            s.sourceReady = s.built = false;
        }
    }
    void previewSessions()
    {
        if (std::string(previewMode()).empty() || !sessions.empty())
            return;
        launcher::Session a;
        a.started = "2026-12-19 00:37";
        a.seconds = 24 * 60 + 12;
        a.version = "Protector of Earth Recomp 0.1.0 (a08536e)";
        a.fileName = "game-20261219-003720.log";
        a.levels = {"MAP", "LEVEL 4", "MAP"};
        a.seal = launcher::SealState::Valid;
        launcher::Session b = a;
        b.started = "2026-12-18 21:05";
        b.seconds = 51 * 60;
        b.fileName = "game-20261218-210500.log";
        b.levels = {"MAP", "LEVEL 2", "LEVEL 3"};
        b.problems = {"freeze"};
        launcher::Session c = a;
        c.started = "2026-12-18 20:12";
        c.setupLog = true;
        c.fileName = "setup.log";
        c.levels.clear();
        sessions = {a, b, c};
    }
#endif

    // ---- One frame -------------------------------------------------------------
    void frame()
    {
        {
            std::lock_guard<std::mutex> lock(g_pickedMutex);
            if (!g_picked.empty())
            {
                setup.useDisc(g_picked);
                g_picked.clear();
            }
            if (!g_pickedFolder.empty())
            {
                setup.setRootFolder(g_pickedFolder);
                g_pickedFolder.clear();
            }
        }
        for (std::string &l : setup.logFrom(logIndex))
            logLines.push_back(std::move(l));
        if (logLines.size() > 20000)
            logLines.erase(logLines.begin(), logLines.begin() + 5000);

        Setup::Snapshot s = setup.snapshot();
#ifdef LAUNCHER_PREVIEW
        preview(s);
#endif
        // Ready to play: built, or an earlier build while an update waits
        // to be built (PLAY starts the earlier one).
        const bool ready = s.discReady && s.toolsReady && ((s.sourceReady && s.built) || s.previousBuild);
        // The sessions again after a game session ended or the folder changed.
        if ((wasRunning && !s.running) || sessionsRoot != s.root)
        {
            readSessions();
            sessionsRoot = s.root;
        }
        wasRunning = s.running;

        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                            ImGuiWindowFlags_NoBringToFrontOnFocus);
        rail(vp->WorkPos, vp->WorkSize.y);

        const float left = u(76.0f) + u(28.0f);
        ImGui::SetCursorScreenPos(ImVec2(vp->WorkPos.x + left, vp->WorkPos.y + u(24.0f)));
        ImGui::BeginChild("##page", ImVec2(vp->WorkSize.x - left - u(28.0f), vp->WorkSize.y - u(48.0f)), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
        switch (page)
        {
        case Page::Home:
            home(s, ready);
            break;
        case Page::Settings:
            settings(s);
            break;
        case Page::Controls:
            controls.draw(fonts, k, s.running, [](void *c) { return static_cast<Setup *>(c)->ensureSettingsFile(); },
                          &setup);
            break;
        case Page::Report:
            report(s);
            break;
        }
        ImGui::EndChild();
        ImGui::End();
    }
};
} // namespace

// Without the window: ben10_launcher --setup <disc.iso> [--channel development]
// does what the Install button does, printing the log, and exits with 0 when
// the game is built; --check only detects; --play starts the game (for a
// shortcut) and waits for it, to seal its log; --update does what "Update
// now" does. For scripts and tests.
int runWithoutWindow(int argc, char **argv)
{
#ifdef _WIN32
    // A WIN32 program has no console: print to the one it was started from.
    if (AttachConsole(ATTACH_PARENT_PROCESS))
    {
        std::freopen("CONOUT$", "w", stdout);
        std::freopen("CONOUT$", "w", stderr);
    }
#endif
    std::string iso, channel, folder;
    bool check = false, play = false, update = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--setup" && i + 1 < argc)
            iso = argv[++i];
        else if (a == "--channel" && i + 1 < argc)
            channel = argv[++i];
        else if (a == "--install-folder" && i + 1 < argc)
            folder = argv[++i];
        else if (a == "--check")
            check = true;
        else if (a == "--play")
            play = true;
        else if (a == "--update")
            update = true;
    }
    Setup setup;
    size_t index = 0;
    const auto drain = [&]
    {
        for (const std::string &l : setup.logFrom(index))
            std::printf("%s\n", l.c_str());
        std::fflush(stdout);
    };
    const auto wait = [&]
    {
        do
        {
            SDL_Delay(200);
            drain();
        } while (setup.snapshot().busy);
        drain();
    };
    wait(); // the first detection
    if (!folder.empty())
    {
        setup.setRootFolder(folder);
        wait();
        if (!setup.snapshot().error.empty())
        {
            std::printf("error: %s\n", setup.snapshot().error.c_str());
            return 1;
        }
    }
    if (!channel.empty() && channel != setup.snapshot().channel)
    {
        setup.setChannel(channel);
        wait();
    }
    if (play)
    {
        const Setup::Snapshot s = setup.snapshot();
        if (!(s.discReady && s.toolsReady && ((s.sourceReady && s.built) || s.previousBuild)))
        {
            std::printf("error: the game is not installed yet: start the launcher and press Install\n");
            return 1;
        }
        const bool started = setup.play();
        drain();
        // Waits for the game, to seal its log when it ends (log_seal.h).
        while (started && setup.snapshot().running)
            SDL_Delay(1000);
        drain();
        return started ? 0 : 1;
    }
    if (update)
    {
        setup.update();
        wait();
    }
    else if (!check && !play)
    {
        if (!iso.empty() && !setup.snapshot().discReady)
        {
            setup.useDisc(iso);
            wait();
        }
        setup.installAll();
        wait();
    }
    const Setup::Snapshot s = setup.snapshot();
    if (!s.error.empty())
        std::printf("error: %s\n", s.error.c_str());
    const bool ready = s.discReady && s.toolsReady && s.sourceReady && s.built;
    std::printf("disc %d, tools %d, source %d, built %d\n", s.discReady, s.toolsReady, s.sourceReady, s.built);
    return ready ? 0 : 1;
}

// ---- When the launcher itself fails --------------------------------------
//
// A windowed program that crashes on Windows only disappears. The reason
// goes to launcher-crash.txt next to the launcher and to a message box, so
// that the player has something to send (findings/69).
static void reportCrash(const std::string &why)
{
    static std::atomic<bool> reported{false};
    if (reported.exchange(true))
        return;
    std::string file;
    try
    {
        const std::filesystem::path p = launcher::pathFromUtf8(launcher::executableFolder()) / "launcher-crash.txt";
        char when[32] = "";
        const std::time_t now = std::time(nullptr);
        std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
        std::ofstream f(p, std::ios::binary);
        f << "Protector of Earth Recomp launcher " << LAUNCHER_VERSION << ", " << when << "\n" << why << "\n";
        f.flush();
        if (f)
            file = launcher::utf8(p);
    }
    catch (...)
    {
    }
    std::fprintf(stderr, "launcher error: %s\n", why.c_str());
    const std::string text = "The launcher had to close.\n\n" + why + "\n\n" +
                             (file.empty() ? std::string("Please send this text") : "Please send this file:\n" + file + "\n") +
                             "\nto https://github.com/zanettevini/ProtectorOfEarth-Recomp/issues";
#ifdef _WIN32
    // (not SDL's box: SDL may be what failed)
    // (an exception's text may be in the ANSI code page: bad bytes are
    // replaced, nothing here may throw)
    std::wstring wide(text.size() + 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), int(wide.size()));
    MessageBoxW(nullptr, wide.c_str(), L"Protector of Earth Recomp", MB_OK | MB_ICONERROR);
#endif
}

[[noreturn]] static void onTerminate()
{
    std::string why = "Unexpected error";
    if (const std::exception_ptr e = std::current_exception())
    {
        try
        {
            std::rethrow_exception(e);
        }
        catch (const std::exception &x)
        {
            why = std::string("Unexpected error: ") + x.what();
        }
        catch (...)
        {
        }
    }
    reportCrash(why);
    std::_Exit(3);
}

#ifdef _WIN32
static LONG WINAPI onCrash(EXCEPTION_POINTERS *info)
{
    const EXCEPTION_RECORD &r = *info->ExceptionRecord;
    HMODULE module = nullptr;
    wchar_t name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(r.ExceptionAddress), &module))
        GetModuleFileNameW(module, name, MAX_PATH);
    char text[96];
    std::snprintf(text, sizeof(text), "Crash 0x%08lX at +0x%llx in ", static_cast<unsigned long>(r.ExceptionCode),
                  static_cast<unsigned long long>(static_cast<const char *>(r.ExceptionAddress) - reinterpret_cast<const char *>(module)));
    reportCrash(text + launcher::utf8(std::filesystem::path(name).filename()));
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

static int runLauncher(int argc, char **argv);

int main(int argc, char **argv)
{
    std::set_terminate(onTerminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(onCrash);
#endif
    try
    {
        return runLauncher(argc, argv);
    }
    catch (const std::exception &e)
    {
        reportCrash(std::string("Unexpected error: ") + e.what());
    }
    return 3;
}

static int runLauncher(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--setup" || std::string(argv[i]) == "--check" || std::string(argv[i]) == "--play" || std::string(argv[i]) == "--update" ||
            std::string(argv[i]) == "--install-folder")
            return runWithoutWindow(argc, argv);
    // Gamepads: the Controls page binds their buttons.
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Protector of Earth Recomp", SDL_GetError(), nullptr);
        return 1;
    }
    float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (!(scale > 0.0f))
        scale = 1.0f;
    // 1120 x 680 units, as the design; hidden until the title bar is dark
    // (no white flash on Windows).
    SDL_Window *window = SDL_CreateWindow("Protector of Earth Recomp", int(1120 * scale), int(680 * scale),
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    if (!renderer)
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Protector of Earth Recomp", SDL_GetError(), nullptr);
        return 1;
    }
    SDL_SetWindowMinimumSize(window, int(960 * scale), int(600 * scale));
    // The planet icon for the title bar and the taskbar (Windows also has it
    // in the .exe, launcher.rc; Linux only gets it this way).
    if (kWindowIcon128_size == 128u * 128u * 4u)
        if (SDL_Surface *icon = SDL_CreateSurfaceFrom(128, 128, SDL_PIXELFORMAT_RGBA32, const_cast<unsigned char *>(kWindowIcon128), 128 * 4))
        {
            SDL_SetWindowIcon(window, icon);
            SDL_DestroySurface(icon);
        }
#ifdef _WIN32
    // Windows' own title bar, dark (Windows 10 20H1 and later) and in the
    // rail's colour (Windows 11; older versions ignore the attribute).
    if (HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)))
    {
        const BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
        const COLORREF caption = RGB(7, 9, 8);
        DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof caption);
    }
#endif
    SDL_ShowWindow(window);
    SDL_SetRenderVSync(renderer, 1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr; // nothing written next to the launcher
    ui::applyStyle(scale);
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    Setup setup;
    Window w(setup);
    w.window = window;
    w.renderer = renderer;
    w.k = scale;
    w.fonts = ui::loadFonts(scale);
#ifdef LAUNCHER_PREVIEW
    if (const char *p = std::getenv("BEN10_LAUNCHER_PAGE"))
        w.page = std::string(p) == "settings"   ? Page::Settings
                 : std::string(p) == "report"   ? Page::Report
                 : std::string(p) == "controls" ? Page::Controls
                                                : Page::Home;
    if (w.page == Page::Controls)
        w.controls.open(setup.settingsFile());
    if (w.page == Page::Report)
        w.openReport(1);
    if (const char *p = std::getenv("BEN10_LAUNCHER_PREVIEW"))
        w.showLog = std::string(p) == "error";
#endif

    bool done = false;
    bool waitForGame = false;
    while (!done)
    {
        SDL_Event e;
        // Wait for input, but wake up often while work runs (progress).
        if (SDL_WaitEventTimeout(&e, 100))
        {
            do
            {
                // The Controls page first: a key or button it is waiting
                // for is not also an ImGui key.
                if (!w.controls.handleEvent(e))
                    ImGui_ImplSDL3_ProcessEvent(&e);
                if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(window)))
                {
                    // Closed while the game runs: the launcher stays, without
                    // its window, until the game ends, to seal the session's
                    // log for bug reports (log_seal.h); then it quits.
                    if (setup.sessionToSeal() && setup.snapshot().running)
                    {
                        SDL_HideWindow(window);
                        waitForGame = true;
                    }
                    else
                        done = true;
                }
            } while (SDL_PollEvent(&e));
        }
        if (waitForGame)
        {
            if (!setup.snapshot().running) // the snapshot seals the log
                done = true;
            continue;
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        w.frame();
        ImGui::Render();
        SDL_SetRenderScale(renderer, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(renderer, 11, 13, 12, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
#ifdef LAUNCHER_PREVIEW
        // BEN10_LAUNCHER_SHOT=<file.bmp>: the window after a few frames, then quit.
        static int frames = 0;
        if (const char *shot = std::getenv("BEN10_LAUNCHER_SHOT"); shot && ++frames == 12)
        {
            if (SDL_Surface *surface = SDL_RenderReadPixels(renderer, nullptr))
            {
                SDL_SaveBMP(surface, shot);
                SDL_DestroySurface(surface);
            }
            done = true;
        }
#endif
        SDL_RenderPresent(renderer);
    }

    if (w.sky)
        SDL_DestroyTexture(w.sky);
    w.controls.closeGamepads();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
