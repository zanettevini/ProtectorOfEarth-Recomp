// main.cpp: the launcher's window (decision D20).
//
// Protector of Earth Recomp is built on the player's own machine from their
// own disc: no release carries the game's code. This window walks a player
// through it (choose the disc image, install the build tools, download and
// build the source) and then starts the game, updates it and opens its
// saves and logs. The work itself is in setup.cpp, on a worker thread; this
// file only draws (SDL3's 2D renderer and Dear ImGui) and forwards clicks.
//
// The game's own options stay inside the game (PC Settings in its menus);
// the launcher has none of them.

#include "process.h"
#include "report.h"
#include "setup.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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

const ImVec4 kGreen(0.36f, 0.85f, 0.42f, 1.0f);
const ImVec4 kRed(0.95f, 0.38f, 0.35f, 1.0f);
const ImVec4 kGrey(0.62f, 0.64f, 0.68f, 1.0f);
const ImVec4 kAccent(0.42f, 0.85f, 0.25f, 1.0f); // Omnitrix green

// A status dot and a line of text.
void statusLine(bool ok, const char *title, const std::string &detail)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float r = ImGui::GetTextLineHeight() * 0.32f;
    dl->AddCircleFilled(ImVec2(p.x + r + 2.0f, p.y + ImGui::GetTextLineHeight() * 0.5f), r,
                        ImGui::GetColorU32(ok ? kGreen : kRed));
    ImGui::Dummy(ImVec2(r * 2.0f + 8.0f, 0.0f));
    ImGui::SameLine();
    ImGui::TextUnformatted(title);
    if (!detail.empty())
    {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
        ImGui::TextWrapped("%s", detail.c_str());
        ImGui::PopStyleColor();
    }
}

bool bigButton(const char *label, bool enabled, float width = 0.0f)
{
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.68f, 0.21f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.17f, 0.45f, 0.13f, 1.0f));
    const bool pressed = ImGui::Button(label, ImVec2(width, ImGui::GetFrameHeight() * 1.8f));
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    return pressed;
}

void applyStyle()
{
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0.0f;
    s.FrameRounding = 6.0f;
    s.ChildRounding = 8.0f;
    s.GrabRounding = 6.0f;
    s.FramePadding = ImVec2(12.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 9.0f);
    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.08f, 0.09f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.20f, 0.22f, 0.25f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.28f, 0.31f, 0.35f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.16f, 0.18f, 0.20f, 1.0f);
    c[ImGuiCol_PlotHistogram] = kAccent;
    c[ImGuiCol_Header] = ImVec4(0.18f, 0.20f, 0.22f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.24f, 0.27f, 0.30f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.15f, 0.16f, 0.18f, 1.0f);
}

// A font the system has (the default ImGui font is small and has no
// accented letters for folder names).
void loadFont(float size)
{
    ImGuiIO &io = ImGui::GetIO();
    const char *candidates[] = {
#ifdef _WIN32
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
#endif
    };
    for (const char *f : candidates)
        if (std::filesystem::exists(f) && io.Fonts->AddFontFromFileTTF(f, size))
            return;
    ImFontConfig cfg;
    cfg.SizePixels = size;
    io.Fonts->AddFontDefault(&cfg);
}
// "Report a bug" (report.h): the player picks a session, says what
// happened, and the report goes to the project's relay.
struct ReportWindow
{
    std::vector<launcher::Session> sessions;
    int chosen = 0;
    std::string text;
    std::string contact;
    bool includeSettings = true;
    launcher::ReportSender sender;

    bool haveSessionChosen() const { return chosen >= 0 && chosen < int(sessions.size()); }

    void open(Setup &setup)
    {
        sessions = launcher::listSessions(setup.logsFolder());
        chosen = 0;
        sender.reset();
        ImGui::OpenPopup("Report a bug");
    }

