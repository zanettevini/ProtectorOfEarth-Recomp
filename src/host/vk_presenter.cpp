// vk_presenter.cpp: the window's Vulkan presenter (see vk_presenter.h,
// findings/38).
//
// HOW IT HOOKS IN
//   PS2Recomp's SDL3 host (patch 0106) creates the window (SDL_WINDOW_VULKAN)
//   and calls this presenter on the window thread: start() once, present()
//   once per loop, stop() at the end. A false from start() or present()
//   makes the host draw with SDL's 2D renderer instead.
//
// THE FRAME
//   Granite's WSI owns the swapchain (FIFO, vertical sync: the loop runs at
//   the display's refresh rate) on a Vulkan device of its own, created on
//   the window thread (Granite thread index 0 of that thread). Each frame
//   draws one triangle over a viewport that keeps the picture's aspect
//   ratio (PS2Runtime::setDisplayAspect), black around it, nearest or
//   bilinear (setPresentationFilter). The picture is:
//     - the native renderer's shared image (when the source says sharing
//       is on and the newest picture is a shared one): imported once per
//       image (Vulkan external memory, a dedicated allocation, the same
//       creation parameters as the renderer's), acquired from the external
//       queue family in READ_ONLY_OPTIMAL (the renderer released it
//       so), after a wait on its imported ready semaphore;
//     - otherwise the runtime's newest pixels, uploaded to an image of the
//       picture's size.
//   When a shared picture stops being shown, an exportable binary
//   semaphore is signalled after that frame's submission and handed to the
//   source: the renderer waits on it before its next copy into that image.
//
// VERTICAL SYNC WHILE THE GAME RUNS
//   The PC Settings screen (src/menus/, findings/41, 44) can switch it: the
//   request is applied with set_present_mode before the next begin_frame.
//
// OPTIONS (environment)
//   BEN10_PRESENTER=sdl   no presenter: SDL's 2D renderer draws the pixels
//   BEN10_VSYNC=0         present without waiting for the display (may tear)

#include "host/vk_presenter.h"

#include "settings/live_settings.h"

#include "ps2_host_presenter.h"
#include "ps2_runtime.h"

#include "context.hpp"
#include "device.hpp"
#include "thread_id.hpp"
#include "wsi.hpp"
// After every header that can reach ps2_runtime.h: Granite's logging.hpp
// includes <windows.h>, whose EXCEPTION_* macros break ps2_runtime.h's enum.
#include "vulkan_log_filter.h"

#include "blit_frag.h"
#include "blit_vert.h"

