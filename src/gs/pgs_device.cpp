// pgs_device.cpp: paraLLEl-GS on a Vulkan device made with Granite (decision D4, findings/27).
//
// WHAT IT IS FOR
//   The only file of the port that includes paraLLEl-GS's and Granite's
//   headers (see pgs_device.h for why). It creates the Vulkan instance and
//   device, the paraLLEl-GS interface on it, and turns the port's calls
//   into paraLLEl-GS calls: GIF data, the privileged registers, scanout,
//   and reading pictures and GS memory back to the CPU.
//
// HOW IT USES PARALLEL-GS (gs/gs_interface.hpp of the pinned commit)
//   - GSInterface::gif_transfer(path, data, size): GIF data. paraLLEl-GS
//     keeps a GIFtag in progress per path; the port hands it whole packets
//     (each starts with a GIFtag), all on path 3.
//   - get_priv_register_state().qwords_lo[2 * i]: privileged register i of
//     the 0x12000000 block (each register sits in its own 16-byte slot).
//   - vsync(VSyncInfo): runs the CRT circuits (PMODE, DISPFB, DISPLAY...)
//     and returns the picture as a Vulkan image (R8G8B8A8), left here in
//     TRANSFER_SRC layout to be copied back.
//   - map_vram_read(0, 4 MB): GS memory after the queued work; it flushes
//     and waits for the GPU itself.
//   GSInterface flushes on its own (flush_submit) and Granite's frame
//   contexts advance there; this file only adds its own readback command
//   buffers, waited for with a fence.
//
// OPTIONS KEPT AT PARALLEL-GS'S DEFAULTS
//   No super-sampling (1 sample per pixel), no hacks, progressive scan
//   forced and anti-blur on (the de-interlacing paraLLEl-GS recommends for
//   480i games). Enhancements come later, behind options (D4).

#include "gs/pgs_device.h"