    void draw(Setup &setup, const Setup::Snapshot &s)
    {
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.9f, vp->WorkSize.y * 0.9f));
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Report a bug", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize))
            return;
        using State = launcher::ReportSender::State;
        const State state = sender.state();
        const bool sending = state == State::Sending;
        const bool relay = std::string(LAUNCHER_REPORT_URL).size() > 0;

        ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
        ImGui::TextWrapped("Choose the session where the problem happened and tell what you saw. %s",
                           relay ? "The report goes to the project's private Discord channel."
                                 : "This launcher has no report server built in: the report is saved in a folder "
                                   "for you to send by hand.");
        ImGui::PopStyleColor();

        // The form scrolls; the status line and the buttons stay below it.
        const float footer = ImGui::GetFrameHeight() * 1.8f + ImGui::GetTextLineHeightWithSpacing() * 2.6f +
                             ImGui::GetStyle().ItemSpacing.y * 2.0f;
        ImGui::BeginChild("##form", ImVec2(0, -footer));
        if (sessions.empty())
        {
            ImGui::Spacing();
            ImGui::TextWrapped("No game session yet: each time the game is played, it writes a log here. Play until "
                               "the problem happens, close the game, then come back.");
        }
        else
        {
            ImGui::TextUnformatted("1. The session");
            const float listHeight = ImGui::GetTextLineHeightWithSpacing() * 2.3f * float(std::min<size_t>(sessions.size(), 5));
            ImGui::BeginChild("##sessions", ImVec2(0, listHeight + ImGui::GetStyle().WindowPadding.y * 2.0f), ImGuiChildFlags_Borders);
            for (int i = 0; i < int(sessions.size()); ++i)
            {
                const launcher::Session &ss = sessions[size_t(i)];
                ImGui::PushID(i);
                const std::string title = ss.setupLog ? ss.started + "   " + launcher::levelsText(ss)
                                                      : ss.started + "   " + launcher::durationText(ss.seconds) + "   " + launcher::levelsText(ss);
                if (ImGui::Selectable("##pick", chosen == i, ImGuiSelectableFlags_None,
                                      ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 2.0f)))
                    chosen = i;
                ImGui::SameLine(ImGui::GetStyle().ItemSpacing.x);
                ImGui::BeginGroup();
                ImGui::TextUnformatted(title.c_str());
                ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
                ImGui::TextUnformatted(ss.version.empty() ? ss.fileName.c_str() : ss.version.c_str());
                ImGui::PopStyleColor();
                if (ss.seal != launcher::SealState::Valid)
                {
                    ImGui::SameLine();
                    ImGui::TextColored(ss.seal == launcher::SealState::Changed ? kRed : kGrey, "%s",
                                       ss.seal == launcher::SealState::Changed ? "changed after the session: cannot be sent"
                                                                               : "not sealed: cannot be sent");
                }
                else if (!ss.problems.empty())
                {
                    std::string p = "seen in the log:";
                    for (const std::string &x : ss.problems)
                        p += " " + x;
                    ImGui::SameLine();
                    ImGui::TextColored(kRed, "%s", p.c_str());
                }
                ImGui::EndGroup();
                ImGui::PopID();
            }
            ImGui::EndChild();

            ImGui::TextUnformatted("2. What happened");
            ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
            ImGui::TextWrapped("What you were doing, what you expected and what happened instead. The level and the "
                               "moment help (\"the boss fight at Hoover Dam, after the second phase\").");
            ImGui::PopStyleColor();
            ImGui::BeginDisabled(sending);
            ImGui::InputTextMultiline("##text", &text, ImVec2(-1.0f, ImGui::GetTextLineHeight() * 5.5f));
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##contact", "Contact (optional): your Discord name or e-mail, for an answer", &contact);
            ImGui::Checkbox("Include my settings (ben10_poe.ini)", &includeSettings);
            ImGui::EndDisabled();
            ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
            ImGui::TextWrapped("Sent: this session's log, your text, %sthe game's, the launcher's and Windows' versions. "
                               "Your user folder in them is replaced by %%USERPROFILE%%. Nothing from the game disc.",
                               includeSettings ? "your settings, " : "");
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();

        // Status of the last report.
        switch (state)
        {
        case State::Sending:
            ImGui::TextColored(kAccent, "Sending...");
            break;
        case State::Sent:
            ImGui::TextColored(kGreen, "Sent, thank you! Report %s: mention it if you talk about this bug.", sender.id().c_str());
            break;
        case State::Saved:
            ImGui::TextColored(kAccent, "Saved. Send the folder's files to the project (Discord or GitHub).");
            break;
        case State::Failed:
            ImGui::PushStyleColor(ImGuiCol_Text, kRed);
            ImGui::TextWrapped("%s The report is saved in a folder: you can send its files by hand.", sender.error().c_str());
            ImGui::PopStyleColor();
            break;
        case State::Refused:
            ImGui::PushStyleColor(ImGuiCol_Text, kRed);
            ImGui::TextWrapped("%s", sender.error().c_str());
            ImGui::PopStyleColor();
            break;
        case State::Idle:
            break;
        }
        const std::string sealWhy = haveSessionChosen() ? launcher::sealProblem(sessions[size_t(chosen)]) : std::string();
        if (!sealWhy.empty() && state == State::Idle)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kRed);
            ImGui::TextWrapped("The chosen session: %s. Only logs the game wrote, unchanged, can be sent.", sealWhy.c_str());
            ImGui::PopStyleColor();
        }

        const bool haveSession = !sessions.empty() && chosen >= 0 && chosen < int(sessions.size());
        size_t letters = 0;
        for (char c : text)
            letters += std::isspace(static_cast<unsigned char>(c)) ? 0u : 1u;
        const bool canSend = haveSession && sealWhy.empty() && letters >= 10 && !sending && state != State::Sent;
        if (bigButton(relay ? "Send" : "Save the report", canSend, 200.0f))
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
        if (haveSession && sealWhy.empty() && letters < 10 && !sending)
        {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(kGrey, "Write a few words about the problem first.");
        }
        const bool saved = state == State::Saved || state == State::Failed;
        const float buttonWidth = 160.0f;
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - (buttonWidth + ImGui::GetStyle().ItemSpacing.x) * (saved ? 3.0f : 2.0f));
        ImGui::BeginDisabled(!haveSession);
        if (ImGui::Button("Open this log", ImVec2(buttonWidth, 0)) && haveSession)
            launcher::openWithSystem(sessions[size_t(chosen)].path);
        ImGui::EndDisabled();
        if (saved)
        {
            ImGui::SameLine();
            if (ImGui::Button("Open the folder", ImVec2(buttonWidth, 0)))
                launcher::openWithSystem(sender.folder());
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(sending);
        if (ImGui::Button(state == State::Sent ? "Done" : "Close", ImVec2(buttonWidth, 0)))
        {
            if (state == State::Sent)
                text.clear();
            sender.reset();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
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
        if (!(s.discReady && s.toolsReady && s.sourceReady && s.built))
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

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--setup" || std::string(argv[i]) == "--check" || std::string(argv[i]) == "--play" || std::string(argv[i]) == "--update" ||
            std::string(argv[i]) == "--install-folder")
            return runWithoutWindow(argc, argv);
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Protector of Earth Recomp", SDL_GetError(), nullptr);
        return 1;
    }
    const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    SDL_Window *window = SDL_CreateWindow("Protector of Earth Recomp", int(960 * (scale > 0 ? scale : 1.0f)),
                                          int(680 * (scale > 0 ? scale : 1.0f)), SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    if (!renderer)
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Protector of Earth Recomp", SDL_GetError(), nullptr);
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr; // nothing written next to the launcher
    applyStyle();
    ImGui::GetStyle().ScaleAllSizes(scale > 0 ? scale : 1.0f);
    loadFont(18.0f * (scale > 0 ? scale : 1.0f));
    ImFont *titleFont = nullptr;
    {
        // The same font, larger, for the title.
        ImGuiIO &io = ImGui::GetIO();
        const char *f =
#ifdef _WIN32
            "C:\\Windows\\Fonts\\segoeuib.ttf";
#else
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf";
#endif
        const float size = 30.0f * (scale > 0 ? scale : 1.0f);
        if (std::filesystem::exists(f))
            titleFont = io.Fonts->AddFontFromFileTTF(f, size);
        if (!titleFont)
        {
            ImFontConfig cfg;
            cfg.SizePixels = size;
            titleFont = io.Fonts->AddFontDefault(&cfg);
        }
    }
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    Setup setup;
    ReportWindow report;
    bool openReport = false;
    std::vector<std::string> logLines;
    size_t logIndex = 0;
    bool scrollLog = true;
    bool showLog = false;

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
                showLog = true;
            }
        }
        for (std::string &l : setup.logFrom(logIndex))
            logLines.push_back(std::move(l));
        if (logLines.size() > 20000)
            logLines.erase(logLines.begin(), logLines.begin() + 5000);

        const Setup::Snapshot s = setup.snapshot();
        const bool ready = s.discReady && s.toolsReady && s.sourceReady && s.built;

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

        // ---- Title -------------------------------------------------------
        if (titleFont)
            ImGui::PushFont(titleFont, 0.0f);
        ImGui::TextColored(kAccent, "Protector of Earth Recomp");
        if (titleFont)
            ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
        const std::string game = s.channel == "release" && !s.wantedRef.empty() ? ", game " + s.wantedRef : std::string();
        ImGui::TextUnformatted("Ben 10: Protector of Earth (PS2), rebuilt as a native PC game from your own disc.");
        ImGui::Text("Launcher %s, %s channel%s", LAUNCHER_VERSION, s.channel.c_str(), game.c_str());
        ImGui::PopStyleColor();
        if (!s.updateNote.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.83f, 0.35f, 1.0f));
            ImGui::TextWrapped("%s", s.updateNote.c_str());
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (s.updateIsLauncher)
            {
                if (ImGui::SmallButton("Open the releases page"))
                    launcher::openWithSystem(launcher::kReleasesUrl);
            }
            else if (ImGui::SmallButton("Update now"))
            {
                setup.update();
                showLog = true;
            }
        }
        ImGui::Separator();

        const float logHeight = showLog ? vp->WorkSize.y * 0.32f : 0.0f;
        const float footer = ImGui::GetFrameHeightWithSpacing() * (s.busy || !s.error.empty() ? 3.2f : 1.4f) + logHeight;
        ImGui::BeginChild("##body", ImVec2(0, -footer), ImGuiChildFlags_None);

        // The install folder, its free space, and a button to choose another.
        const auto folderRow = [&](bool beforeInstall)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Install folder:");
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
            ImGui::TextUnformatted(s.root.c_str());
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::BeginDisabled(s.busy || s.running);
            if (ImGui::Button("Change..."))
                SDL_ShowOpenFolderDialog(onFolderPicked, nullptr, window, s.root.c_str(), false);
            ImGui::EndDisabled();
            if (s.freeGb >= 0.0)
            {
                const bool low = beforeInstall && s.freeGb < 20.0;
                ImGui::TextColored(low ? kRed : kGrey, "%.0f GB free there%s", s.freeGb,
                                   low ? ": the first install needs about 20 GB" : "");
            }
