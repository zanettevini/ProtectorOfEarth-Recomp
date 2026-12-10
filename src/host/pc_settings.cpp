// pc_settings.cpp: the PC Settings menu (see pc_settings.h, findings/41).
//
// THE GAME'S PAUSE STATE
//   The game's pause menu runs a script that calls ass_PauseTextures
//   (0x00170A20) with 1 when it opens and 0 when it closes: the function
//   stores (argument != 0) in the game object (0x00266C70) at +0x74, so
//   the word at 0x00266CE4 is 1 while the game is paused. Found by
//   comparing copies of the EE RAM (BEN10_RAM_DUMP, tools/analyzer/
//   ram_diff.py) playing, paused and playing again, and reading the one
//   function that writes the word (findings/41 s.2).
//
// THE RENDERER
//   Dear ImGui's triangles drawn with Granite on the presenter's device:
//   one vertex and one index allocation per frame (the command buffer's
//   ring), a scissor per draw command, the texture of each command (the
//   font atlas, created and updated from ImGui's texture requests:
//   ImGuiBackendFlags_RendererHasTextures), alpha blended over the picture.

#include "host/pc_settings.h"

#include "settings/live_settings.h"

#include "ps2_host_sdl3.h" // ps2HostFullscreen, ps2HostSetFullscreen
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"

#include "command_buffer.hpp"
#include "device.hpp"