#include <atomic>
#include <cmath>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ben10::host
{
    namespace
    {
        // Set by the native renderer when it starts (at start or when the
        // PC Settings menu switches to it, findings/49): read by the window
        // thread.
        std::atomic<SharedPictureSource *> g_sharedSource{nullptr};
        SharedPictureSource *currentSource() { return g_sharedSource.load(std::memory_order_acquire); }
        Vulkan::WSI *g_wsi = nullptr; // for the vertical sync applier (window thread)
        PictureAreaListener g_areaListener = nullptr;

        // The PC Settings screen's vertical sync: asked from any thread
        // (the in-game screen runs on the game thread), applied by the
        // window thread before its next begin_frame (Granite then recreates
        // the swapchain). -1: nothing asked.
        std::atomic<int> g_pendingVsync{-1};
        bool applyVsync(const std::string &value)
        {
            if (!g_wsi)
                return false;
            g_pendingVsync.store(value.size() > 0 && value[0] == '0' ? 0 : 1, std::memory_order_relaxed);
            return true;
        }

        Vulkan::ExternalHandle::NativeHandle nativeHandle(intptr_t handle)
        {
#ifdef _WIN32
            return reinterpret_cast<Vulkan::ExternalHandle::NativeHandle>(handle);
#else
            return static_cast<Vulkan::ExternalHandle::NativeHandle>(handle);
#endif
        }

        bool handleValid(intptr_t handle)
        {
#ifdef _WIN32
            return handle != 0 && handle != -1;
#else
            return handle >= 0;
#endif
        }

        // Granite's window-system interface on the SDL window. Input is the
        // host's business: the input calls do nothing.
        class SdlPlatform final : public Vulkan::WSIPlatform
        {
        public:
            explicit SdlPlatform(SDL_Window *window) : m_window(window)
            {
                refresh();
                resize = false;
            }

            VkSurfaceKHR create_surface(VkInstance instance, VkPhysicalDevice) override
            {
                VkSurfaceKHR surface = VK_NULL_HANDLE;
                if (!SDL_Vulkan_CreateSurface(m_window, instance, nullptr, &surface))
                {
                    std::fprintf(stderr, "[host] SDL_Vulkan_CreateSurface failed: %s\n", SDL_GetError());
                    return VK_NULL_HANDLE;
                }
                refresh();
                return surface;
            }

            void destroy_surface(VkInstance instance, VkSurfaceKHR surface) override
            {
                SDL_Vulkan_DestroySurface(instance, surface, nullptr);
            }

            std::vector<const char *> get_instance_extensions() override
            {
                Uint32 count = 0;
                const char *const *names = SDL_Vulkan_GetInstanceExtensions(&count);
                if (!names)
                    return {};
                return {names, names + count};
            }

            uint32_t get_surface_width() override { return m_width; }
            uint32_t get_surface_height() override { return m_height; }
            bool alive(Vulkan::WSI &) override { return true; }
            void poll_input() override {}
            void poll_input_async(Granite::InputTrackerHandler *) override {}

            // Only reached if the window became minimised between the
            // check in present() and the swapchain's creation: wait for it
            // to have a size again (events stay queued for the host).
            void block_until_wsi_forward_progress(Vulkan::WSI &) override
            {
                for (int i = 0; i < 500 && !refresh(); ++i)
                {
                    SDL_PumpEvents();
                    SDL_Delay(10);
                }
                resize = true;
            }

            // Window thread, each frame: the drawable size; a new one asks
            // the WSI for a new swapchain. False while it has no size.
            bool refresh()
            {
                int width = 0;
                int height = 0;
                SDL_GetWindowSizeInPixels(m_window, &width, &height);
                if (width <= 0 || height <= 0)
                    return false;
                if (unsigned(width) != m_width || unsigned(height) != m_height)
                {
                    m_width = unsigned(width);
                    m_height = unsigned(height);
                    resize = true;
                }
                return true;
            }

        private:
            SDL_Window *m_window;
            unsigned m_width = 0;
            unsigned m_height = 0;
        };

        class Presenter final : public PS2HostPresenter
        {
        public:
            bool start(SDL_Window *window, std::string &why) override
            {
                m_window = window;
                Util::register_thread_index(0); // Granite's thread 0 of this (the window's) thread
                vulkan_log::filterThisThread(); // no Granite start-up or swapchain chatter in the log
                if (!Vulkan::Context::init_loader(nullptr))
                {
                    why = "no Vulkan loader (vulkan-1.dll / libvulkan.so.1)";
                    return false;
                }
                m_platform = std::make_unique<SdlPlatform>(window);
                m_wsi = std::make_unique<Vulkan::WSI>();
                m_wsi->set_platform(m_platform.get());
                // Bytes through unchanged, as the PS2 sent them to the TV.
                m_wsi->set_backbuffer_format(Vulkan::BackbufferFormat::UNORM);
                const char *vsync = std::getenv("BEN10_VSYNC");
                const bool waitForDisplay = !(vsync && vsync[0] == '0');
                m_wsi->set_present_mode(waitForDisplay ? Vulkan::PresentMode::SyncToVBlank
                                                       : Vulkan::PresentMode::UnlockedMaybeTear);
                Vulkan::Context::SystemHandles handles = {};
                if (!m_wsi->init_context_from_platform(1, handles))
                {
                    why = "no Vulkan device can draw into the window";
                    m_wsi.reset();
                    return false;
                }
                if (!m_wsi->init_device() || !m_wsi->init_surface_swapchain())
                {
                    why = "the window's Vulkan swapchain could not be made";
                    m_wsi.reset();
                    return false;
                }
                Vulkan::Device &device = m_wsi->get_device();

                Vulkan::ResourceLayout vertex;
                Vulkan::ResourceLayout fragment;
                fragment.output_mask = 1u;
                fragment.sets[0].sampled_image_mask = 1u; // binding 0: the picture
                fragment.sets[0].fp_mask = 1u;
                fragment.sets[0].meta[0].array_size = 1;
                m_program = device.request_program(kBlitVert, sizeof(kBlitVert), kBlitFrag, sizeof(kBlitFrag), &vertex,
                                                   &fragment);
                if (!m_program)
                {
                    why = "the presenter's shaders did not load";
                    m_wsi.reset();
                    return false;
                }

                // Who this device is: the native renderer shares pictures
                // only with the same GPU.
                const auto &features = device.get_device_features();
                m_identity.available = features.supports_external;
                std::memcpy(m_identity.uuid, features.vk11_props.deviceUUID, sizeof(m_identity.uuid));
                std::memcpy(m_identity.luid, features.vk11_props.deviceLUID, sizeof(m_identity.luid));
                m_identity.luidValid = features.vk11_props.deviceLUIDValid == VK_TRUE;

                g_wsi = m_wsi.get();
                settings::registerApplier("BEN10_VSYNC", &applyVsync);

                std::fprintf(stderr, "[host] presenter: Vulkan on %s, %ux%u, %s\n",
                             device.get_gpu_properties().deviceName, m_platform->get_surface_width(),
                             m_platform->get_surface_height(),
                             waitForDisplay ? "vertical sync (BEN10_VSYNC=0 turns it off)" : "no vertical sync");
                return true;
            }

            bool present(const Frame &frame) override
            {
                Vulkan::Device &device = m_wsi->get_device();

                // Minimised: nothing to draw into. The pictures wait.
                if ((SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED) != 0u || !m_platform->refresh())
                {
                    SDL_Delay(10);
                    return true;
                }

                // Sharing with the native renderer, decided once its device exists.
                if (currentSource() && !m_sharingDecided)
                {
                    bool decided = false;
                    m_sharing = currentSource()->decideSharing(m_identity, decided);
                    m_sharingDecided = decided;
                }

                if (currentSource())
                    currentSource()->waitForPicture(4u);

                // Which picture this frame shows.
                int releaseSlot = -1;
                bool acquireShared = false;
                int state = 0;
                if (currentSource() && m_sharing)
                {
                    uint32_t slot = 0;
                    native::SharedPicture shared;
                    state = currentSource()->takeShared(slot, shared);
                    if (state == 2)
                    {
                        std::string why;
                        if (importPicture(device, slot, shared, why))
                        {
                            if (m_shownSlot >= 0 && m_shownSlot != int(slot))
                                releaseSlot = m_shownSlot;
                            m_shownSlot = int(slot);
                            acquireShared = true;
                        }
                        else
                        {
                            closeSharedHandle(shared.memoryHandle);
                            closeSharedHandle(shared.readyHandle);
                            stopSharing(device, why);
                            state = 0;
                        }
                    }
                    else if (state == 1 && m_shownSlot < 0)
                    {
                        state = 0; // nothing shared shown yet
                    }
                }
                if (state == 0 && m_shownSlot >= 0)
                {
                    releaseSlot = m_shownSlot; // pixels from now (e.g. nothing displayed: black)
                    m_shownSlot = -1;
                }
                if (state == 0 && frame.pixels && frame.runtime &&
                    frame.pixels(*frame.runtime, m_pixels, m_pixelWidth, m_pixelHeight))
                    m_pixelsPending = true;

                // The picture area (see setPictureAreaListener): the
                // rectangle a picture of the display's aspect fills; the
                // PS2's 640x448 ratio when the game sets none.
                {
                    int pixelWidth = 0, pixelHeight = 0;
                    SDL_GetWindowSizeInPixels(m_window, &pixelWidth, &pixelHeight);
                    const float screenWidth = float(std::max(0, pixelWidth));
                    const float screenHeight = float(std::max(0, pixelHeight));
                    const float aspect = frame.displayAspect > 0.0f ? frame.displayAspect : 640.0f / 448.0f;
                    const float areaHeight = std::min(screenHeight, screenWidth / aspect);
                    const uint32_t width = uint32_t(std::lround(areaHeight * aspect));
                    const uint32_t height = uint32_t(std::lround(areaHeight));
                    if (width != m_areaWidth || height != m_areaHeight)
                    {
                        m_areaWidth = width;
                        m_areaHeight = height;
                        m_areaFrames = 0;
                    }
                    else if (m_areaFrames < 30u && ++m_areaFrames == 30u && g_areaListener && width > 0u && height > 0u &&
                             (width != m_reportedWidth || height != m_reportedHeight))
                    {
                        m_reportedWidth = width;
                        m_reportedHeight = height;
                        g_areaListener(width, height);
                    }
                }

                if (const int vsync = g_pendingVsync.exchange(-1, std::memory_order_relaxed); vsync >= 0)
                    m_wsi->set_present_mode(vsync ? Vulkan::PresentMode::SyncToVBlank
                                                  : Vulkan::PresentMode::UnlockedMaybeTear);

                if (!m_wsi->begin_frame())
                    return false;
                Vulkan::CommandBufferHandle cmd = device.request_command_buffer();

                const Vulkan::Image *picture = nullptr;
                if (m_shownSlot >= 0)
                {
                    picture = m_slots[m_shownSlot].image.get();
                    if (acquireShared)
                        cmd->acquire_image_barrier(*picture, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                                                   VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                                                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                }
                else
                {
                    if (m_pixelsPending)
                        uploadPixels(device, *cmd);
                    picture = m_pixelImage.get();
                }

                Vulkan::RenderPassInfo rp = device.get_swapchain_render_pass(Vulkan::SwapchainRenderPass::ColorOnly);
                rp.clear_attachments = 1u;
                rp.clear_color[0].float32[0] = 0.0f;
                rp.clear_color[0].float32[1] = 0.0f;
                rp.clear_color[0].float32[2] = 0.0f;
                rp.clear_color[0].float32[3] = 1.0f;
                cmd->begin_render_pass(rp);
                if (picture)
                {
                    const float screenWidth = float(device.get_swapchain_view().get_image().get_width());
                    const float screenHeight = float(device.get_swapchain_view().get_image().get_height());
                    const float srcWidth = float(std::max(1u, picture->get_width()));
                    const float srcHeight = float(std::max(1u, picture->get_height()));
                    const float aspect = frame.displayAspect > 0.0f ? frame.displayAspect : srcWidth / srcHeight;
                    const float dstHeight = std::min(screenHeight, screenWidth / aspect);
                    const float dstWidth = dstHeight * aspect;
                    VkViewport viewport = {};
                    viewport.x = (screenWidth - dstWidth) * 0.5f;
                    viewport.y = (screenHeight - dstHeight) * 0.5f;
                    viewport.width = dstWidth;
                    viewport.height = dstHeight;
                    viewport.minDepth = 0.0f;
                    viewport.maxDepth = 1.0f;
                    cmd->set_viewport(viewport);
                    cmd->set_quad_state();
                    cmd->set_program(m_program);
                    cmd->set_texture(0, 0, picture->get_view(),
                                     frame.linearFilter ? Vulkan::StockSampler::LinearClamp
                                                        : Vulkan::StockSampler::NearestClamp);
                    cmd->set_primitive_topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                    cmd->draw(3);
                }
                cmd->end_render_pass();
                device.submit(cmd);

                // Nothing submitted from now reads the previous shared
                // picture: its done semaphore is signalled after this.
                if (releaseSlot >= 0)
                    releasePicture(device, uint32_t(releaseSlot));

                return m_wsi->end_frame();
            }

            void stop() override
            {
                if (!m_wsi)
                    return;
                m_wsi->get_device().wait_idle();
                if (currentSource())
                    currentSource()->presenterStopping();
                g_wsi = nullptr;
                for (auto &slot : m_slots)
                    slot.image.reset();
                m_pixelImage.reset();
                m_wsi->teardown();
                m_wsi.reset();
                m_platform.reset();
            }

        private:
            struct Imported
            {
                Vulkan::ImageHandle image;
            };

            bool importPicture(Vulkan::Device &device, uint32_t slot, native::SharedPicture &picture, std::string &why)
            {
                if (slot >= native::kSharedSlots)
                {
                    why = "bad slot";
                    return false;
                }
                if (picture.newImage)
                {
                    // The renderer's creation parameters exactly (an import
                    // must match them), with its memory.
                    auto info = Vulkan::ImageCreateInfo::render_target(picture.width, picture.height,
                                                                         VK_FORMAT_R8G8B8A8_UNORM);
                    info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                    info.misc = Vulkan::IMAGE_MISC_EXTERNAL_MEMORY_BIT;
                    info.external.memory_handle_type = Vulkan::ExternalHandle::get_opaque_memory_handle_type();
                    info.external.handle = nativeHandle(picture.memoryHandle);
                    picture.memoryHandle = -1; // Granite's import consumes it
                    m_slots[slot].image = device.create_image(info);
                    if (!m_slots[slot].image)
                    {
                        why = "importing the picture's memory failed";
                        return false;
                    }
                }
                if (!m_slots[slot].image)
                {
                    why = "a picture for an image never imported";
                    return false;
                }
                Vulkan::Semaphore ready = device.request_semaphore_external(
                    VK_SEMAPHORE_TYPE_BINARY, Vulkan::ExternalHandle::get_opaque_semaphore_handle_type());
                Vulkan::ExternalHandle handle;
                handle.semaphore_handle_type = Vulkan::ExternalHandle::get_opaque_semaphore_handle_type();
                handle.handle = nativeHandle(picture.readyHandle);
                if (!ready || !ready->import_from_handle(handle))
                {
                    why = "importing the picture's ready semaphore failed";
                    return false; // readyHandle is closed by the caller
                }
                picture.readyHandle = -1; // consumed by the import
                device.add_wait_semaphore(Vulkan::CommandBuffer::Type::Generic, std::move(ready),
                                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, true);
                if (++m_sharedShown == 1u)
                    std::fprintf(stderr, "[host] presenter: first picture straight from the native renderer's GPU memory\n");
                return true;
            }

            void releasePicture(Vulkan::Device &device, uint32_t slot)
            {
                if (!currentSource())
                    return;
                Vulkan::Semaphore done = device.request_semaphore_external(
                    VK_SEMAPHORE_TYPE_BINARY, Vulkan::ExternalHandle::get_opaque_semaphore_handle_type());
                if (!done)
                {
                    stopSharing(device, "no exportable semaphore for a finished picture");
                    return;
                }
                device.submit_empty(Vulkan::CommandBuffer::Type::Generic, nullptr, done.get());
                const Vulkan::ExternalHandle handle = done->export_to_handle();
#ifdef _WIN32
                const intptr_t value = reinterpret_cast<intptr_t>(handle.handle);
#else
                const intptr_t value = intptr_t(handle.handle);
#endif
                if (!handleValid(value))
                {
                    stopSharing(device, "exporting a finished picture's semaphore failed");
                    return;
                }
                currentSource()->releaseShared(slot, value);
            }

            // An import or export failed: pixels from now. What the source
            // still holds is left to it (its slots are no longer used).
            void stopSharing(Vulkan::Device &, const std::string &why)
            {
                m_sharing = false;
                m_shownSlot = -1;
                if (currentSource())
                    currentSource()->sharingFailed(why);
            }

            void uploadPixels(Vulkan::Device &device, Vulkan::CommandBuffer &cmd)
            {
                m_pixelsPending = false;
                if (m_pixelWidth == 0u || m_pixelHeight == 0u ||
                    m_pixels.size() < size_t(m_pixelWidth) * m_pixelHeight * 4u)
                    return;
                if (!m_pixelImage || m_pixelImage->get_width() != m_pixelWidth ||
                    m_pixelImage->get_height() != m_pixelHeight)
                {
                    auto info = Vulkan::ImageCreateInfo::immutable_2d_image(m_pixelWidth, m_pixelHeight,
                                                                             VK_FORMAT_R8G8B8A8_UNORM);
                    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                    info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                    info.levels = 1;
                    m_pixelImage = device.create_image(info);
                    if (!m_pixelImage)
                        return;
                }
                cmd.image_barrier(*m_pixelImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                                  VK_ACCESS_2_TRANSFER_WRITE_BIT);
                void *destination = cmd.update_image(*m_pixelImage);
                std::memcpy(destination, m_pixels.data(), size_t(m_pixelWidth) * m_pixelHeight * 4u);
                cmd.image_barrier(*m_pixelImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                                  VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            }

            SDL_Window *m_window = nullptr;
            // The picture area (setPictureAreaListener).
            uint32_t m_areaWidth = 0, m_areaHeight = 0, m_areaFrames = 0;
            uint32_t m_reportedWidth = 0, m_reportedHeight = 0;
            // The platform outlives the WSI (declared first, destroyed last).
            std::unique_ptr<SdlPlatform> m_platform;
            std::unique_ptr<Vulkan::WSI> m_wsi;
            Vulkan::Program *m_program = nullptr;
            native::SharedDevice m_identity;

            Vulkan::ImageHandle m_pixelImage;
            std::vector<uint8_t> m_pixels;
            uint32_t m_pixelWidth = 0;
            uint32_t m_pixelHeight = 0;
            bool m_pixelsPending = false;

            Imported m_slots[native::kSharedSlots];
            int m_shownSlot = -1; // the shared picture the last frame drew
            bool m_sharing = false;
            bool m_sharingDecided = false;
            uint64_t m_sharedShown = 0;
        };
    }

    void installPresenter(PS2Runtime &runtime)
    {
        if (const char *choice = std::getenv("BEN10_PRESENTER"); choice && std::strcmp(choice, "sdl") == 0)
        {
            std::fprintf(stderr, "[host] BEN10_PRESENTER=sdl: SDL's 2D renderer draws the picture\n");
            return;
        }
        // Never destroyed: the host calls stop() before the window goes.
        static Presenter *presenter = new Presenter();
        runtime.setHostPresenter(presenter);
    }

    void setPictureAreaListener(PictureAreaListener listener)
    {
        g_areaListener = listener;
    }

    void setSharedPictureSource(SharedPictureSource *source)
    {
        g_sharedSource.store(source, std::memory_order_release);
    }

    void closeSharedHandle(intptr_t handle)
    {
        if (!handleValid(handle))
            return;
#ifdef _WIN32
        CloseHandle(reinterpret_cast<HANDLE>(handle));
#else
        close(int(handle));
#endif
    }
}