#ifdef _WIN32
            if (s.root.size() > Setup::kLongRootWarning)
                ImGui::TextColored(kRed, "This folder's path is long: the build can fail on Windows' path length "
                                         "limit. A short folder such as C:\\Games\\Ben10 is safer.");
#endif
            ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
            ImGui::TextWrapped(beforeInstall
                                   ? "The game, its source and its build go here; the launcher can stay anywhere."
                                   : "Choosing another folder moves nothing: the launcher uses what is there (another "
                                     "install, or a new one). To move this install, move its folder and choose it here.");
            ImGui::PopStyleColor();
        };

        if (!ready)
        {
            // ---- Setup -------------------------------------------------------
            ImGui::TextUnformatted("Setup");
            ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
            ImGui::TextWrapped("The game is built on this computer from your own copy of it: the first time takes about "
                               "20 to 60 minutes and 20 GB of disk space (the build tools included).");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            folderRow(true);
            ImGui::Spacing();

            ImGui::BeginChild("##steps", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
            statusLine(s.discReady, "1. Your game disc", s.discReady ? "ready" : s.discPath.empty() ? "Ben 10: Protector of Earth, USA (SLUS-21661), as a .iso image" : s.discPath);
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 160.0f);
            ImGui::BeginDisabled(s.busy);
            if (ImGui::Button("Choose .iso...", ImVec2(150.0f, 0)))
            {
                const SDL_DialogFileFilter filter{"PS2 disc image (*.iso)", "iso"};
                SDL_ShowOpenFileDialog(onIsoPicked, nullptr, window, &filter, 1, nullptr, false);
            }
            ImGui::EndDisabled();

            statusLine(s.toolsReady, "2. Build tools", s.toolsReady ? "installed" : "");
            if (!s.toolsReady && s.canInstallTools)
            {
                ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 160.0f);
                ImGui::BeginDisabled(s.busy);
                if (ImGui::Button("Install them", ImVec2(150.0f, 0)))
                {
                    setup.installTools();
                    showLog = true;
                }
                ImGui::EndDisabled();
            }
            ImGui::Indent(30.0f);
            for (const launcher::Tool &t : s.toolsReady ? std::vector<launcher::Tool>{} : s.tools)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, t.path.empty() ? kRed : kGrey);
                ImGui::TextWrapped("%s: %s", t.name.c_str(), t.detail.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::Unindent(30.0f);
            statusLine(s.sourceReady, "3. The source",
                       (s.sourceReady ? "" : "to download: ") + (s.wantedRef.empty() ? std::string("the newest release") : s.wantedRef));
            statusLine(s.built, "4. The game", s.built ? "built" : "to build");
            ImGui::EndChild();
            ImGui::Spacing();
            const bool canStart = !s.busy && (s.discReady || !s.discPath.empty());
            if (bigButton("Install", canStart, 220.0f))
            {
                setup.installAll();
                showLog = true;
            }
            if (!s.discReady && s.discPath.empty())
            {
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(kGrey, "Choose your disc image first.");
            }
        }
        else
        {
            // ---- Ready -------------------------------------------------------
            ImGui::Spacing();
            if (bigButton(s.running ? "Running..." : "Play", !s.running && !s.busy, 260.0f))
                setup.play();
            ImGui::Spacing();
            ImGui::BeginDisabled(s.busy);
            if (ImGui::Button("Saves folder"))
                launcher::openWithSystem(setup.savesFolder());
            ImGui::SameLine();
            if (ImGui::Button("Logs folder"))
                launcher::openWithSystem(setup.logsFolder());
            ImGui::SameLine();
            if (ImGui::Button("Report a bug"))
                openReport = true;
            ImGui::SameLine();
            if (ImGui::Button("Check for updates"))
                setup.refresh();
            ImGui::SameLine();
            if (ImGui::Button("Build again"))
            {
                setup.rebuild();
                showLog = true;
            }
            ImGui::EndDisabled();
            ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
            ImGui::TextWrapped("The game's options are in the game: PC Settings, in the pause and options menus. Its "
                               "saves are in the saves folder; each session's log in the logs folder. Something went "
                               "wrong? \"Report a bug\" sends a session's log with your description.");
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Options"))
        {
            int channel = s.channel == "release" ? 0 : 1;
            ImGui::BeginDisabled(s.busy);
            ImGui::SetNextItemWidth(ImGui::CalcTextSize("Development (newest changes)").x + ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2.0f);
            if (ImGui::Combo("Channel", &channel, "Release (tested)\0Development (newest changes)\0"))
                setup.setChannel(channel == 0 ? "release" : "development");
            ImGui::EndDisabled();
            if (ready)
            {
                ImGui::Spacing();
                folderRow(false);
            }
            else
            {
                // Reports of earlier sessions also while the game is not
                // installed (a build that broke after an update).
                ImGui::Spacing();
                if (ImGui::Button("Report a bug"))
                    openReport = true;
            }
        }
        ImGui::EndChild();

        // ---- Report a bug (a window over the rest) --------------------------------
        if (openReport)
        {
            report.open(setup);
            openReport = false;
        }
        report.draw(setup, s);

        // ---- Footer: progress, errors, log -------------------------------------
        if (s.busy)
        {
            ImGui::TextUnformatted(s.task.empty() ? "Working..." : s.task.c_str());
            const float t = float(SDL_GetTicks() % 1500) / 1500.0f;
            ImGui::ProgressBar(s.progress >= 0.0f ? s.progress : -t, ImVec2(-120.0f, 0.0f), s.progress >= 0.0f ? nullptr : "");
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(-1.0f, 0.0f)))
                setup.cancel();
        }
        else if (!s.error.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kRed);
            ImGui::TextWrapped("%s", s.error.c_str());
            ImGui::PopStyleColor();
        }
        if (ImGui::Button(showLog ? "Hide details" : "Show details"))
            showLog = !showLog;
        if (showLog)
        {
            ImGui::SameLine();
            if (ImGui::Button("Copy"))
            {
                std::string all;
                for (const std::string &l : logLines)
                    all += l + "\n";
                SDL_SetClipboardText(all.c_str());
            }
            ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
            ImGuiListClipper clip;
            clip.Begin(int(logLines.size()));
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
                {
                    const std::string &l = logLines[size_t(i)];
                    const bool bad = l.rfind("FAILED", 0) == 0 || l.find(": error") != std::string::npos ||
                                     l.find("error:") != std::string::npos;
                    const bool step = l.rfind("==", 0) == 0;
                    ImGui::PushStyleColor(ImGuiCol_Text, bad ? kRed : step ? kAccent : kGrey);
                    ImGui::TextUnformatted(l.c_str());
                    ImGui::PopStyleColor();
                }
            // Follow new lines while the view is at the bottom.
            if (scrollLog && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f)
                ImGui::SetScrollHereY(1.0f);
            ImGui::EndChild();
        }
        ImGui::End();

        ImGui::Render();
        SDL_SetRenderScale(renderer, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(renderer, 18, 20, 23, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