#include "overlay_frag.h"
#include "overlay_vert.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl3.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace ben10::host
{
    namespace
    {
        // Game object +0x74: 1 while the game is paused (ass_PauseTextures,
        // see above).
        constexpr uint32_t kPausedFlag = 0x00266CE4u;

        // For the appliers registered here (window thread).
        PS2Runtime *g_runtime = nullptr;

        bool applyFullscreen(const std::string &value)
        {
            ps2HostSetFullscreen(!value.empty() && value != "0");
            return true;
        }

        bool applyFilter(const std::string &value)
        {
            if (!g_runtime)
                return false;
            // "auto": what the GS mode picked (settings::automaticFilter).
            const bool linear = value == "auto" ? settings::automaticFilter() : (value == "linear" || value == "bilinear");
            g_runtime->setPresentationFilter(linear);
            return true;
        }

        // Any key or gamepad button still held (the game's input stays
        // blocked until none is).
        bool anyInputHeld()
        {
            int count = 0;
            const bool *keys = SDL_GetKeyboardState(&count);
            for (int i = 0; keys && i < count; ++i)
            {
                if (keys[i])
                    return true;
            }
            int pads = 0;
            SDL_JoystickID *ids = SDL_GetGamepads(&pads);
            bool held = false;
            for (int i = 0; ids && i < pads && !held; ++i)
            {
                SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i]);
                for (int b = 0; pad && b < SDL_GAMEPAD_BUTTON_COUNT && !held; ++b)
                    held = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(b));
                // Triggers count as buttons in the game (L2/R2).
                held = held || (pad && (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000 ||
                                        SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000));
            }
            SDL_free(ids);
            return held;
        }

        bool SDLCALL watchEvents(void *userData, SDL_Event *event);
    }

    struct PcSettings::State
    {
        SDL_Window *window = nullptr;
        Vulkan::Program *program = nullptr;
        ImGuiContext *context = nullptr;
        bool sdlBackend = false;
        bool trace = false;

        // Events from the watch, until update().
        std::mutex eventLock;
        std::vector<SDL_Event> events;

        bool open = false;
        bool releaseWait = false; // closed, the game waits for every key and button to be let go
        bool paused = false;
        bool focusFirst = false;  // the first row gets the keyboard/gamepad focus
        float uiScale = 0.0f;
        ImGuiStyle baseStyle;

        // Changed since the menu opened (variable -> value), saved on close.
        std::map<std::string, std::string> changed;
        bool restartNeeded = false;
        std::string status;

        // ImGui's textures: TexID = index + 1.
        std::vector<Vulkan::ImageHandle> textures;
        std::vector<ImTextureData *> pendingTextures;

        void queue(const SDL_Event &event)
        {
            std::lock_guard<std::mutex> lock(eventLock);
            if (events.size() < 4096)
                events.push_back(event);
        }

        void setScale(float scale)
        {
            if (scale == uiScale)
                return;
            uiScale = scale;
            ImGuiStyle &style = ImGui::GetStyle();
            style = baseStyle;
            style.ScaleAllSizes(scale);
            style.FontScaleMain = scale;
        }

        void openMenu()
        {
            open = true;
            focusFirst = true;
            changed.clear();
            restartNeeded = false;
            status.clear();
            settings::setGameInputBlocked(true);
            std::fprintf(stderr, "[pc-settings] open\n");
        }

        void closeMenu()
        {
            open = false;
            releaseWait = true; // input stays blocked until everything is released
            if (!changed.empty())
            {
                std::vector<std::pair<std::string, std::string>> list(changed.begin(), changed.end());
                std::string error;
                if (!settings::save(list, error))
                    std::fprintf(stderr, "[pc-settings] not saved: %s\n", error.c_str());
            }
            changed.clear();
            std::fprintf(stderr, "[pc-settings] closed\n");
        }
    };

    namespace
    {
        bool SDLCALL watchEvents(void *userData, SDL_Event *event)
        {
            static_cast<PcSettings::State *>(userData)->queue(*event);
            return true; // the event stays in SDL's queue for the host
        }

        void makeStyle(ImGuiStyle &style)
        {
            ImGui::StyleColorsDark(&style);
            style.WindowRounding = 8.0f;
            style.FrameRounding = 4.0f;
            style.GrabRounding = 4.0f;
            style.WindowBorderSize = 2.0f;
            style.WindowPadding = ImVec2(18.0f, 14.0f);
            style.ItemSpacing = ImVec2(10.0f, 8.0f);
            // A green accent over dark grey.
            ImVec4 *c = style.Colors;
            const ImVec4 green(0.38f, 0.82f, 0.16f, 1.00f);
            const ImVec4 greenDim(0.22f, 0.50f, 0.10f, 1.00f);
            c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.07f, 0.06f, 0.94f);
            c[ImGuiCol_Border] = green;
            c[ImGuiCol_TitleBg] = greenDim;
            c[ImGuiCol_TitleBgActive] = greenDim;
            c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.17f, 0.13f, 1.00f);
            c[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.30f, 0.16f, 1.00f);
            c[ImGuiCol_FrameBgActive] = greenDim;
            c[ImGuiCol_Button] = ImVec4(0.16f, 0.30f, 0.10f, 1.00f);
            c[ImGuiCol_ButtonHovered] = greenDim;
            c[ImGuiCol_ButtonActive] = green;
            c[ImGuiCol_Header] = ImVec4(0.16f, 0.30f, 0.10f, 1.00f);
            c[ImGuiCol_HeaderHovered] = greenDim;
            c[ImGuiCol_HeaderActive] = green;
            c[ImGuiCol_CheckMark] = green;
            c[ImGuiCol_SliderGrab] = green;
            c[ImGuiCol_Separator] = greenDim;
            c[ImGuiCol_NavCursor] = green;
            c[ImGuiCol_PopupBg] = ImVec4(0.08f, 0.10f, 0.08f, 0.98f);
        }
    }

    PcSettings::PcSettings() = default;

    PcSettings::~PcSettings()
    {
        stop();
    }

    bool PcSettings::start(SDL_Window *window, Vulkan::Device &device, std::string &why)
    {
        if (const char *off = std::getenv("BEN10_PC_SETTINGS"); off && off[0] == '0')
        {
            why = "BEN10_PC_SETTINGS=0";
            return false;
        }
        auto state = std::make_unique<State>();
        state->window = window;
        state->trace = std::getenv("BEN10_TRACE_PC_SETTINGS") != nullptr;

        Vulkan::ResourceLayout vertex;
        Vulkan::ResourceLayout fragment;
        vertex.input_mask = 0x7u;          // position, UV, colour
        vertex.push_constant_size = 16u;   // scale, translate
        fragment.output_mask = 1u;
        fragment.sets[0].sampled_image_mask = 1u; // binding 0: the texture
        fragment.sets[0].fp_mask = 1u;
        fragment.sets[0].meta[0].array_size = 1;
        state->program = device.request_program(kOverlayVert, sizeof(kOverlayVert), kOverlayFrag, sizeof(kOverlayFrag),
                                                &vertex, &fragment);
        if (!state->program)
        {
            why = "the menu's shaders did not load";
            return false;
        }

        IMGUI_CHECKVERSION();
        state->context = ImGui::CreateContext();
        ImGui::SetCurrentContext(state->context);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr; // no imgui.ini: the options live in ben10_poe.ini
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.BackendRendererName = "ben10_granite";
        io.Fonts->AddFontDefaultVector();
        makeStyle(state->baseStyle);
        ImGui::GetStyle() = state->baseStyle;
        if (!ImGui_ImplSDL3_InitForVulkan(window))
        {
            ImGui::DestroyContext(state->context);
            why = "Dear ImGui's SDL3 backend did not start";
            return false;
        }
        state->sdlBackend = true;
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
        SDL_AddEventWatch(&watchEvents, state.get());

        settings::registerApplier("BEN10_FULLSCREEN", &applyFullscreen);
        settings::registerApplier("BEN10_PRESENT_FILTER", &applyFilter);

        m_state = std::move(state);
        std::fprintf(stderr, "[pc-settings] ready: F1, or the gamepad's Back button in the pause menu\n");
        return true;
    }

    void PcSettings::update(PS2Runtime *runtime, bool linearFilter)
    {
        State *s = m_state.get();
        if (!s)
            return;
        g_runtime = runtime;
        ImGui::SetCurrentContext(s->context);

        // The game's pause state (see the top of the file).
        bool paused = false;
        if (runtime)
        {
            if (const uint8_t *word = getConstMemPtr(runtime->memory().getRDRAM(), kPausedFlag))
            {
                uint32_t value = 0;
                std::memcpy(&value, word, sizeof(value));
                paused = value != 0u;
            }
        }
        if (paused != s->paused && s->trace)
            std::fprintf(stderr, "[pc-settings] game %s\n", paused ? "paused" : "running");
        s->paused = paused;

        // The events since the last frame: the menu's own keys, then (while
        // open) Dear ImGui's.
        std::vector<SDL_Event> events;
        {
            std::lock_guard<std::mutex> lock(s->eventLock);
            events.swap(s->events);
        }
        // A popup (an open choice list) takes Esc and B itself.
        const bool popupOpen = s->open && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
        bool toggle = false;
        for (const SDL_Event &event : events)
        {
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
            {
                if (event.key.scancode == SDL_SCANCODE_F1)
                    toggle = true;
                else if (event.key.scancode == SDL_SCANCODE_ESCAPE && s->open && !popupOpen)
                    toggle = true;
            }
            else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK &&
                     (s->open || s->paused))
            {
                toggle = true;
            }
            if (s->open && s->sdlBackend)
                ImGui_ImplSDL3_ProcessEvent(&event);
        }
        if (toggle)
        {
            if (s->open)
                s->closeMenu();
            else
                s->openMenu();
        }
        if (!s->open && s->releaseWait && !anyInputHeld())
        {
            s->releaseWait = false;
            settings::setGameInputBlocked(false);
        }

        const bool showHint = !s->open && s->paused;
        if (!s->open && !showHint)
            return;

        ImGui_ImplSDL3_NewFrame();
        ImGuiIO &io = ImGui::GetIO();
        s->setScale(std::clamp(io.DisplaySize.y / 720.0f, 1.0f, 3.0f));
        ImGui::NewFrame();

        if (showHint)
        {
            // A line under the game's pause menu.
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - 12.0f * s->uiScale),
                                    ImGuiCond_Always, ImVec2(0.5f, 1.0f));
            ImGui::SetNextWindowBgAlpha(0.75f);
            ImGui::Begin("##pc-settings-hint", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoSavedSettings);
            ImGui::TextUnformatted("PC Settings: F1 or Back");
            ImGui::End();
        }
        else
        {
            const ImVec2 size(std::min(io.DisplaySize.x - 20.0f, 640.0f * s->uiScale),
                              std::min(io.DisplaySize.y - 20.0f, 600.0f * s->uiScale));
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(size, ImGuiCond_Always);
            ImGui::Begin("PC Settings", nullptr,
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoSavedSettings);
            ImGui::TextDisabled("Options of the PC version. * = from the next start.");

            const float footer = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetStyle().ItemSpacing.y;
            ImGui::BeginChild("##options", ImVec2(0.0f, -footer), ImGuiChildFlags_NavFlattened);
            const char *section = nullptr;
            bool first = true;
            for (const settings::Option &option : settings::options())
            {
                if (!option.label || option.choices.empty())
                    continue;
                if (!section || std::strcmp(section, option.section) != 0)
                {
                    section = option.section;
                    ImGui::SeparatorText(section);
                }
                // The value shown: the window's own state where the port
                // knows it better than the variable (F11).
                std::string value = settings::current(option);
                if (std::strcmp(option.variable, "BEN10_FULLSCREEN") == 0)
                    value = ps2HostFullscreen() ? "1" : "0";
                else if (std::strcmp(option.variable, "BEN10_PRESENT_FILTER") == 0 && value == "bilinear")
                    value = "linear"; // the first menu wrote this name
                int selected = -1;
                for (size_t i = 0; i < option.choices.size(); ++i)
                {
                    if (value == option.choices[i].value)
                        selected = int(i);
                }
                const bool live = settings::live(option);
                ImGui::PushID(option.variable);
                ImGui::AlignTextToFramePadding();
                ImGui::Text("%s%s", option.label, live ? "" : " *");
                if (ImGui::IsItemHovered() && option.help)
                    ImGui::SetTooltip("%s", option.help);
                ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.5f);
                ImGui::SetNextItemWidth(-1.0f);
                if (first && s->focusFirst)
                {
                    ImGui::SetKeyboardFocusHere();
                    s->focusFirst = false;
                }
                first = false;
                const char *preview = selected >= 0 ? option.choices[size_t(selected)].label : value.c_str();
                if (ImGui::BeginCombo("##value", preview))
                {
                    for (size_t i = 0; i < option.choices.size(); ++i)
                    {
                        const bool isSelected = int(i) == selected;
                        if (ImGui::Selectable(option.choices[i].label, isSelected) && !isSelected)
                        {
                            const std::string newValue = option.choices[i].value;
                            const bool now = settings::change(option, newValue);
                            s->changed[option.variable] = newValue;
                            s->restartNeeded = s->restartNeeded || !now;
                        }
                        if (isSelected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                if (option.help)
                    ImGui::TextDisabled("%s", option.help);
                if (settings::fromEnvironment(option))
                    ImGui::TextDisabled("Set by the environment (a .bat file): it wins at the next start.");
                ImGui::PopID();
            }
            ImGui::EndChild();

            ImGui::Separator();
            if (s->restartNeeded)
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Restart the game for the changes marked *.");
            else
                ImGui::TextDisabled("Saved to ben10_poe.ini when the menu closes.");
            bool close = ImGui::Button("Close");
            ImGui::SameLine();
            ImGui::TextDisabled("Esc / Back / B");
            // The gamepad's B (Dear ImGui's "cancel") closes the menu when
            // no choice list is open.
            close = close || (!popupOpen && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false));
            if (close)
                s->closeMenu();
            ImGui::End();
        }
        ImGui::Render();
    }

    void PcSettings::upload(Vulkan::Device &device)
    {
        State *s = m_state.get();
        if (!s)
            return;
        ImGui::SetCurrentContext(s->context);
        ImDrawData *data = ImGui::GetDrawData();
        if (!data || !data->Textures)
            return;
        for (ImTextureData *texture : *data->Textures)
        {
            if (texture->Status == ImTextureStatus_OK || texture->Status == ImTextureStatus_Destroyed)
                continue;
            if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 2)
            {
                const ImTextureID id = texture->GetTexID();
                if (id != ImTextureID_Invalid && id <= s->textures.size())
                    s->textures[size_t(id - 1)].reset();
                texture->SetTexID(ImTextureID_Invalid);
                texture->SetStatus(ImTextureStatus_Destroyed);
                continue;
            }
            if (texture->Status == ImTextureStatus_WantCreate || texture->Status == ImTextureStatus_WantUpdates)
            {
                // The whole texture, again for an update (the atlas changes
                // rarely: a new glyph size).
                std::vector<uint32_t> rgba(size_t(texture->Width) * size_t(texture->Height));
                if (texture->Format == ImTextureFormat_RGBA32)
                {
                    std::memcpy(rgba.data(), texture->GetPixels(), rgba.size() * 4u);
                }
                else // Alpha8: white with that alpha
                {
                    const uint8_t *alpha = static_cast<const uint8_t *>(texture->GetPixels());
                    for (size_t i = 0; i < rgba.size(); ++i)
                        rgba[i] = 0x00FFFFFFu | (uint32_t(alpha[i]) << 24);
                }
                auto info = Vulkan::ImageCreateInfo::immutable_2d_image(unsigned(texture->Width), unsigned(texture->Height),
                                                                         VK_FORMAT_R8G8B8A8_UNORM);
                Vulkan::ImageInitialData initial = {rgba.data(), 0, 0};
                Vulkan::ImageHandle image = device.create_image(info, &initial);
                if (!image)
                    continue; // asked again next frame
                ImTextureID id = texture->GetTexID();
                if (id == ImTextureID_Invalid)
                {
                    s->textures.push_back(image);
                    id = ImTextureID(s->textures.size());
                }
                else
                {
                    s->textures[size_t(id - 1)] = image;
                }
                texture->SetTexID(id);
                texture->SetStatus(ImTextureStatus_OK);
            }
        }
    }

    void PcSettings::render(Vulkan::CommandBuffer &cmd, unsigned width, unsigned height)
    {
        State *s = m_state.get();
        if (!s)
            return;
        ImGui::SetCurrentContext(s->context);
        ImDrawData *data = ImGui::GetDrawData();
        if (!data || !data->Valid || data->TotalVtxCount == 0 || width == 0 || height == 0)
            return;
        // Only what update() built this frame (it returns early while the
        // menu and the hint are both hidden).
        if (!s->open && !s->paused)
            return;

        cmd.set_opaque_state();
        cmd.set_program(s->program);
        cmd.set_depth_test(false, false);
        cmd.set_cull_mode(VK_CULL_MODE_NONE);
        cmd.set_blend_enable(true);
        cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                              VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
        cmd.set_blend_op(VK_BLEND_OP_ADD);
        cmd.set_primitive_topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);

        VkViewport viewport = {};
        viewport.width = float(width);
        viewport.height = float(height);
        viewport.maxDepth = 1.0f;
        cmd.set_viewport(viewport);

        // Every list's vertices and indices in one allocation each.
        auto *vertices = static_cast<ImDrawVert *>(
            cmd.allocate_vertex_data(0, size_t(data->TotalVtxCount) * sizeof(ImDrawVert), sizeof(ImDrawVert)));
        auto *indices = static_cast<ImDrawIdx *>(cmd.allocate_index_data(
            size_t(data->TotalIdxCount) * sizeof(ImDrawIdx), sizeof(ImDrawIdx) == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32));
        for (const ImDrawList *list : data->CmdLists)
        {
            std::memcpy(vertices, list->VtxBuffer.Data, size_t(list->VtxBuffer.Size) * sizeof(ImDrawVert));
            std::memcpy(indices, list->IdxBuffer.Data, size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
            vertices += list->VtxBuffer.Size;
            indices += list->IdxBuffer.Size;
        }
        cmd.set_vertex_attrib(0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, pos));
        cmd.set_vertex_attrib(1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, uv));
        cmd.set_vertex_attrib(2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ImDrawVert, col));

        // Menu points to clip space.
        float transform[4];
        transform[0] = 2.0f / data->DisplaySize.x;
        transform[1] = 2.0f / data->DisplaySize.y;
        transform[2] = -1.0f - data->DisplayPos.x * transform[0];
        transform[3] = -1.0f - data->DisplayPos.y * transform[1];
        cmd.push_constants(transform, 0, sizeof(transform));

        const ImVec2 origin = data->DisplayPos;
        const ImVec2 scale = data->FramebufferScale;
        uint32_t globalVertex = 0;
        uint32_t globalIndex = 0;
        for (const ImDrawList *list : data->CmdLists)
        {
            for (const ImDrawCmd &command : list->CmdBuffer)
            {
                if (command.UserCallback)
                    continue; // none are used (ImDrawCallback_ResetRenderState included)
                const float x0 = std::max(0.0f, (command.ClipRect.x - origin.x) * scale.x);
                const float y0 = std::max(0.0f, (command.ClipRect.y - origin.y) * scale.y);
                const float x1 = std::min(float(width), (command.ClipRect.z - origin.x) * scale.x);
                const float y1 = std::min(float(height), (command.ClipRect.w - origin.y) * scale.y);
                if (x1 <= x0 || y1 <= y0)
                    continue;
                const ImTextureID id = command.GetTexID();
                if (id == ImTextureID_Invalid || id > s->textures.size() || !s->textures[size_t(id - 1)])
                    continue;
                VkRect2D scissor = {};
                scissor.offset.x = int32_t(x0);
                scissor.offset.y = int32_t(y0);
                scissor.extent.width = uint32_t(x1 - x0);
                scissor.extent.height = uint32_t(y1 - y0);
                cmd.set_scissor(scissor);
                cmd.set_texture(0, 0, s->textures[size_t(id - 1)]->get_view(), Vulkan::StockSampler::LinearClamp);
                cmd.draw_indexed(command.ElemCount, 1, command.IdxOffset + globalIndex,
                                 int32_t(command.VtxOffset + globalVertex), 0);
            }
            globalVertex += uint32_t(list->VtxBuffer.Size);
            globalIndex += uint32_t(list->IdxBuffer.Size);
        }
    }

    void PcSettings::stop()
    {
        State *s = m_state.get();
        if (!s)
            return;
        SDL_RemoveEventWatch(&watchEvents, s);
        settings::setGameInputBlocked(false);
        ImGui::SetCurrentContext(s->context);
        if (s->sdlBackend)
            ImGui_ImplSDL3_Shutdown();
        // The textures go with the state (before the presenter's device).
        for (ImTextureData *texture : ImGui::GetPlatformIO().Textures)
        {
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
        ImGui::DestroyContext(s->context);
        s->textures.clear();
        g_runtime = nullptr;
        m_state.reset();
    }
}