#include "context.hpp"
#include "device.hpp"
#include "gs_interface.hpp"
#include "thread_id.hpp"
// After every header that can reach ps2_runtime.h: Granite's logging.hpp
// includes <windows.h>, whose EXCEPTION_* macros break ps2_runtime.h's enum.
#include "../host/vulkan_log_filter.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace ben10::pgs
{
    namespace
    {
        class ParallelGsDevice final : public Device
        {
        public:
            bool init(std::string &error, const Options &requested)
            {
                // The thread that creates the device is Granite's thread 0;
                // every later call comes from it (pgs_mirror.cpp's thread).
                vulkan_log::filterThisThread(); // no Granite start-up chatter in the log
                Util::register_thread_index(0);
                if (!Vulkan::Context::init_loader(nullptr))
                {
                    error = "no Vulkan loader (vulkan-1.dll / libvulkan.so.1)";
                    return false;
                }
                m_context = std::make_unique<Vulkan::Context>();
                m_context->set_num_thread_indices(1);
                // The flags the paraLLEl-GS sandbox asks for; Granite only
                // turns on what the driver has.
                if (!m_context->init_instance_and_device(nullptr, 0, nullptr, 0,
                                                         Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT))
                {
                    error = "no usable Vulkan device";
                    return false;
                }
                m_device = std::make_unique<Vulkan::Device>();
                m_device->set_context(*m_context);
                m_device->init_frame_contexts(4);

                // Super-sampling: a power of two from 1 to 16; paraLLEl-GS
                // clamps it to what the GPU supports
                // (GSRenderer::get_max_supported_super_sampling).
                uint32_t samples = 1;
                while (samples < 16u && samples * 2u <= requested.superSampling)
                    samples *= 2u;
                ParallelGS::GSOptions options = {};
                options.super_sampling = static_cast<ParallelGS::SuperSampling>(samples);
                options.super_sampled_textures = requested.superSampledTextures && samples > 1u;
                if (!m_gs.init(m_device.get(), options))
                {
                    if (samples == 1u)
                    {
                        error = "paraLLEl-GS refused the device (its minimum requirements are listed in its README)";
                        return false;
                    }
                    // Try once more without super-sampling.
                    samples = 1u;
                    options = {};
                    if (!m_gs.init(m_device.get(), options))
                    {
                        error = "paraLLEl-GS refused the device (its minimum requirements are listed in its README)";
                        return false;
                    }
                }
                m_options.superSampling = samples;
                m_options.superSampledTextures = options.super_sampled_textures;
                // Twice the resolution needs at least 4 samples per pixel.
                m_options.highResolution = requested.highResolution && samples >= 4u;
                const auto &props = m_device->get_gpu_properties();
                m_description = std::string(props.deviceName) + ", Vulkan " +
                                std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." +
                                std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + "." +
                                std::to_string(VK_API_VERSION_PATCH(props.apiVersion)) +
                                ", driver " + std::to_string(props.driverVersion);
                return true;
            }

            ~ParallelGsDevice() override
            {
                // GSInterface first (member order), then the device, then the
                // instance: each depends on the next.
                if (m_device)
                    m_device->wait_idle();
            }

            std::string description() const override { return m_description; }
            Options options() const override { return m_options; }

            void gif(const uint8_t *data, size_t sizeBytes) override
            {
                // Whole quadwords only; a stray tail would desynchronise the
                // GIFtag parser.
                sizeBytes &= ~size_t(15);
                if (sizeBytes != 0)
                    m_gs.gif_transfer(3, data, sizeBytes);
            }

            void privileged(const uint64_t (&regs)[kPrivilegedCount]) override
            {
                auto &priv = m_gs.get_priv_register_state();
                for (size_t i = 0; i < kPrivilegedCount; ++i)
                    priv.qwords_lo[i * 2] = regs[i];
            }

            bool scanout(uint32_t field, bool readBack, Frame &out) override
            {
                Vulkan::ImageHandle image = vsync(field);
                if (!image)
                    return false;
                if (!readBack)
                    return true;
                Readback copy = startReadback(*image);
                finishReadback(copy, out);
                return true;
            }

            bool scanoutAsync(uint32_t field, Frame &ready, bool &readyValid) override
            {
                // The previous field's copy has had a whole VBlank to finish:
                // take it first, then queue this field's.
                readyValid = false;
                if (m_pending.buffer)
                {
                    finishReadback(m_pending, ready);
                    m_pending = {};
                    readyValid = true;
                }
                Vulkan::ImageHandle image = vsync(field);
                if (!image)
                    return false;
                m_pending = startReadback(*image);
                return true;
            }

            uint64_t lastReadbackWaitMicros() const override { return m_lastWaitMicros; }

            void writeVram(const uint8_t *vram, size_t sizeBytes) override
            {
                constexpr size_t kVramBytes = 4u * 1024u * 1024u;
                const size_t bytes = std::min(sizeBytes, kVramBytes);
                if (bytes == 0)
                    return;
                auto *dst = static_cast<uint8_t *>(m_gs.map_vram_write(0, bytes));
                std::memcpy(dst, vram, bytes);
                m_gs.end_vram_write(0, bytes);
            }

            void readVram(std::vector<uint8_t> &out) override
            {
                constexpr size_t kVramBytes = 4u * 1024u * 1024u;
                const auto *vram = static_cast<const uint8_t *>(m_gs.map_vram_read(0, kVramBytes));
                out.assign(vram, vram + kVramBytes);
            }

        private:
            // A copy of a scanout image into host memory, in flight.
            struct Readback
            {
                Vulkan::BufferHandle buffer;
                Vulkan::Fence fence;
                uint32_t width = 0;
                uint32_t height = 0;
            };

            // One field of the CRT circuits; null when nothing is displayed.
            Vulkan::ImageHandle vsync(uint32_t field)
            {
                ParallelGS::VSyncInfo info = {};
                info.phase = field & 1u;
                info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                info.dst_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
                info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
                info.force_progressive = true; // also needed by high_resolution_scanout
                info.anti_blur = true;
                info.high_resolution_scanout = m_options.highResolution;
                // Submit the queued work first, as paraLLEl-GS's own dump
                // player does (dump/gs_dump_parser.cpp: flush, then vsync):
                // its vsync assumes everything before it was flushed.
                // Without it, work was submitted only under pressure
                // (findings/30 s.7).
                m_gs.flush();
                // The handle keeps the image alive while its copy is recorded.
                return m_gs.vsync(info).image;
            }

            // Records and submits the copy of `image` into a host-visible
            // buffer, signalled by a fence; does not wait.
            Readback startReadback(const Vulkan::Image &image)
            {
                Readback copy;
                copy.width = image.get_width();
                copy.height = image.get_height();
                Vulkan::BufferCreateInfo bufferInfo = {};
                bufferInfo.domain = Vulkan::BufferDomain::CachedHost;
                bufferInfo.size = VkDeviceSize(copy.width) * copy.height * 4u;
                bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                copy.buffer = m_device->create_buffer(bufferInfo);
                auto cmd = m_device->request_command_buffer();
                cmd->copy_image_to_buffer(*copy.buffer, image, 0, {0, 0, 0}, {copy.width, copy.height, 1}, 0, 0,
                                          {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
                cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
                m_device->submit(cmd, &copy.fence);
                return copy;
            }

            // Waits for the copy (timed) and reads the picture out.
            void finishReadback(Readback &copy, Frame &out)
            {
                const auto start = std::chrono::steady_clock::now();
                copy.fence->wait();
                m_lastWaitMicros = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now() - start)
                                                .count());
                out.width = copy.width;
                out.height = copy.height;
                const auto *pixels = static_cast<const uint32_t *>(
                    m_device->map_host_buffer(*copy.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
                out.rgba.assign(pixels, pixels + size_t(out.width) * out.height);
                m_device->unmap_host_buffer(*copy.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
            }

            // Destroyed bottom-up: the GS interface, then the device, then
            // the context.
            std::unique_ptr<Vulkan::Context> m_context;
            std::unique_ptr<Vulkan::Device> m_device;
            ParallelGS::GSInterface m_gs;
            std::string m_description;
            Options m_options;
            Readback m_pending;            // scanoutAsync's copy in flight
            uint64_t m_lastWaitMicros = 0;
        };
    }

    std::unique_ptr<Device> Device::create(std::string &error, const Options &options)
    {
        auto device = std::make_unique<ParallelGsDevice>();
        if (!device->init(error, options))
            return nullptr;
        return device;
    }
}
