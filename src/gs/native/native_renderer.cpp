// native_renderer.cpp: draws recorded GS frames with Vulkan through Granite (decision D19).
//
// WHAT IT DOES (native_renderer.h for the interface, findings/33 for what
// the game asks of the GS)
//   - Surfaces: one Vulkan image per GS buffer the game draws into, found
//     by address. GS memory is organised in pages of 64 pixels wide (32
//     lines for 32-bit and Z24/Z32 formats, 64 for 16-bit ones), FBW pages
//     per row; a buffer whose address lies inside another one with the
//     same width, a whole number of page rows further, is that buffer
//     from a lower line (rowOffset). Colour surfaces are
//     R16G16B16A16_SFLOAT holding RGB / 255 and alpha / 128 (prim.frag),
//     depth surfaces D32_SFLOAT holding Z * 2^-32.
//   - The tricks of findings/33 s.4: colour drawn at a depth surface's
//     address writes that depth (the game's depth clear); a host upload
//     into a surface's pages ends that surface (the pages hold the upload
//     now).
//   - Textures: a CPU copy of GS memory kept by replaying the uploads
//     through a GSCpuBackend that never draws, decoded per texture (PSMCT32,
//     PSMCT24, PSMCT16, PSMT8, PSMT4 with the CLUT) into a cache checked
//     again when an upload changed the texture's pages (texture_memory.h,
//     findings/79). A texture at a colour surface's address samples that
//     surface.
//   - Pixels: GS blending as Vulkan blend factors (the alpha scale makes
//     As a plain SRC_ALPHA, prim.frag), alpha test and AFAIL as one or two
//     draws, depth test GEQUAL/GREATER/ALWAYS/NEVER, FBMSK as a colour
//     write mask.
//
// NOT DONE YET (D19 steps 3-5): presentation (PMODE/DISPFB), dithering and
// 16-bit quantisation of PSMCT16 buffers, fog, mipmaps, points and lines.

#include "gs/native/native_renderer.h"

#include "diagnostics/hitch_log.h"
#include "gs/native/gap_closer.h"
#include "gs/native/gpu_share.h"
#include "gs/native/motion_worker.h"
#include "gs/native/pipeline_store.h"
#include "gs/native/smooth_clock.h"
#include "runtime/ps2_draw_source.h"
#include "gs/native/texture_memory.h"

#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_memory.h"

#include "context.hpp"
#include "device.hpp"
#include "thread_id.hpp"
// After every header that can reach ps2_runtime.h: Granite's logging.hpp
// includes <windows.h>, whose EXCEPTION_* macros break ps2_runtime.h's enum.
#include "../../host/vulkan_log_filter.h"
#include "gs/native/edge_smoother.h"
#include "gs/native/gpu_times.h"

#include "present_frag.h"
#include "present_vert.h"
#include "prim_frag.h"
#include "prim_frag_tex.h"
#include "prim_vert.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <cstring>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ben10::native
{
    namespace
    {
        constexpr uint32_t kVramBytes = 4u * 1024u * 1024u;
        constexpr uint32_t kSurfaceLines = 512u; // PS2 lines kept per surface

        // The push constants of prim_constants.glsl, same layout.
        struct PushConstants
        {
            float scale[2];
            float invTargetSize[2];
            float rowOffset;
            uint32_t flags;
            float alphaRef;
            float sourceScale;   // x; sourceScaleY below
            float textureSize[2];
            float regionMin[2];
            float regionMax[2];
            float sourceOffset[2];
            uint32_t dimx[2];
            float lodK;
            float lodScale;
            uint32_t mipInfo;
            float lodBias;
            float sourceScaleY;
        };
        static_assert(sizeof(PushConstants) == 92, "prim_constants.glsl layout");

        // present.frag's push constants.
        struct PresentConstants
        {
            float offset1[2];
            float offset2[2];
            float scale1[2];
            float scale2[2];
            uint32_t flags;
            float alp;
            float pad[2];
            float background[4];
        };
        static_assert(sizeof(PresentConstants) == 64, "present.frag layout");

        constexpr uint32_t FLAG_ATE = 1u << 3;
        constexpr uint32_t FLAG_ATST_INVERT = 1u << 4;
        constexpr uint32_t FLAG_TFX_SHIFT = 5u;
        constexpr uint32_t FLAG_TCC = 1u << 7;
        constexpr uint32_t FLAG_FST = 1u << 8;
        constexpr uint32_t FLAG_WMS_SHIFT = 9u;
        constexpr uint32_t FLAG_WMT_SHIFT = 11u;
        constexpr uint32_t FLAG_LINEAR = 1u << 13;
        constexpr uint32_t FLAG_SOURCE_RT = 1u << 14;
        constexpr uint32_t FLAG_FBA = 1u << 15;
        constexpr uint32_t FLAG_DEST16 = 1u << 16;
        constexpr uint32_t FLAG_DITHER = 1u << 17;
        constexpr uint32_t FLAG_SPRITE = 1u << 18; // prim_constants.glsl

        // Closing the gaps between polygons above 1x (gap_closer.h,
        // findings/65 s.6-11). Sprites (2D, edge-aligned, findings/43) keep
        // their edges. Off unless BEN10_NATIVE_CLOSE_GAPS=1.
        bool closeGapsEnabled()
        {
            static const bool enabled = []
            {
                const char *value = std::getenv("BEN10_NATIVE_CLOSE_GAPS");
                return value && value[0] == '1';
            }();
            return enabled;
        }

        // How far the outlines move, in target pixels: 1.0, or
        // BEN10_NATIVE_CLOSE_GAPS_PX (0.1-3). 0.6 left the wide top of each
        // gap in the Grand Canyon sky; 1.0 closed it (findings/65 s.10-11).
        float closeGapsAmount()
        {
            static const float amount = []
            {
                const char *value = std::getenv("BEN10_NATIVE_CLOSE_GAPS_PX");
                float parsed = value ? static_cast<float>(std::atof(value)) : 0.0f;
                return (parsed >= 0.1f && parsed <= 3.0f) ? parsed : 1.0f;
            }();
            return amount;
        }

        bool isIndexedPsm(uint32_t psm)
        {
            return psm == 0x13u || psm == 0x14u || psm == 0x1Bu || psm == 0x24u || psm == 0x2Cu;
        }

        // Lines per page for a buffer format (GS manual 8.1: 32-bit pages
        // are 64x32, 16-bit 64x64).
        uint32_t pageLines(uint32_t psm)
        {
            switch (psm)
            {
            case 0x02u: // CT16
            case 0x0Au: // CT16S
            case 0x32u: // Z16
            case 0x3Au: // Z16S
                return 64u;
            default:
                return 32u;
            }
        }

        // The pages (2048-word units) an image of `width` x `height` pixels
        // of format `psm` covers from block `block`, `bw` 64-pixel units
        // wide: [first, end). Conservative (one page more). Page sizes in
        // pixels (GS manual 8.1): 32-bit 64x32, 16-bit 64x64, PSMT8 128x64,
        // PSMT4 128x128.
        void pageRange(uint32_t block, uint32_t bw, uint32_t psm, uint32_t height, uint32_t &first, uint32_t &end)
        {
            uint32_t pageWidth = 64u, pageHeight = 32u;
            switch (psm)
            {
            case 0x02u: case 0x0Au: case 0x32u: case 0x3Au: pageHeight = 64u; break;
            case 0x13u: case 0x1Bu: pageWidth = 128u; pageHeight = 64u; break;
            case 0x14u: case 0x24u: case 0x2Cu: pageWidth = 128u; pageHeight = 128u; break;
            default: break;
            }
            const uint32_t perRow = std::max(1u, (std::max(1u, bw) * 64u) / pageWidth);
            const uint32_t rows = (height + pageHeight - 1u) / pageHeight;
            first = block / 32u;
            end = first + rows * perRow + 1u;
        }

        float halfToFloat(uint16_t h)
        {
            const uint32_t sign = (h >> 15) & 1u;
            const uint32_t exponent = (h >> 10) & 0x1Fu;
            const uint32_t mantissa = h & 0x3FFu;
            float value;
            if (exponent == 0u)
                value = std::ldexp(static_cast<float>(mantissa), -24);
            else if (exponent == 31u)
                value = mantissa ? NAN : INFINITY;
            else
                value = std::ldexp(static_cast<float>(mantissa | 0x400u), static_cast<int>(exponent) - 25);
            return sign ? -value : value;
        }

        uint32_t toByte(float v) { return static_cast<uint32_t>(std::clamp(std::lround(v), 0l, 255l)); }

        // Granite needs each shader's resource layout when SPIR-V
        // reflection is not built in (paraLLEl-GS's standalone build).
        Vulkan::ResourceLayout vertexLayout()
        {
            Vulkan::ResourceLayout layout;
            layout.input_mask = 0x1Fu; // locations 0-4 (prim.vert)
            layout.push_constant_size = sizeof(PushConstants);
            return layout;
        }
        Vulkan::ResourceLayout fragmentLayout(bool textured)
        {
            Vulkan::ResourceLayout layout;
            layout.output_mask = 1u;
            layout.push_constant_size = sizeof(PushConstants);
            if (textured)
            {
                layout.sets[0].sampled_image_mask = 1u; // set 0 binding 0: uTexture
                layout.sets[0].fp_mask = 1u;
                layout.sets[0].meta[0].array_size = 1;
            }
            return layout;
        }

        struct Surface : std::enable_shared_from_this<Surface>
        {
            bool depth = false;
            uint32_t base = 0;  // page
            uint32_t fbw = 0;   // pages per row
            uint32_t psm = 0;
            uint32_t lines = kSurfaceLines;
            uint32_t width = 0; // target pixels
            uint32_t height = 0;
            Vulkan::ImageHandle image;
            uint32_t usedLines = 0;   // lines drawn into so far (for uploads that end it)
            bool initialized = false; // cleared once before first use
            bool sampled = false;     // in READ_ONLY_OPTIMAL (else ATTACHMENT_OPTIMAL)
            uint64_t lastUse = 0;
            bool fresh = true;        // made, and no draw into it kept yet (Smooth Motion)
            bool stale = false;       // a twin: the game's surface was drawn into without it

            uint32_t pages() const { return fbw * ((lines + pageLines(psm) - 1u) / pageLines(psm)); }
            uint32_t usedPages() const { return fbw * ((usedLines + pageLines(psm) - 1u) / pageLines(psm)); }
        };

        // One draw with everything its GS state led to: the surfaces, the
        // texture. What is left is Vulkan's (GraniteRenderer::issue), so a
        // game frame can be drawn again without the GS memory it was made
        // from (Smooth Motion, findings/82).
        struct ResolvedDraw
        {
            const DrawKey *key = nullptr;
            Surface *colour = nullptr;
            Surface *depth = nullptr;
            Surface *source = nullptr; // a surface used as the texture
            uint32_t colourRow = 0;
            uint32_t depthRow = 0;
            uint32_t sourceRow = 0;
            uint32_t count = 0;
            bool fill = false;         // colour drawn at a depth buffer's address: into `colour`, a depth surface
            Vulkan::ImageHandle texture;
        };

        // A game frame kept to be drawn again: from the first draw after a
        // copy to the display to the end of the next copy.
        struct GameFrame
        {
            struct Target
            {
                std::shared_ptr<Surface> real;
                bool written = false;
            };
            struct Draw
            {
                uint32_t key = 0; // in `keys`
                uint32_t first = 0;
                uint32_t count = 0;
                int32_t colour = -1; // in `targets`
                int32_t depth = -1;
                int32_t source = -1;
                uint32_t colourRow = 0;
                uint32_t depthRow = 0;
                uint32_t sourceRow = 0;
                bool fill = false;
                bool freshColour = false; // the first draw into a surface just made
                bool freshDepth = false;
                Vulkan::ImageHandle texture;
            };
            MotionFrame motion;
            std::vector<DrawKey> keys;
            std::vector<Draw> draws;
            std::vector<Target> targets;
            uint64_t regs[15] = {};
            uint64_t serial = 0;
            SmoothClock::Times times;
            bool drawn = false;   // into the twins, at least once
            bool counted = false; // its readiness told to the clock

            void clear()
            {
                motion.clear();
                keys.clear();
                draws.clear();
                targets.clear();
                times = SmoothClock::Times{};
                drawn = counted = false;
            }
        };

        struct DecodedTexture
        {
            Vulkan::ImageHandle image;
            uint64_t lastUse = 0;
            uint64_t contentHash = 0; // the texture's pages of GS memory when decoded
            uint64_t checkedAt = 0;   // PageWrites::now() when they last had that hash
        };

        // A texture whose GS memory holds something else now, kept in case
        // the same contents come back (GraniteRenderer::texture).
        struct ReplacedTexture
        {
            Vulkan::ImageHandle image;
            uint64_t lastUse = 0;
            uint64_t bytes = 0;
        };
        constexpr uint64_t kReplacedTextureBytes = 32ull << 20; // at most, all together
        constexpr uint64_t kReplacedTextureFrames = 8u;         // and not used for so long

        // The primitives' vertex layout (prim.vert).
        void setVertexFormat(Vulkan::CommandBuffer &cmd)
        {
            cmd.set_vertex_attrib(0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, x));
            cmd.set_vertex_attrib(1, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, depth));
            cmd.set_vertex_attrib(2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, rgba));
            cmd.set_vertex_attrib(3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, s));
            cmd.set_vertex_attrib(4, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u));
        }

        // A primitive's pipeline state in two halves: what every draw with
        // the program shares, then the key's part. Draws and the pipelines
        // compiled ahead both go through here, so a key always means the
        // same pipeline.
        void setBaseState(Vulkan::CommandBuffer &cmd, Vulkan::Program *program)
        {
            cmd.set_opaque_state();
            cmd.set_cull_mode(VK_CULL_MODE_NONE);
            cmd.set_primitive_topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
            cmd.set_program(program);
            setVertexFormat(cmd);
        }
        void setKeyState(Vulkan::CommandBuffer &cmd, const PipelineKey &key)
        {
            cmd.set_depth_test(key.depthTest, key.depthWrite);
            cmd.set_depth_compare(static_cast<VkCompareOp>(key.depthCompare));
            cmd.set_blend_enable(key.blend);
            // Alpha is written as As, unblended (the GS writes the source
            // alpha). Without blending too: Granite's hash takes the factors
            // either way, and a draw's first pass (alpha test) must not
            // leave its own for the second.
            cmd.set_blend_factors(static_cast<VkBlendFactor>(key.src), key.blend ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO,
                                  static_cast<VkBlendFactor>(key.dst), VK_BLEND_FACTOR_ZERO);
            cmd.set_blend_op(static_cast<VkBlendOp>(key.op), VK_BLEND_OP_ADD);
            cmd.set_color_write_mask(key.writeMask);
        }

        double steadySeconds()
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // Pipelines compiled before a draw needs them, and the pipeline file
        // (pipeline_store.h, findings/75). Its thread compiles the states of
        // the file and then the common ones while the game starts, then
        // writes the file a few seconds after new states were drawn. The
        // renderer never waits for it: a draw whose pipeline is not there
        // yet compiles it itself, as before.
        class PipelineKeeper
        {
        public:
            ~PipelineKeeper() { stop(); }

            // Before the first command buffer: they take the device's
            // pipeline cache with them. `file` empty: no file.
            void openFile(Vulkan::Device &device, const std::string &file)
            {
                m_device = &device;
                if (file.empty())
                    return;
                const VkPhysicalDeviceProperties &gpu = device.get_gpu_properties();
                const uint32_t ids[3] = {gpu.vendorID, gpu.deviceID, gpu.driverVersion};
                m_deviceTag = fnv1a(ids, sizeof(ids));
                m_deviceTag = fnv1a(gpu.pipelineCacheUUID, sizeof(gpu.pipelineCacheUUID), m_deviceTag);
                m_deviceTag = fnv1a(kPrimVert, sizeof(kPrimVert), m_deviceTag);
                m_deviceTag = fnv1a(kPrimFrag, sizeof(kPrimFrag), m_deviceTag);
                m_deviceTag = fnv1a(kPrimFragTextured, sizeof(kPrimFragTextured), m_deviceTag);
                m_deviceTag = fnv1a(kPresentVert, sizeof(kPresentVert), m_deviceTag);
                m_deviceTag = fnv1a(kPresentFrag, sizeof(kPresentFrag), m_deviceTag);
                m_file = std::make_unique<PipelineFile>(file);
                m_trial = std::make_unique<PipelineTrial>(file + ".starting");
                PipelineFile::Contents contents;
                m_fileThere = m_file->read(m_deviceTag, contents);
                m_fileKeys = std::move(contents.keys);
                m_driverData = std::move(contents.driverData);
                m_verdict = m_trial->start(m_deviceTag, !m_driverData.empty());
                // The driver checks its data too (Granite: the cache's UUID
                // and a hash); data it does not want gives an empty cache.
                const bool use = m_verdict == PipelineTrial::Verdict::Everything;
                m_driverBytes = use ? m_driverData.size() : 0u;
                m_haveCache = (use && device.init_pipeline_cache(m_driverData.data(), m_driverData.size())) ||
                              device.init_pipeline_cache(nullptr, 0);
                if (!m_haveCache)
                    std::fprintf(stderr, "[gs-native] no pipeline cache from this driver\n");
            }

            // `ahead` false: nothing is compiled ahead (the file is still kept).
            void start(Vulkan::Program *program, Vulkan::Program *programTextured, bool ahead)
            {
                m_keysRead = m_fileKeys.size();
                if (m_verdict == PipelineTrial::Verdict::Nothing || m_verdict == PipelineTrial::Verdict::OtherCopy)
                    ahead = false;
                if (m_verdict == PipelineTrial::Verdict::Nothing)
                    std::fprintf(stderr, "[gs-native] pipelines: the last %u runs stopped while they were being made: none "
                                         "ahead of time until the driver changes. Delete %s to try again\n",
                                 PipelineTrial::kStoppedRuns, m_trial->name().c_str());
                else if (m_verdict == PipelineTrial::Verdict::OtherCopy)
                    std::fprintf(stderr, "[gs-native] pipelines: none ahead of time in this run (another copy of the game "
                                         "is starting, or one stopped seconds ago while making them)\n");
                else if (m_verdict == PipelineTrial::Verdict::NoDriverData)
                    std::fprintf(stderr, "[gs-native] pipelines: the last run stopped while they were being made: this "
                                         "time without the driver's cache in %s\n",
                                 m_file->name().c_str());
                else if (m_verdict == PipelineTrial::Verdict::NeverDriverData)
                    std::fprintf(stderr, "[gs-native] pipelines: without a driver's cache until the driver changes (%u runs "
                                         "stopped while it was read). Delete %s to try again\n",
                                 PipelineTrial::kStoppedRuns, m_trial->name().c_str());
                if (ahead)
                    describe(program, programTextured);
                m_known.insert(m_fileKeys.begin(), m_fileKeys.end());
                for (const Ahead &a : m_ahead)
                    m_covered.insert(a.key);
                if (m_file || !m_ahead.empty())
                    m_thread = std::thread([this] { run(); });
            }

            // The renderer goes away (tools; the game's never does).
            void stop()
            {
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    m_quit = true;
                }
                m_wake.notify_all();
                if (m_thread.joinable())
                {
                    m_thread.join();
                    write(true);
                }
                closing();
            }

            // The game is being closed normally: any thread, once or more.
            // The program ends soon and may end in the middle of a
            // compilation, so nobody waits for the thread: it finds the file
            // closed when it gets there. Waits at most for a write of the
            // file in progress. New states are saved with the driver data
            // the file had.
            void closing()
            {
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    m_quit = true;
                }
                m_wake.notify_all();
                std::lock_guard<std::mutex> lock(m_fileLock);
                if (!m_file || m_closed)
                    return;
                m_trial->finish(false); // nothing when the thread got through
                takeNewKeys();
                if (m_unsaved)
                    writeFile();
                m_closed = true;
            }

            // The renderer's thread, before each draw: true when no draw
            // used this pipeline before.
            bool drawing(uint32_t key)
            {
                uint32_t &recent = m_recent[(key * 0x9E3779B1u) >> 24];
                if (recent == key + 1u)
                    return false;
                recent = key + 1u;
                if (!m_drawn.insert(key).second)
                    return false;
                std::lock_guard<std::mutex> lock(m_lock);
                m_taken.insert(key); // the thread below need not compile it any more
                m_newKeys.push_back(key);
                return true;
            }

            // The first draw with a key took this long: most of it is the
            // driver, when the pipeline was not there.
            void firstDraw(uint32_t key, double milliseconds)
            {
                if (milliseconds < 4.0 || m_slowLogged >= 32u)
                    return;
                ++m_slowLogged;
                std::fprintf(stderr, "[gs-native] pipeline made while drawing: %.1f ms (%s; key %07x)\n", milliseconds,
                             PipelineKey::unpack(key).text().c_str(), key);
            }

        private:
            struct Ahead
            {
                uint32_t key;
                Vulkan::DeferredPipelineCompile state;
            };

            // The states to compile, as Granite describes a pipeline: read
            // from a command buffer that is thrown away. No pipeline is made
            // here.
            void describe(Vulkan::Program *program, Vulkan::Program *programTextured)
            {
                std::vector<uint32_t> keys = m_fileKeys;
                std::unordered_set<uint32_t> seen(keys.begin(), keys.end());
                // A file from before findings/80 knows only one of the two
                // passes such a draw can meet.
                for (const uint32_t key : m_fileKeys)
                    if (const uint32_t inside = insideDepthPass(key); seen.insert(inside).second)
                        keys.push_back(inside);
                for (const uint32_t key : commonPipelines())
                    if (seen.insert(key).second)
                        keys.push_back(key);
                // A pipeline depends on its targets' formats, not on their size.
                const auto colour = m_device->create_image(
                    Vulkan::ImageCreateInfo::render_target(16, 16, VK_FORMAT_R16G16B16A16_SFLOAT));
                const auto depth =
                    m_device->create_image(Vulkan::ImageCreateInfo::render_target(16, 16, VK_FORMAT_D32_SFLOAT));
                if (!colour || !depth)
                    return;
                auto cmd = m_device->request_command_buffer();
                m_ahead.reserve(keys.size());
                for (uint32_t targets = 1; targets <= 3u; ++targets)
                {
                    Vulkan::RenderPassInfo rp;
                    if (targets & 1u)
                    {
                        rp.num_color_attachments = 1;
                        rp.color_attachments[0] = &colour->get_view();
                        rp.store_attachments = 1u;
                    }
                    if (targets & 2u)
                    {
                        rp.depth_stencil = &depth->get_view();
                        rp.op_flags = Vulkan::RENDER_PASS_OP_STORE_DEPTH_STENCIL_BIT;
                    }
                    cmd->begin_render_pass(rp);
                    cmd->allocate_vertex_data(0, sizeof(Vertex), sizeof(Vertex)); // the vertex stride is part of the state
                    for (size_t i = 0; i < keys.size(); ++i)
                    {
                        const PipelineKey key = PipelineKey::unpack(keys[i]);
                        if ((key.colour ? 1u : 0u) + (key.depth ? 2u : 0u) != targets)
                            continue;
                        setBaseState(*cmd, key.textured ? programTextured : program);
                        setKeyState(*cmd, key);
                        Ahead ahead;
                        ahead.key = keys[i];
                        cmd->extract_pipeline_state(ahead.state);
                        m_ahead.push_back(ahead);
                    }
                    cmd->end_render_pass();
                }
                m_device->submit_discard(cmd);
                // The file's states first: this player's game draws them.
                std::stable_partition(m_ahead.begin(), m_ahead.end(), [&](const Ahead &a) {
                    return std::find(m_fileKeys.begin(), m_fileKeys.end(), a.key) != m_fileKeys.end();
                });
            }

            void run()
            {
                vulkan_log::filterThisThread();
                // Only for Granite's log lines: this thread records nothing.
                Util::register_thread_index(0);
                const double begin = steadySeconds();
                size_t compiled = 0;
                double longest = 0.0;
                for (const Ahead &ahead : m_ahead)
                {
                    {
                        std::lock_guard<std::mutex> lock(m_lock);
                        if (m_quit)
                            break;
                        if (!m_taken.insert(ahead.key).second)
                            continue; // a draw needed it first
                    }
                    const double from = steadySeconds();
                    Vulkan::CommandBuffer::build_graphics_pipeline(m_device, ahead.state,
                                                                   Vulkan::CommandBuffer::CompileMode::AsyncThread);
                    longest = std::max(longest, steadySeconds() - from);
                    ++compiled;
                }
                {
                    std::lock_guard<std::mutex> lock(m_fileLock);
                    bool quit = false;
                    {
                        std::lock_guard<std::mutex> inner(m_lock);
                        quit = m_quit;
                    }
                    if (m_trial && !m_closed)
                        m_trial->finish(!quit);
                }
                if (compiled != 0u)
                    std::fprintf(stderr, "[gs-native] pipelines: %zu made ahead of time in %.0f ms (longest %.1f ms), beside "
                                         "the game; %zu known from earlier runs, %zu KB of driver cache read\n",
                                 compiled, (steadySeconds() - begin) * 1000.0, longest * 1000.0, m_keysRead,
                                 m_driverBytes >> 10);
                // The driver's cache holds something else than the file: the
                // first run, a file made without it, or states whose
                // pipelines it had not (an update added them to the list).
                if (m_file)
                    keepFile(compiled != 0u && writesDriverData() && m_device->get_pipeline_cache_size() != m_driverBytes);
            }

            // Writes the file after new states were drawn, until the end.
            void keepFile(bool writeNow)
            {
                PipelineSaveRule rule;
                if (writeNow)
                    rule.added(steadySeconds());
                for (;;)
                {
                    {
                        std::lock_guard<std::mutex> lock(m_fileLock);
                        if (m_closed)
                            return;
                        if (takeNewKeys())
                            rule.added(steadySeconds());
                    }
                    if (rule.isDue(steadySeconds()))
                    {
                        write(false);
                        rule.saved();
                    }
                    // New keys do not wake it: it looks once a second.
                    std::unique_lock<std::mutex> lock(m_lock);
                    if (m_wake.wait_for(lock, std::chrono::seconds(1), [this] { return m_quit; }))
                        return; // closing() or stop() writes what is left
                }
            }

            // The states drawn since the last call into the file's list
            // (m_fileLock held). True when one is not compiled at every
            // start already.
            bool takeNewKeys()
            {
                std::vector<uint32_t> keys;
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    keys.swap(m_newKeys);
                }
                bool added = false;
                for (const uint32_t key : keys)
                {
                    if (!m_known.insert(key).second || m_fileKeys.size() >= PipelineFile::kMaxKeys)
                        continue;
                    m_fileKeys.push_back(key);
                    if (!m_covered.count(key))
                        added = true;
                    if (added || !m_fileThere)
                        m_unsaved = true;
                }
                return added;
            }

            bool writesDriverData() const
            {
                return m_haveCache && (m_verdict == PipelineTrial::Verdict::Everything ||
                                       m_verdict == PipelineTrial::Verdict::NoDriverData);
            }

            // The file with the driver's cache as it is now. `onlyNew`: only
            // when it holds states the file does not.
            void write(bool onlyNew)
            {
                if (!m_file)
                    return;
                {
                    std::lock_guard<std::mutex> lock(m_fileLock);
                    takeNewKeys();
                    if (m_closed || (onlyNew && !m_unsaved))
                        return;
                }
                // Not under the lock: the driver may be busy, and closing()
                // must not wait for it.
                std::vector<uint8_t> driverData;
                if (writesDriverData())
                    readDriverData(driverData);
                std::lock_guard<std::mutex> lock(m_fileLock);
                if (m_closed)
                    return;
                if (!driverData.empty())
                    m_driverData = std::move(driverData);
                writeFile();
            }

            // m_fileLock held. The driver data is the last that was good.
            void writeFile()
            {
                PipelineFile::Contents contents;
                contents.keys = m_fileKeys;
                if (m_verdict != PipelineTrial::Verdict::NeverDriverData && m_verdict != PipelineTrial::Verdict::Nothing)
                    contents.driverData = m_driverData;
                const bool written = m_file->write(m_deviceTag, contents);
                m_unsaved = false; // a failed write is tried again with the next new state
                m_fileThere = m_fileThere || written;
                bool &logged = written ? m_writeLogged : m_failureLogged;
                if (logged)
                    return;
                logged = true;
                std::fprintf(stderr, "[gs-native] pipelines: %zu states and %zu KB of driver cache %s %s\n",
                             contents.keys.size(), contents.driverData.size() >> 10,
                             written ? "written to" : "could not be written to", m_file->name().c_str());
            }

            // The driver's cache in Granite's wrapping (16 bytes of UUID, 8
            // of hash, the data). Empty when it cannot be had now.
            void readDriverData(std::vector<uint8_t> &out)
            {
                constexpr size_t kWrap = VK_UUID_SIZE + sizeof(Util::Hash);
                const size_t size = m_device->get_pipeline_cache_size();
                if (size <= kWrap || size > PipelineFile::kMaxDriverData)
                    return;
                out.resize(size);
                Util::Hash stored = 0;
                Util::Hasher hasher;
                if (m_device->get_pipeline_cache_data(out.data(), size))
                {
                    // A driver may give fewer bytes than it said before; the
                    // hash is then of those, and the file would be refused.
                    std::memcpy(&stored, out.data() + VK_UUID_SIZE, sizeof(stored));
                    hasher.data(out.data() + kWrap, size - kWrap);
                    if (hasher.get() == stored)
                        return;
                }
                out.clear();
            }

            Vulkan::Device *m_device = nullptr;
            // Set before the thread starts, then only read.
            uint64_t m_deviceTag = 0;
            size_t m_driverBytes = 0; // the file's driver data, given to the driver
            size_t m_keysRead = 0;
            bool m_haveCache = false;
            PipelineTrial::Verdict m_verdict = PipelineTrial::Verdict::Everything;
            std::vector<Ahead> m_ahead;
            std::unordered_set<uint32_t> m_covered; // m_ahead's keys
            std::thread m_thread;

            std::mutex m_fileLock; // the file and the ones below; taken before m_lock
            std::unique_ptr<PipelineFile> m_file; // (the pointers: set before the thread starts)
            std::unique_ptr<PipelineTrial> m_trial;
            std::vector<uint32_t> m_fileKeys;
            std::unordered_set<uint32_t> m_known; // m_fileKeys as a set
            std::vector<uint8_t> m_driverData;    // the last good one, read or written
            bool m_fileThere = false;
            bool m_unsaved = false; // states worth a write that the file does not hold
            bool m_closed = false;  // the file is not touched any more
            bool m_writeLogged = false;
            bool m_failureLogged = false;

            std::mutex m_lock; // the four below
            std::condition_variable m_wake;
            bool m_quit = false;
            std::unordered_set<uint32_t> m_taken; // compiled, or being compiled, by either thread
            std::vector<uint32_t> m_newKeys;      // drawn for the first time in this run

            // The renderer's thread only.
            uint32_t m_recent[256] = {}; // key + 1: most draws find their key here
            std::unordered_set<uint32_t> m_drawn;
            uint32_t m_slowLogged = 0;
        };

        // requestScale's request, taken by the renderer's next execute().
        struct ScaleRequest
        {
            std::mutex lock;
            bool pending = false;
            float scale = 1.0f;
            float scaleY = 0.0f;
            uint32_t superSampling = 1;
            float mipBias = 0.0f;
            bool smoothEdges = false;
        };
        ScaleRequest &scaleRequest()
        {
            static ScaleRequest request;
            return request;
        }

        // requestPictureOptions: bit 0 merge circuits, bit 1 sixteen-bit
        // buffers, bit 2 set when a request is waiting.
        std::atomic<uint32_t> g_pictureOptions{0};

        class GraniteRenderer final : public Renderer
        {
        public:
            bool init(const RendererOptions &options, std::string &error)
            {
                // Surfaces are drawn at the output scale times the
                // super-sampling factor; presentation averages it back.
                m_outputScaleX = std::max(0.25f, options.scale);
                m_outputScaleY = options.scaleY > 0.0f ? std::max(0.25f, options.scaleY) : m_outputScaleX;
                m_superSampling = std::clamp<uint32_t>(options.superSampling, 1u, 8u);
                m_scaleX = m_outputScaleX * float(m_superSampling);
                m_scaleY = m_outputScaleY * float(m_superSampling);
                m_lodBias = options.mipBias;
                if (const char *pixel = std::getenv("BEN10_NATIVE_PIXEL"); pixel && *pixel)
                    std::sscanf(pixel, "%f,%f", &m_tracePixelX, &m_tracePixelY);
                if (options.scaleFromVBlank != 0u || !options.scaleFromFile.empty())
                {
                    // Tools: 1x until that VBlank (execute switches).
                    m_outputScaleX = m_outputScaleY = 1.0f;
                    m_superSampling = 1u;
                    m_scaleX = m_scaleY = 1.0f;
                    m_lodBias = 0.0f;
                }
                vulkan_log::filterThisThread(); // no Granite start-up chatter in the log
                Util::register_thread_index(0);
                if (!Vulkan::Context::init_loader(nullptr))
                {
                    error = "no Vulkan loader (vulkan-1.dll / libvulkan.so.1)";
                    return false;
                }
                m_context = std::make_unique<Vulkan::Context>();
                m_context->set_num_thread_indices(1);
                if (!m_context->init_instance_and_device(nullptr, 0, nullptr, 0, 0))
                {
                    error = "no usable Vulkan device";
                    return false;
                }
                m_device = std::make_unique<Vulkan::Device>();
                m_device->set_context(*m_context);
                m_device->init_frame_contexts(kFrameContexts);
                m_pipelines.openFile(*m_device, options.pipelineFile);

                const Vulkan::ResourceLayout vertex = vertexLayout();
                const Vulkan::ResourceLayout fragment = fragmentLayout(false);
                const Vulkan::ResourceLayout fragmentTex = fragmentLayout(true);
                m_program = m_device->request_program(kPrimVert, sizeof(kPrimVert), kPrimFrag, sizeof(kPrimFrag),
                                                      &vertex, &fragment);
                m_programTextured = m_device->request_program(kPrimVert, sizeof(kPrimVert), kPrimFragTextured,
                                                              sizeof(kPrimFragTextured), &vertex, &fragmentTex);
                Vulkan::ResourceLayout presentVertex;
                Vulkan::ResourceLayout presentFragment;
                presentFragment.output_mask = 1u;
                presentFragment.push_constant_size = sizeof(PresentConstants);
                presentFragment.sets[0].sampled_image_mask = 3u; // bindings 0 and 1
                presentFragment.sets[0].fp_mask = 3u;
                presentFragment.sets[0].meta[0].array_size = 1;
                presentFragment.sets[0].meta[1].array_size = 1;
                m_presentProgram = m_device->request_program(kPresentVert, sizeof(kPresentVert), kPresentFrag,
                                                             sizeof(kPresentFrag), &presentVertex, &presentFragment);
                m_options = options;
                if (!m_program || !m_programTextured || !m_presentProgram)
                {
                    error = "the native renderer's shaders did not load";
                    return false;
                }
                m_pipelines.start(m_program, m_programTextured, options.pipelinesAhead);

                // The renderer's own copy of GS memory, written by replaying
                // the uploads through PS2Recomp's CPU backend (its swizzling).
                m_vram.assign(kVramBytes, 0u);
                m_memory = std::make_unique<GSCpuBackend>();
                m_memory->Initialize(m_vram.data(), kVramBytes);

                // The surfaces' memory budget (findings/51): a quarter of the
                // GPU's own memory, at least 768 MB and at most 4 GB;
                // BEN10_NATIVE_SURFACE_MB sets it.
                {
                    const VkPhysicalDeviceMemoryProperties &mem = m_device->get_memory_properties();
                    uint64_t local = 0;
                    for (uint32_t i = 0; i < mem.memoryHeapCount; ++i)
                        if (mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                            local = std::max<uint64_t>(local, mem.memoryHeaps[i].size);
                    m_surfaceBudget = std::clamp<uint64_t>(local / 4u, 768ull << 20, 4096ull << 20);
                    if (const char *log = std::getenv("BEN10_NATIVE_SURFACE_LOG"); log && *log == '1')
                        m_logSurfaces = true;
                    if (const char *mb = std::getenv("BEN10_NATIVE_SURFACE_MB"); mb && *mb)
                        m_surfaceBudget = std::max<uint64_t>(16u, std::strtoull(mb, nullptr, 10)) << 20;
                    std::fprintf(stderr, "[gs-native] surfaces: %llu MB at most (GPU memory %llu MB; BEN10_NATIVE_SURFACE_MB)\n",
                                 static_cast<unsigned long long>(m_surfaceBudget >> 20),
                                 static_cast<unsigned long long>(local >> 20));
                }

                const auto &props = m_device->get_gpu_properties();
                char text[256];
                std::snprintf(text, sizeof(text), "%s, Vulkan %u.%u.%u, scale %.2f x %.2f, super-sampling %ux%u%s",
                              props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
                              VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion),
                              m_outputScaleX, m_outputScaleY, m_superSampling, m_superSampling,
                              m_options.smoothEdges ? ", SMAA" : "");
                m_description = text;
                return true;
            }

            ~GraniteRenderer() override
            {
                m_pipelines.stop();
                m_motion.stop();
                if (m_device)
                    m_device->wait_idle();
                m_cmd.reset();
                forgetSmooth();
                m_vblankFence.reset();
                m_times.forget();
                m_edges.reset();
                m_surfaces.clear();
                m_textures.clear();
                m_replacedTextures.clear();
            }

            std::string description() const override { return m_description; }

            void closing() override { m_pipelines.closing(); }

            // Another scale from now on (tools: BEN10_NATIVE_SCALE_FROM; the
            // PC Settings menu: requestScale); the surfaces start again from
            // GS memory.
            void switchScale(uint64_t vblank, float scale, uint32_t superSampling, float bias, float scaleY = 0.0f)
            {
                m_device->wait_idle();
                forgetSmooth();
                m_times.forget();
                m_share.reset(motionSeconds());
                m_surfaces.clear();
                m_imagePool.clear();
                m_outputScaleX = std::max(0.25f, scale);
                m_outputScaleY = scaleY > 0.0f ? std::max(0.25f, scaleY) : m_outputScaleX;
                m_superSampling = std::clamp<uint32_t>(superSampling, 1u, 8u);
                m_scaleX = m_outputScaleX * float(m_superSampling);
                m_scaleY = m_outputScaleY * float(m_superSampling);
                m_lodBias = bias;
                std::fprintf(stderr,
                             "[gs-native] VBlank %llu: scale %.3f x %.3f, super-sampling %ux%u, mip bias %.2f from now on\n",
                             static_cast<unsigned long long>(vblank), m_outputScaleX, m_outputScaleY, m_superSampling,
                             m_superSampling, m_lodBias);
            }

            // The renderer switch (findings/49): GS memory as the previous
            // renderer left it. What this renderer drew before is dropped:
            // every surface starts again from GS memory.
            void loadVram(const Frame &frame, const Command &c)
            {
                endPass();
                m_device->submit(m_cmd);
                m_device->wait_idle();
                forgetSmooth();
                m_surfaces.clear();
                m_imagePool.clear();
                const size_t bytes = std::min<size_t>(c.count, m_vram.size());
                if (c.first + bytes <= frame.data.size())
                    std::memcpy(m_vram.data(), frame.data.data() + c.first, bytes);
                m_pageWrites.markAll();
                m_cmd = m_device->request_command_buffer();
                std::fprintf(stderr, "[gs-native] VBlank %llu: GS memory taken from the previous renderer\n",
                             static_cast<unsigned long long>(frame.vblank));
            }

            void execute(const Frame &frame) override
            {
                ++m_frameNumber;
                smoothForVBlank(frame.vblank);
                if (const uint32_t picture = g_pictureOptions.exchange(0u, std::memory_order_acq_rel); picture & 4u)
                {
                    m_options.mergeCircuits = (picture & 1u) != 0u;
                    m_options.sixteenBitBuffers = (picture & 2u) != 0u;
                    std::fprintf(stderr, "[gs-native] VBlank %llu: %s, %s from now on\n",
                                 static_cast<unsigned long long>(frame.vblank),
                                 m_options.mergeCircuits ? "CRT circuits merged" : "one CRT circuit",
                                 m_options.sixteenBitBuffers ? "16-bit buffers dithered" : "full colour");
                }
                if (!m_scaleSwitched && m_options.scaleFromVBlank != 0u && frame.vblank >= m_options.scaleFromVBlank)
                {
                    // Tools (BEN10_NATIVE_SCALE_FROM=<V>): the requested
                    // scale from now on.
                    m_scaleSwitched = true;
                    switchScale(frame.vblank, m_options.scale, m_options.superSampling, m_options.mipBias, m_options.scaleY);
                }
                else if (!m_options.scaleFromFile.empty() && (frame.vblank % 30u) == 0u)
                {
                    // Tools (BEN10_NATIVE_SCALE_FROM=<file>): each time the
                    // file changes, the scale it holds ("scale ssaa bias";
                    // an empty file: the options).
                    std::error_code error;
                    const auto stamp = std::filesystem::last_write_time(m_options.scaleFromFile, error);
                    if (!error && stamp != m_scaleFileStamp)
                    {
                        m_scaleFileStamp = stamp;
                        float scale = m_options.scale, bias = m_options.mipBias;
                        unsigned ssaa = m_options.superSampling;
                        if (FILE *file = std::fopen(m_options.scaleFromFile.c_str(), "r"))
                        {
                            if (std::fscanf(file, "%f %u %f", &scale, &ssaa, &bias) < 1)
                            {
                                scale = m_options.scale;
                                ssaa = m_options.superSampling;
                                bias = m_options.mipBias;
                            }
                            std::fclose(file);
                        }
                        switchScale(frame.vblank, scale, ssaa, bias);
                    }
                }
                {
                    // The PC Settings menu: another resolution from now.
                    ScaleRequest &request = scaleRequest();
                    std::unique_lock<std::mutex> lock(request.lock);
                    if (request.pending)
                    {
                        request.pending = false;
                        const float scale = request.scale;
                        const float scaleY = request.scaleY > 0.0f ? request.scaleY : request.scale;
                        const uint32_t ssaa = request.superSampling;
                        const float bias = request.mipBias;
                        const bool smoothEdges = request.smoothEdges;
                        lock.unlock();
                        if (smoothEdges != m_options.smoothEdges)
                        {
                            m_options.smoothEdges = smoothEdges;
                            m_edges.reset();
                            std::fprintf(stderr, "[gs-native] VBlank %llu: SMAA %s from now on\n",
                                         static_cast<unsigned long long>(frame.vblank), smoothEdges ? "on" : "off");
                        }
                        if (scale != m_outputScaleX || scaleY != m_outputScaleY || ssaa != m_superSampling ||
                            bias != m_lodBias)
                            switchScale(frame.vblank, scale, ssaa, bias, scaleY);
                    }
                }
                m_cmd = m_device->request_command_buffer();
                m_times.begin(*m_cmd);
                if (!m_retired.empty())
                    poolRetired();
                openVertexBuffer(frame.vertices.size());
                for (const Command &c : frame.commands)
                {
                    switch (c.kind)
                    {
                    case Command::Kind::Draw:
                        draw(frame, c);
                        break;
                    case Command::Kind::Transfer:
                        // Only the CPU copy of GS memory changes: the pass
                        // stays open (removeSurface ends it if needed).
                        m_memory->BeginTransfer(c.transfer);
                        endUploadedSurfaces(c.transfer);
                        m_transfer = c.transfer;
                        if (c.transfer.direction == 2u) // local to local: done at once, no data follows
                            markUploaded(m_transfer);
                        break;
                    case Command::Kind::TransferData:
                        m_memory->UploadImage(frame.data.data() + c.first, c.count);
                        if (m_memory->TakeUploadChanged())
                            markUploaded(m_transfer);
                        else
                            ++m_stats.uploadsUnchanged;
                        break;
                    case Command::Kind::Clut:
                        loadClut(c.tex0, c.texclut);
                        break;
                    case Command::Kind::TextureFlush:
                        break; // textures are invalidated by the uploads themselves
                    case Command::Kind::Snapshot:
                        snapshot(c.snapshotPage, c.snapshotFbw);
                        break;
                    case Command::Kind::LoadVram:
                        loadVram(frame, c);
                        break;
                    }
                }
                endPass();
                closeVertexBuffer();
                m_times.end(*m_cmd, GpuTimes::VBlank);
                // Not finished with the VBlank before (gpu_share.h).
                const bool late = m_vblankFence && !m_vblankFence->wait_timeout(0);
                m_vblankFence.reset();
                m_device->submit(m_cmd, &m_vblankFence);
                if (m_snapshotPending && !m_snapshotFence)
                    m_snapshotFence = m_vblankFence;
                m_cmd.reset();
                if (!m_ended.empty())
                    finishFrames();
                {
                    hitch_log::Scope timed(hitch_log::Cause::GpuWait); // the log's [hitch] lines (findings/77)
                    m_device->next_frame_context();
                    ++m_contextNumber;
                }
                m_times.collect(*m_device);
                if (m_smooth)
                    shareGpu(late || motionSeconds() - m_vblankTime > 0.9 * SmoothClock::kVBlank);
                evictUnused();
            }

            // ---- Smooth Motion (findings/82) -----------------------------
            //
            // While the game's frames are drawn as always, every draw is also
            // kept with the surfaces and textures it used (ResolvedDraw). The
            // game draws its picture into a buffer of its own and copies it to
            // the displayed one last, so a game frame ends with that copy
            // (findings/33 s.4). A picture between two frames is the newer
            // frame's draws again, with the vertices part of the way, into
            // twins: images of the same size beside the game's own surfaces,
            // which stay as the game's next frame expects them.

            void setSmooth(bool on, void (*wake)(void *), void *user) override
            {
                m_motion.setListener(wake, user);
                m_smoothWanted = on;
                // The meshes' names, from the next chain on (findings/85).
                const char *names = std::getenv("BEN10_SMOOTH_NAMES");
                ps2_draw_source::g_wanted.store(on && !(names && std::strcmp(names, "0") == 0), std::memory_order_relaxed);
            }

            void smoothVBlank(const uint64_t (&regs)[15], double time) override
            {
                std::memcpy(m_vblankRegs, regs, sizeof(m_vblankRegs));
                m_vblankTime = time;
                for (uint32_t i = 0; i < 2u; ++i)
                    m_displayPages[i] = (regs[0] >> i) & 1u ? uint32_t(regs[7u + 2u * i] & 0x1FFu) : ~0u;
            }

            bool smoothing() const override
            {
                return m_smooth && !m_share.held() && !m_frames.empty() && m_vblankNumber <= m_lastGameFrame + SmoothClock::kMostVBlanks;
            }

            // The game's draws first (gpu_share.h).
            void shareGpu(bool late)
            {
                const bool was = m_share.held();
                if (m_share.update(late, motionSeconds()) == was)
                    return;
                std::fprintf(stderr, "[smooth] %s\n",
                             was ? "pictures between the game's frames again"
                                 : "the GPU does not keep up: no pictures between the game's frames for now");
            }

            bool smoothWants(double time) override
            {
                while (!m_picturesQueued.empty() && m_picturesQueued.front()->wait_timeout(0))
                    m_picturesQueued.pop_front();
                if (!m_share.mayQueue(uint32_t(m_picturesQueued.size())))
                    return false;
                float share = 0.0f;
                const GameFrame *frame = frameAt(time, share);
                return frame && !(frame->serial == m_shownFrame && m_shownShare >= 1.0f);
            }

            bool drawSmooth(double time, uint64_t (&regs)[15]) override
            {
                float share = 0.0f;
                GameFrame *frame = frameAt(time, share);
                if (!frame || (frame->serial == m_shownFrame && m_shownShare >= 1.0f))
                    return false;
                if (frame->serial != m_shownFrame)
                {
                    const MotionStats &m = frame->motion.stats;
                    ++m_smoothStats.frames;
                    m_smoothStats.cuts += m.cut ? 1u : 0u;
                    m_smoothStats.triangles += m.triangles;
                    m_smoothStats.matched += m.matched;
                    m_smoothStats.followed += m.followed;
                    m_smoothStats.still += m.cut ? 0u : m.still;
                    m_smoothStats.named += m.named;
                    m_smoothStats.byName += m.byName;
                    m_smoothStats.newNames += m.newNames;
                    m_smoothStats.refused += m.refused;
                    m_smoothStats.took += frame->motion.took;
                    m_smoothStats.longest = std::max(m_smoothStats.longest, frame->motion.took);
                }
                ++m_smoothStats.pictures;
                m_shownFrame = frame->serial;
                m_shownShare = share;
                frame->drawn = true;
                drawFrame(*frame, share);
                std::memcpy(regs, frame->regs, sizeof(frame->regs));
                m_showTwins = true;
                return true;
            }

            std::string smoothLine() override
            {
                const SmoothStats now = m_smoothStats;
                const SmoothStats &was = m_smoothReported;
                const uint64_t triangles = std::max<uint64_t>(1u, now.triangles - was.triangles);
                const auto share = [&](uint64_t part) { return 100.0 * double(part) / double(triangles); };
                const double frames = double(std::max<uint64_t>(1u, now.frames - was.frames));
                char text[512];
                std::snprintf(text, sizeof(text),
                              "%llu pictures of %llu game frames (%llu not shown, %llu cuts), %.1f%% of the triangles found in "
                              "the frame before, %.1f%% moved with a neighbour, %.1f%% not moved, shown %.1f ms and a frame late, "
                              "%llu MB; names: %.1f%% have one, %.1f%% found by it, %.1f%% new, %.1f%% refused; compared in %.1f ms "
                              "(longest %.1f)",
                              static_cast<unsigned long long>(now.pictures - was.pictures),
                              static_cast<unsigned long long>(now.frames - was.frames),
                              static_cast<unsigned long long>(now.skipped - was.skipped),
                              static_cast<unsigned long long>(now.cuts - was.cuts), share(now.matched - was.matched),
                              share(now.followed - was.followed), share(now.still - was.still), m_clock.margin() * 1000.0,
                              static_cast<unsigned long long>(twinBytes() >> 20), share(now.named - was.named),
                              share(now.byName - was.byName), share(now.newNames - was.newNames),
                              share(now.refused - was.refused), 1000.0 * (now.took - was.took) / frames, 1000.0 * now.longest);
                m_smoothStats.longest = 0.0;
                m_smoothReported = m_smoothStats;
                return text;
            }

            // The frame whose way there the picture of `time` shows.
            GameFrame *frameAt(double time, float &share)
            {
                GameFrame *best = nullptr;
                size_t at = 0;
                for (size_t i = 0; i < m_frames.size(); ++i)
                {
                    GameFrame &frame = *m_frames[i];
                    if (!frame.motion.ready.load(std::memory_order_acquire))
                        break;
                    if (!frame.counted)
                    {
                        frame.counted = true;
                        m_clock.ready(frame.times.due, frame.motion.readyAt);
                    }
                    const double way = m_clock.share(frame.times, time);
                    if (way < 0.0 && best)
                        break;
                    if (way < 0.0)
                        return nullptr;
                    best = &frame;
                    at = i;
                    share = frame.motion.stats.cut ? 1.0f : float(std::min(way, 1.0));
                }
                // The older ones: the comparison that needed the one before
                // this frame is done.
                for (; at > 0; --at)
                    dropOldest();
                return best;
            }

            void dropOldest()
            {
                std::unique_ptr<GameFrame> frame = std::move(m_frames.front());
                m_frames.pop_front();
                if (!frame->drawn)
                {
                    // Its draws never reached the twins.
                    ++m_smoothStats.skipped;
                    for (const GameFrame::Target &target : frame->targets)
                        if (target.written)
                            if (Surface *twin = findTwin(*target.real))
                                twin->stale = true;
                }
                frame->clear();
                if (m_spareFrames.size() < 4u)
                    m_spareFrames.push_back(std::move(frame));
            }

            bool displayed(uint32_t page) const { return page == m_displayPages[0] || page == m_displayPages[1]; }

            // Before each draw: the first one after the copy to the display
            // belongs to the next game frame.
            void frameBoundary(const DrawKey &k)
            {
                if (displayed(k.fbp))
                {
                    m_copying = true;
                    return;
                }
                if (!m_copying)
                    return;
                m_copying = false;
                if (!m_whole)
                {
                    // The option came on (or the scale changed) somewhere in
                    // a frame: frames are kept from this one on.
                    m_whole = true;
                    m_building.reset();
                    for (const auto &s : m_surfaces)
                        s->fresh = false;
                    return;
                }
                if (!m_building || m_building->draws.empty())
                    return;
                m_ended.push_back(std::move(m_building));
            }

            // The game frames that ended in this VBlank's work: their times,
            // and off to be compared. When the VIF1 worker fell behind, one
            // VBlank has no copy to the display and the next has two: the
            // first of them belongs to the VBlank before.
            void finishFrames()
            {
                for (size_t i = 0; i < m_ended.size(); ++i)
                {
                    GameFrame &frame = *m_ended[i];
                    std::memcpy(frame.regs, m_vblankRegs, sizeof(frame.regs));
                    frame.serial = ++m_frameSerial;
                    const uint64_t back = m_ended.size() - 1u - i;
                    const uint64_t vblank = std::max(m_vblankNumber - std::min(m_vblankNumber, back), m_lastGameFrame + 1u);
                    const uint64_t passed = vblank - m_lastGameFrame;
                    frame.times = m_clock.frame(vblank, m_vblankTime - double(back) * SmoothClock::kVBlank);
                    m_lastGameFrame = vblank;
                    const GameFrame *before = m_frames.empty() || frame.times.length <= 0.0 ? nullptr : m_frames.back().get();
                    const float farthest = 128.0f * float(std::clamp<uint64_t>(passed, 1u, 3u)); // of the picture's 640 across
                    m_motion.push(before ? &before->motion : nullptr, &frame.motion, farthest);
                    m_frames.push_back(std::move(m_ended[i]));
                }
                m_ended.clear();
                // Nobody takes them (the window is minimised): the oldest go.
                while (m_frames.size() > 6u && m_frames[1]->motion.ready.load(std::memory_order_acquire))
                    dropOldest();
            }

            // A number for the state of a draw, the same in the next frame:
            // not where things are in GS memory, which moves with what was
            // uploaded before, nor the CLUT load's number or the scissor.
            static uint64_t stateNumber(const DrawKey &k)
            {
                uint64_t hash = 0x9E3779B97F4A7C15ull;
                const auto mix = [&](uint64_t v) {
                    hash = (hash ^ v) * 0x9FB21C651E98DF25ull;
                    hash ^= hash >> 32;
                };
                mix(k.fbp | (uint64_t(k.fbmsk) << 32));
                mix(k.test);
                mix(k.alpha);
                mix(k.zmsk | (k.abe << 1) | (k.tme << 2) | (k.fst << 3) | (k.sprite << 4));
                if (k.tme)
                    mix(uint64_t(k.tex0.psm) | (uint64_t(k.tex0.tw) << 8) | (uint64_t(k.tex0.th) << 16) |
                        (uint64_t(k.tex0.tcc) << 24) | (uint64_t(k.tex0.tfx) << 32));
                return hash;
            }

            int32_t targetIndex(GameFrame &frame, Surface *surface, bool written)
            {
                if (!surface)
                    return -1;
                for (size_t i = 0; i < frame.targets.size(); ++i)
                    if (frame.targets[i].real.get() == surface)
                    {
                        frame.targets[i].written |= written;
                        return int32_t(i);
                    }
                frame.targets.push_back({surface->shared_from_this(), written});
                return int32_t(frame.targets.size() - 1u);
            }

            // Keeps a draw for drawFrame(). m_keepShown: where its vertices go
            // once Close Gaps has moved them.
            void record(const ResolvedDraw &r, const Vertex *vertices, const TriangleName *names)
            {
                m_keepShown = nullptr;
                if (!m_smooth || !m_whole)
                    return;
                if (!m_building)
                {
                    if (m_spareFrames.empty())
                        m_building = std::make_unique<GameFrame>();
                    else
                    {
                        m_building = std::move(m_spareFrames.back());
                        m_spareFrames.pop_back();
                    }
                }
                GameFrame &frame = *m_building;
                // A game that never copies to the display (or a movie that
                // goes there straight): nothing to take apart.
                if (frame.motion.vertices.size() + r.count > kMostFrameVertices)
                {
                    frame.clear();
                    m_copying = m_whole = false;
                    return;
                }
                const DrawKey &k = *r.key;
                if (frame.keys.empty() || frame.keys.back() != k)
                {
                    frame.keys.push_back(k);
                    m_stateNumber = stateNumber(k);
                }
                GameFrame::Draw draw;
                draw.key = uint32_t(frame.keys.size() - 1u);
                draw.first = uint32_t(frame.motion.vertices.size());
                draw.count = r.count;
                draw.colour = targetIndex(frame, r.colour, true);
                draw.depth = targetIndex(frame, r.depth, true);
                draw.source = targetIndex(frame, r.source, false);
                draw.colourRow = r.colourRow;
                draw.depthRow = r.depthRow;
                draw.sourceRow = r.sourceRow;
                draw.fill = r.fill;
                draw.freshColour = r.colour && std::exchange(r.colour->fresh, false);
                draw.freshDepth = r.depth && std::exchange(r.depth->fresh, false);
                draw.texture = r.texture;
                frame.draws.push_back(std::move(draw));
                frame.motion.vertices.insert(frame.motion.vertices.end(), vertices, vertices + r.count);
                frame.motion.shown.insert(frame.motion.shown.end(), vertices, vertices + r.count);
                if (names)
                    frame.motion.names.insert(frame.motion.names.end(), names, names + r.count / 3u);
                m_keepShown = frame.motion.shown.data() + frame.motion.shown.size() - r.count;
                // What never moves: clears and copies of whole buffers.
                const bool fixed = r.fill || displayed(k.fbp) || (k.sprite && (!k.tme || r.source));
                // Without a depth test: drawn on the screen (findings/33 s.3).
                const bool flat = !((k.test >> 16) & 1u) || ((k.test >> 17) & 3u) == 1u;
                std::vector<MotionRun> &runs = frame.motion.runs;
                if (!runs.empty() && runs.back().state == m_stateNumber && runs.back().fixed == fixed)
                    runs.back().count += r.count;
                else
                    runs.push_back({uint32_t(frame.motion.vertices.size() - r.count), r.count, m_stateNumber, k.tme != 0u, fixed, flat});
            }

            // Whether a kept frame samples `surface` without drawing into it.
            bool readLater(const Surface *surface) const
            {
                const auto reads = [surface](const GameFrame &frame) {
                    for (const GameFrame::Target &target : frame.targets)
                        if (target.real.get() == surface)
                            return !target.written;
                    return false;
                };
                if (m_building && reads(*m_building))
                    return true;
                for (const auto &frame : m_ended)
                    if (reads(*frame))
                        return true;
                for (const auto &frame : m_frames)
                    if (reads(*frame))
                        return true;
                return false;
            }

            // Surfaces that ended while a kept frame still read them: their
            // images go to the pool once none does.
            void poolRetired()
            {
                for (size_t i = 0; i < m_retired.size();)
                {
                    Surface &surface = *m_retired[i].surface;
                    if (m_frameNumber - m_retired[i].frame < 2u || readLater(&surface))
                    {
                        ++i;
                        continue;
                    }
                    if (surface.image && m_imagePool.size() < 8u)
                    {
                        ensureAttachment(surface);
                        m_imagePool.push_back(surface.image);
                    }
                    surface.image.reset();
                    m_retired.erase(m_retired.begin() + std::ptrdiff_t(i));
                }
            }

            Surface *findTwin(const Surface &real) const
            {
                for (const auto &twin : m_twins)
                    if (twin->base == real.base && twin->fbw == real.fbw && twin->depth == real.depth &&
                        twin->width == real.width && twin->height == real.height)
                        return twin.get();
                return nullptr;
            }

            // The twin a draw goes into, made on its first use with what the
            // game's surface holds (a depth buffer starts empty: the game
            // clears it in every frame).
            Surface *twinFor(Surface &real)
            {
                Surface *twin = findTwin(real);
                if (!twin)
                {
                    auto made = std::make_shared<Surface>();
                    made->depth = real.depth;
                    made->base = real.base;
                    made->fbw = real.fbw;
                    made->width = real.width;
                    made->height = real.height;
                    auto info = Vulkan::ImageCreateInfo::render_target(
                        made->width, made->height, made->depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT);
                    if (!made->depth)
                        info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
                    made->image = m_device->create_image(info);
                    if (!made->image)
                        return nullptr;
                    made->stale = true;
                    m_twins.push_back(std::move(made));
                    twin = m_twins.back().get();
                }
                twin->psm = real.psm;
                twin->lines = real.lines;
                twin->usedLines = real.usedLines;
                twin->lastUse = m_frameNumber;
                return twin;
            }

            // A twin takes over what the game's surface holds now.
            void copyToTwin(Surface &twin, Surface &real)
            {
                twin.stale = false;
                if (twin.depth || !real.image || !real.initialized)
                {
                    twin.initialized = false;
                    return;
                }
                endPass();
                const VkImageLayout realLayout =
                    real.sampled ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
                m_cmd->image_barrier(*real.image, realLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_READ_BIT);
                m_cmd->image_barrier(*twin.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                m_cmd->copy_image(*twin.image, *real.image);
                m_cmd->image_barrier(*real.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, realLayout,
                                     VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                         VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                m_cmd->image_barrier(*twin.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                twin.initialized = true;
                twin.sampled = false;
            }

            // A kept game frame into the twins, `share` of the way there.
            void drawFrame(GameFrame &frame, float share)
            {
                const std::vector<Vertex> &shown = frame.motion.shown;
                m_cmd = m_device->request_command_buffer();
                size_t extra = 0;
                for (const GameFrame::Draw &d : frame.draws)
                    extra += d.fill ? d.count : 0u;
                openVertexBuffer(shown.size() + extra);
                if (!m_vertexMemory)
                {
                    m_device->submit_discard(m_cmd); // no memory: the picture stays
                    return;
                }
                m_times.begin(*m_cmd);
                Vertex *out = nullptr;
                const uint32_t base = allocateVertices(uint32_t(shown.size()), out);
                if (share >= 1.0f || frame.motion.from.size() != shown.size())
                    std::memcpy(static_cast<void *>(out), shown.data(), shown.size() * sizeof(Vertex));
                else
                    between(frame.motion.from.data(), shown.data(), shown.size(), share, out);
                // A surface this frame only reads: the twin when it holds
                // what the last pictures drew, else the game's own.
                std::vector<Surface *> &targets = m_twinTargets;
                targets.clear();
                for (const GameFrame::Target &target : frame.targets)
                {
                    Surface *surface = target.written ? twinFor(*target.real) : findTwin(*target.real);
                    if (!target.written && (!surface || surface->stale || !surface->initialized))
                        surface = target.real->image ? target.real.get() : nullptr;
                    if (surface)
                        surface->lastUse = m_frameNumber;
                    targets.push_back(surface);
                }
                for (const GameFrame::Draw &d : frame.draws)
                {
                    ResolvedDraw r;
                    r.key = &frame.keys[d.key];
                    r.colour = d.colour >= 0 ? targets[size_t(d.colour)] : nullptr;
                    r.depth = d.depth >= 0 ? targets[size_t(d.depth)] : nullptr;
                    r.source = d.source >= 0 ? targets[size_t(d.source)] : nullptr;
                    if ((d.colour >= 0 && !r.colour) || (d.depth >= 0 && !r.depth) || (d.source >= 0 && !r.source))
                        continue; // no GPU memory for a twin
                    r.colourRow = d.colourRow;
                    r.depthRow = d.depthRow;
                    r.sourceRow = d.sourceRow;
                    r.count = d.count;
                    r.fill = d.fill;
                    r.texture = d.texture;
                    for (const auto &[surface, index, fresh] :
                         {std::tuple(r.colour, d.colour, d.freshColour), std::tuple(r.depth, d.depth, d.freshDepth)})
                    {
                        if (!surface || (!fresh && !surface->stale))
                            continue;
                        endPass();
                        if (fresh)
                        {
                            surface->initialized = false; // cleared before its first draw, as the game's was
                            surface->stale = false;
                        }
                        else
                            copyToTwin(*surface, *frame.targets[size_t(index)].real);
                    }
                    if (r.fill)
                        issueFill(r, shown.data() + d.first);
                    else
                        issue(r, nullptr, base + d.first);
                }
                endPass();
                closeVertexBuffer();
                m_times.end(*m_cmd, GpuTimes::Picture);
                m_picturesQueued.emplace_back();
                m_device->submit(m_cmd, &m_picturesQueued.back());
                m_cmd.reset();
                m_device->next_frame_context();
                ++m_contextNumber;
            }

            // Every kept frame and twin goes (another scale, another
            // renderer's GS memory, the option turned off).
            void forgetSmooth()
            {
                m_motion.finish();
                m_frames.clear();
                m_ended.clear();
                m_spareFrames.clear();
                m_building.reset();
                m_twins.clear();
                m_twinTargets.clear();
                m_retired.clear();
                m_picturesQueued.clear();
                m_copying = m_whole = false;
                m_showTwins = false;
                m_keepShown = nullptr;
            }

            void smoothForVBlank(uint64_t vblank)
            {
                m_vblankNumber = vblank;
                m_showTwins = false;
                if (m_smooth == m_smoothWanted)
                    return;
                m_smooth = m_smoothWanted;
                m_share.reset(motionSeconds());
                forgetSmooth();
            }

            bool takeSnapshot(uint32_t width, uint32_t height, Picture &out) override
            {
                if (!m_snapshotPending || !m_snapshotFence)
                    return false;
                m_snapshotFence->wait();
                m_snapshotFence.reset();
                m_snapshotPending = false;
                const auto *halfs = static_cast<const uint16_t *>(
                    m_device->map_host_buffer(*m_snapshotBuffer, Vulkan::MEMORY_ACCESS_READ_BIT));
                out.width = width;
                out.height = height;
                out.rgba.assign(size_t(width) * height, 0u);
                for (uint32_t y = 0; y < height; ++y)
                    for (uint32_t x = 0; x < width; ++x)
                    {
                        // The centre sample of PS2 pixel (x, y).
                        const uint32_t sx = std::min(m_snapshotWidth - 1u, uint32_t((x + 0.5f) * m_scaleX));
                        const uint32_t sy = std::min(m_snapshotHeight - 1u, uint32_t((y + 0.5f) * m_scaleY));
                        const uint16_t *p = halfs + (size_t(sy) * m_snapshotWidth + sx) * 4u;
                        const uint32_t r = toByte(halfToFloat(p[0]) * 255.0f);
                        const uint32_t g = toByte(halfToFloat(p[1]) * 255.0f);
                        const uint32_t b = toByte(halfToFloat(p[2]) * 255.0f);
                        const uint32_t a = toByte(halfToFloat(p[3]) * 128.0f);
                        out.rgba[size_t(y) * width + x] = r | (g << 8) | (b << 16) | (a << 24);
                    }
                m_device->unmap_host_buffer(*m_snapshotBuffer, Vulkan::MEMORY_ACCESS_READ_BIT);
                return true;
            }

            // Records the CRT output for `regs` into m_output (left in
            // TRANSFER_SRC_OPTIMAL, m_cmd still open). False when nothing
            // is displayed (no command buffer then).
            bool drawOutput(const uint64_t (&regs)[15], uint32_t &outWidthResult, uint32_t &outHeightResult)
            {
                const uint64_t pmode = regs[0];
                struct Circuit
                {
                    bool enabled = false;
                    uint32_t fbp = 0, fbw = 0, psm = 0, dbx = 0, dby = 0, width = 0, height = 0;
                };
                Circuit circuits[2];
                for (uint32_t i = 0; i < 2; ++i)
                {
                    Circuit &c = circuits[i];
                    c.enabled = (pmode >> i) & 1u;
                    // DISPFB (GS manual 7.3): FBP 0-8 (pages), FBW 9-14,
                    // PSM 15-19, DBX 32-42, DBY 43-53. DISPLAY: MAGH 23-26,
                    // MAGV 27-28, DW 32-43, DH 44-54.
                    const uint64_t dispfb = regs[7 + 2 * i];
                    const uint64_t display = regs[8 + 2 * i];
                    c.fbp = uint32_t(dispfb & 0x1FFu);
                    c.fbw = uint32_t((dispfb >> 9) & 0x3Fu);
                    c.psm = uint32_t((dispfb >> 15) & 0x1Fu);
                    c.dbx = uint32_t((dispfb >> 32) & 0x7FFu);
                    c.dby = uint32_t((dispfb >> 43) & 0x7FFu);
                    const uint32_t magh = uint32_t((display >> 23) & 0xFu) + 1u;
                    const uint32_t magv = uint32_t((display >> 27) & 0x3u) + 1u;
                    c.width = (uint32_t((display >> 32) & 0xFFFu) + 1u) / magh;
                    c.height = (uint32_t((display >> 44) & 0x7FFu) + 1u) / magv;
                    if (c.width == 0u || c.height == 0u || c.fbw == 0u)
                        c.enabled = false;
                }
                // Sharp presentation (an option): when both circuits show
                // the same buffer, only the one from the upper line.
                if (!m_options.mergeCircuits && circuits[0].enabled && circuits[1].enabled &&
                    circuits[0].fbp == circuits[1].fbp)
                {
                    if (circuits[0].dby > circuits[1].dby)
                        circuits[0].enabled = false;
                    else
                        circuits[1].enabled = false;
                }
                const bool slbg = (pmode >> 7) & 1u;
                if (!circuits[0].enabled && !circuits[1].enabled)
                    return false;
                const uint32_t w = std::max(circuits[0].enabled ? circuits[0].width : 0u,
                                            circuits[1].enabled ? circuits[1].width : 0u);
                const uint32_t h = std::max(circuits[0].enabled ? circuits[0].height : 0u,
                                            circuits[1].enabled ? circuits[1].height : 0u);
                const uint32_t outWidth = std::max(1u, uint32_t(std::lround(w * m_outputScaleX)));
                const uint32_t outHeight = std::max(1u, uint32_t(std::lround(h * m_outputScaleY)));

                m_cmd = m_device->request_command_buffer();
                m_times.begin(*m_cmd);
                PresentConstants pc = {};
                Vulkan::ImageHandle images[2];
                for (uint32_t i = 0; i < 2; ++i)
                {
                    const Circuit &c = circuits[i];
                    if (!c.enabled)
                        continue;
                    uint32_t row = 0;
                    Surface *s = findSurface(c.fbp, c.fbw, row, c.dby + c.height);
                    if (s && m_showTwins)
                        if (Surface *twin = findTwin(*s))
                            s = twin;
                    float *offset = i == 0 ? pc.offset1 : pc.offset2;
                    float *scale = i == 0 ? pc.scale1 : pc.scale2;
                    if (s && !s->depth)
                    {
                        ensureSampled(*s);
                        s->lastUse = m_frameNumber;
                        images[i] = s->image;
                        offset[0] = c.dbx * m_scaleX;
                        offset[1] = (c.dby + row) * m_scaleY;
                        scale[0] = scale[1] = float(m_superSampling); // surface pixels per output pixel
                        if (i == 0)
                            pc.flags |= 16u; // alpha stored as A / 128
                    }
                    else
                    {
                        // Never drawn into: the buffer as GS memory holds it.
                        images[i] = decodeDisplay(c.fbp, c.fbw, c.psm, c.dbx, c.dby, c.width, c.height);
                        offset[0] = 0.0f;
                        offset[1] = 0.0f;
                        scale[0] = 1.0f / m_outputScaleX;
                        scale[1] = 1.0f / m_outputScaleY;
                    }
                }
                pc.flags |= (circuits[0].enabled ? 1u : 0u) | (circuits[1].enabled ? 2u : 0u) |
                            (((pmode >> 5) & 1u) ? 4u : 0u) | (slbg ? 8u : 0u);
                pc.alp = float((pmode >> 8) & 0xFFu) / 255.0f;
                const uint64_t bg = regs[14];
                pc.background[0] = float(bg & 0xFFu) / 255.0f;
                pc.background[1] = float((bg >> 8) & 0xFFu) / 255.0f;
                pc.background[2] = float((bg >> 16) & 0xFFu) / 255.0f;
                pc.background[3] = 1.0f;

                if (!m_output || m_output->get_width() != outWidth || m_output->get_height() != outHeight)
                {
                    auto info = Vulkan::ImageCreateInfo::render_target(outWidth, outHeight, VK_FORMAT_R8G8B8A8_UNORM);
                    m_output = m_device->create_image(info);
                }
                else
                {
                    m_cmd->image_barrier(*m_output, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                         VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                }
                Vulkan::RenderPassInfo rp;
                rp.num_color_attachments = 1;
                Vulkan::Image *raw = m_options.smoothEdges ? m_edges.begin(*m_device, *m_cmd, outWidth, outHeight) : nullptr;
                rp.color_attachments[0] = raw ? &raw->get_view() : &m_output->get_view();
                rp.store_attachments = 1u;
                m_cmd->begin_render_pass(rp);
                m_cmd->set_quad_state();
                m_cmd->set_program(m_presentProgram);
                const Vulkan::ImageHandle &first = images[0] ? images[0] : images[1];
                const Vulkan::ImageHandle &second = images[1] ? images[1] : images[0];
                m_cmd->set_texture(0, 0, first->get_view(), Vulkan::StockSampler::NearestClamp);
                m_cmd->set_texture(0, 1, second->get_view(), Vulkan::StockSampler::NearestClamp);
                m_cmd->push_constants(&pc, 0, sizeof(pc));
                m_cmd->set_primitive_topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                m_cmd->draw(3);
                m_cmd->end_render_pass();
                if (raw)
                    m_edges.finish(*m_cmd, *m_output);
                m_times.end(*m_cmd, GpuTimes::Show);
                m_cmd->image_barrier(*m_output, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_READ_BIT);
                outWidthResult = outWidth;
                outHeightResult = outHeight;
                m_showTwins = false;
                return true;
            }

            bool present(const uint64_t (&regs)[15], Picture &out) override
            {
                uint32_t outWidth = 0;
                uint32_t outHeight = 0;
                if (!drawOutput(regs, outWidth, outHeight))
                    return false;
                // Two copies in flight at most: the one recorded now and, with
                // asyncReadback, the previous one, read now.
                Readback &slot = m_readbacks[m_readbackIndex];
                m_readbackIndex ^= 1u;
                const VkDeviceSize bytes = VkDeviceSize(outWidth) * outHeight * 4u;
                if (!slot.buffer || slot.buffer->get_create_info().size != bytes)
                {
                    Vulkan::BufferCreateInfo info = {};
                    info.domain = Vulkan::BufferDomain::CachedHost;
                    info.size = bytes;
                    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                    slot.buffer = m_device->create_buffer(info);
                }
                m_cmd->copy_image_to_buffer(*slot.buffer, *m_output, 0, {0, 0, 0}, {outWidth, outHeight, 1}, 0, 0,
                                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
                m_cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                               VK_ACCESS_2_HOST_READ_BIT);
                slot.fence.reset();
                m_device->submit(m_cmd, &slot.fence);
                m_cmd.reset();
                slot.width = outWidth;
                slot.height = outHeight;
                slot.pending = true;
                ++m_stats.presented;
                // Wait mode reads this copy; async mode the other slot's,
                // recorded by the previous call.
                Readback &ready = m_options.asyncReadback ? m_readbacks[m_readbackIndex] : slot;
                if (!ready.pending)
                    return false;
                return readBack(ready, out);
            }

            struct Readback
            {
                Vulkan::BufferHandle buffer;
                Vulkan::Fence fence;
                uint32_t width = 0;
                uint32_t height = 0;
                bool pending = false;
            };

            SharedDevice sharedDevice() const override
            {
                SharedDevice d;
                const auto &features = m_device->get_device_features();
                d.available = features.supports_external;
                std::memcpy(d.uuid, features.vk11_props.deviceUUID, sizeof(d.uuid));
                std::memcpy(d.luid, features.vk11_props.deviceLUID, sizeof(d.luid));
                d.luidValid = features.vk11_props.deviceLUIDValid == VK_TRUE;
                return d;
            }

            static intptr_t handleValue(const Vulkan::ExternalHandle &h)
            {
#ifdef _WIN32
                return reinterpret_cast<intptr_t>(h.handle);
#else
                return intptr_t(h.handle);
#endif
            }

            static bool handleValid(const Vulkan::ExternalHandle &h)
            {
#ifdef _WIN32
                return h.handle != nullptr;
#else
                return h.handle >= 0;
#endif
            }

            bool presentShared(const uint64_t (&regs)[15], uint32_t slotIndex, intptr_t doneHandle,
                               SharedPicture &out, bool &failed) override
            {
                // The presenter's done semaphore, imported (Granite's import
                // consumes the handle).
                Vulkan::Semaphore done;
                if (doneHandle != -1 && doneHandle != 0)
                {
                    done = m_device->request_semaphore_external(VK_SEMAPHORE_TYPE_BINARY,
                                                                Vulkan::ExternalHandle::get_opaque_semaphore_handle_type());
                    Vulkan::ExternalHandle handle;
                    handle.semaphore_handle_type = Vulkan::ExternalHandle::get_opaque_semaphore_handle_type();
#ifdef _WIN32
                    handle.handle = reinterpret_cast<Vulkan::ExternalHandle::NativeHandle>(doneHandle);
#else
                    handle.handle = static_cast<Vulkan::ExternalHandle::NativeHandle>(doneHandle);
#endif
                    if (!done || !done->import_from_handle(handle))
                    {
                        failed = true;
                        return false;
                    }
                }
                failed = false;
                out = SharedPicture{};
                if (slotIndex >= kSharedSlots)
                {
                    failed = true;
                    return false;
                }
                uint32_t outWidth = 0;
                uint32_t outHeight = 0;
                if (!drawOutput(regs, outWidth, outHeight))
                    return false;
                SharedSlot &slot = m_shared[slotIndex];
                if (!slot.image || slot.image->get_width() != outWidth || slot.image->get_height() != outHeight)
                {
                    auto info = Vulkan::ImageCreateInfo::render_target(outWidth, outHeight, VK_FORMAT_R8G8B8A8_UNORM);
                    info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                    info.misc = Vulkan::IMAGE_MISC_EXTERNAL_MEMORY_BIT;
                    // The old image's memory is the presenter's too (its
                    // import keeps it alive); its last read is still
                    // waited for below, before this submission.
                    slot.image = m_device->create_image(info);
                    if (!slot.image)
                    {
                        // Submitted, not discarded: Granite waits for the
                        // timestamps in it (gpu_times.h).
                        m_device->submit(m_cmd);
                        failed = true;
                        return false;
                    }
                    const Vulkan::ExternalHandle memory = slot.image->export_handle();
                    if (!handleValid(memory))
                    {
                        slot.image.reset();
                        m_device->submit(m_cmd);
                        failed = true;
                        return false;
                    }
                    out.newImage = true;
                    out.memoryHandle = handleValue(memory);
                    out.memorySize = slot.image->get_allocation().get_size();
                }
                // The presenter's last read of this slot comes first.
                if (done)
                    m_device->add_wait_semaphore(Vulkan::CommandBuffer::Type::Generic, std::move(done),
                                                 VK_PIPELINE_STAGE_2_COPY_BIT, true);
                m_cmd->image_barrier(*slot.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_WRITE_BIT);
                m_cmd->copy_image(*slot.image, *m_output);
                // To the presenter's device (the external queue family), in
                // the layout it samples (it acquires it so).
                m_cmd->release_image_barrier(*slot.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                             VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                                             VK_ACCESS_2_TRANSFER_WRITE_BIT);
                m_device->submit(m_cmd);
                m_cmd.reset();

                // Ready: signalled after the copy (submitted after it on the same queue).
                slot.ready = m_device->request_semaphore_external(VK_SEMAPHORE_TYPE_BINARY,
                                                                  Vulkan::ExternalHandle::get_opaque_semaphore_handle_type());
                if (!slot.ready)
                {
                    failed = true;
                    return false;
                }
                m_device->submit_empty(Vulkan::CommandBuffer::Type::Generic, nullptr, slot.ready.get());
                const Vulkan::ExternalHandle ready = slot.ready->export_to_handle();
                if (!handleValid(ready))
                {
                    failed = true;
                    return false;
                }
                out.width = outWidth;
                out.height = outHeight;
                out.readyHandle = handleValue(ready);
                ++m_stats.presented;
                return true;
            }

            bool takePending(Picture &out) override
            {
                // The newest copy is in the slot written last.
                Readback &last = m_readbacks[m_readbackIndex ^ 1u];
                if (!last.pending)
                    return false;
                return readBack(last, out);
            }

            bool readBack(Readback &r, Picture &out)
            {
                r.fence->wait();
                r.pending = false;
                const auto *pixels =
                    static_cast<const uint32_t *>(m_device->map_host_buffer(*r.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
                out.width = r.width;
                out.height = r.height;
                out.rgba.assign(pixels, pixels + size_t(r.width) * r.height);
                m_device->unmap_host_buffer(*r.buffer, Vulkan::MEMORY_ACCESS_READ_BIT);
                return true;
            }

            std::string statsLine() override
            {
                const double vblank = m_times.takeMean(GpuTimes::VBlank);
                const double picture = m_times.takeMean(GpuTimes::Picture);
                const double show = m_times.takeMean(GpuTimes::Show);
                char text[1024];
                std::snprintf(text, sizeof(text),
                              "GPU %.2f ms a VBlank, %.2f ms a picture between frames, %.2f ms to show one; %llu draws (%llu joined to the one before), %llu passes (%llu for another target, %llu for a "
                              "depth buffer), %zu surfaces (%llu MB, %llu images made, %llu freed for memory), %zu textures "
                              "(%llu decoded, %llu unchanged after an upload, %llu found again), %llu uploads that changed "
                              "nothing, %llu depth "
                              "clears drawn as colour, %llu draws without their depth buffer, %llu blend "
                              "equations approximated, %llu feedback draws from a copy, %llu feedback draws skipped",
                              vblank, picture, show, static_cast<unsigned long long>(m_stats.draws),
                              static_cast<unsigned long long>(m_stats.drawsJoined),
                              static_cast<unsigned long long>(m_stats.passes),
                              static_cast<unsigned long long>(m_stats.passesForTarget),
                              static_cast<unsigned long long>(m_stats.passesForDepth), m_surfaces.size(),
                              static_cast<unsigned long long>(surfaceBytes() >> 20),
                              static_cast<unsigned long long>(m_stats.imagesCreated),
                              static_cast<unsigned long long>(m_stats.surfacesEvicted), m_textures.size(),
                              static_cast<unsigned long long>(m_stats.decoded),
                              static_cast<unsigned long long>(m_stats.revalidated),
                              static_cast<unsigned long long>(m_stats.foundAgain),
                              static_cast<unsigned long long>(m_stats.uploadsUnchanged),
                              static_cast<unsigned long long>(m_stats.colourIntoDepth),
                              static_cast<unsigned long long>(m_stats.depthMismatch),
                              static_cast<unsigned long long>(m_stats.blendApproximated),
                              static_cast<unsigned long long>(m_stats.feedbackCopied),
                              static_cast<unsigned long long>(m_stats.feedback));
                return text;
            }

        private:
            // ---- surfaces ------------------------------------------------

            // The surface holding page `page` of a buffer `fbw` pages wide,
            // and the PS2 line where the buffer starts in it.
            // `lines`: how many lines from `page` the caller needs; a
            // surface that cannot hold them from there does not match. A
            // surface starting exactly at `page` is preferred; one that only
            // contains it matches when `page` falls in the part drawn so far
            // (a texture 14 page rows below a 128x128 render target is not
            // that render target, findings/34 s.4).
            Surface *findSurface(uint32_t page, uint32_t fbw, uint32_t &rowOffset, uint32_t lines = 1u)
            {
                Surface *best = nullptr;
                bool bestExact = false;
                for (auto &s : m_surfaces)
                {
                    if (s->fbw != fbw || page < s->base)
                        continue;
                    const uint32_t delta = page - s->base;
                    if (delta % std::max(1u, fbw) != 0u || delta >= s->pages())
                        continue;
                    const uint32_t offset = (delta / std::max(1u, fbw)) * pageLines(s->psm);
                    const bool exact = delta == 0u;
                    // A buffer starting exactly here is this surface even
                    // when the caller wants more lines than it keeps (a
                    // scissor past line 512: what lies below is clipped).
                    // Without this, such a draw made a second surface at the
                    // same address every time, and draws then went to one or
                    // the other: the Area 51 boss's 81 surfaces, and a frame
                    // buffer split in two that showed only part of each frame
                    // (findings/53).
                    if (!exact && offset + lines > s->lines)
                        continue;
                    if (!exact && offset >= s->usedLines)
                        continue;
                    if (!best || (exact && !bestExact) || (exact == bestExact && s->lastUse > best->lastUse))
                    {
                        best = s.get();
                        bestExact = exact;
                        rowOffset = offset;
                    }
                }
                return best;
            }

            Surface *createSurface(bool depth, uint32_t page, uint32_t fbw, uint32_t psm)
            {
                auto s = std::make_shared<Surface>();
                s->depth = depth;
                s->base = page;
                s->fbw = std::max(1u, fbw);
                s->psm = psm;
                s->width = std::max(1u, uint32_t(std::lround(s->fbw * 64u * m_scaleX)));
                s->height = std::max(1u, uint32_t(std::lround(kSurfaceLines * m_scaleY)));
                // Images of surfaces that ended are reused (the game's copy of
                // its 3D at 0x173 ends every frame when textures are uploaded
                // into those pages, findings/34 s.2.2).
                for (size_t i = 0; i < m_imagePool.size(); ++i)
                {
                    const Vulkan::ImageHandle &image = m_imagePool[i];
                    if (image->get_width() == s->width && image->get_height() == s->height &&
                        image->get_format() == (depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT))
                    {
                        s->image = image;
                        m_imagePool.erase(m_imagePool.begin() + static_cast<std::ptrdiff_t>(i));
                        break;
                    }
                }
                const VkFormat format = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT;
                const uint64_t bytes = imageBytes(s->width, s->height, depth);
                if (!s->image && surfaceBytes() + bytes > m_surfaceBudget)
                {
                    // At the budget: the image of the least recently used
                    // surface of the same size is taken over (no new
                    // allocation; an effect that draws into a new place every
                    // few frames, findings/51).
                    Surface *victim = nullptr;
                    for (auto &o : m_surfaces)
                        if (o->lastUse < m_frameNumber && o->image && o->width == s->width && o->height == s->height &&
                            o->image->get_format() == format && (!victim || o->lastUse < victim->lastUse))
                            victim = o.get();
                    if (victim && (!victim->sampled || m_cmd))
                    {
                        endPass(); // barriers only outside a render pass
                        Vulkan::ImageHandle image = victim->image;
                        if (victim->sampled)
                            ensureAttachment(*victim);
                        victim->image.reset();
                        removeSurface(victim);
                        s->image = std::move(image);
                        ++m_stats.surfacesEvicted;
                    }
                }
                if (!s->image)
                {
                    // Room first: the least recently used surfaces go when
                    // the new one would pass the budget (findings/51).
                    makeRoom(bytes);
                    auto info = Vulkan::ImageCreateInfo::render_target(
                        s->width, s->height, depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT);
                    if (!depth)
                        info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
                    s->image = m_device->create_image(info);
                    if (!s->image)
                    {
                        // Out of GPU memory: the draw is dropped, and every
                        // surface not drawn this frame goes so that the next
                        // frames have room (Granite frees them when this
                        // frame's work is done). Before, a null image here
                        // crashed the renderer (findings/51).
                        makeRoom(UINT64_MAX);
                        if (m_stats.allocationFailures++ < 8u)
                            std::fprintf(stderr, "[gs-native] no GPU memory for a %ux%u surface: draw dropped\n",
                                         s->width, s->height);
                        return nullptr;
                    }
                    ++m_stats.imagesCreated;
                }
                // Many surfaces at once is unusual (5 in most scenes): the
                // new ones are logged then, to see an effect's pattern
                // (BEN10_NATIVE_SURFACE_LOG=1 logs every new surface).
                if ((m_logSurfaces || m_surfaces.size() >= 12u) && m_surfacesLogged < (m_logSurfaces ? ~0u : 48u))
                {
                    ++m_surfacesLogged;
                    std::fprintf(stderr,
                                 "[gs-native] new %s surface at page 0x%x, %u pages wide, format 0x%x (%zu surfaces, %llu MB)\n",
                                 depth ? "depth" : "colour", page, s->fbw, psm, m_surfaces.size() + 1u,
                                 static_cast<unsigned long long>(surfaceBytes() >> 20));
                }
                s->lastUse = m_frameNumber;
                // Buffers of the same width starting inside the new one are
                // parts of it now (the first frame's depth clear writes its
                // lower half as a buffer of its own before the depth buffer
                // exists), and one at the same address is replaced: two
                // surfaces for one buffer split its draws (findings/53).
                const uint32_t first = s->base, end = s->base + s->pages();
                const uint32_t fbwNew = s->fbw;
                for (size_t i = 0; i < m_surfaces.size();)
                {
                    Surface &o = *m_surfaces[i];
                    if (o.fbw == fbwNew && o.base >= first && o.base < end)
                    {
                        removeSurface(&o);
                        continue;
                    }
                    ++i;
                }
                m_surfaces.push_back(std::move(s));
                return m_surfaces.back().get();
            }

            static uint64_t imageBytes(uint32_t width, uint32_t height, bool depth)
            {
                return uint64_t(width) * height * (depth ? 4u : 8u); // D32F or RGBA16F
            }

            uint64_t surfaceBytes() const
            {
                uint64_t total = 0;
                for (const auto &s : m_surfaces)
                    if (s->image)
                        total += imageBytes(s->width, s->height, s->depth);
                for (const auto &image : m_imagePool)
                    total += imageBytes(image->get_width(), image->get_height(),
                                        image->get_format() == VK_FORMAT_D32_SFLOAT);
                return total;
            }

            // Smooth Motion's own images, apart from the budget: what the
            // game's surfaces keep must not depend on the option.
            uint64_t twinBytes() const
            {
                uint64_t total = 0;
                for (const auto &s : m_twins)
                    if (s->image)
                        total += imageBytes(s->width, s->height, s->depth);
                for (const Retired &r : m_retired)
                    if (r.surface->image)
                        total += imageBytes(r.surface->width, r.surface->height, r.surface->depth);
                return total;
            }

            // Frees surfaces until `needed` more bytes fit in the budget:
            // the pool's spare images first, then the surfaces least
            // recently used, never one used in this frame (a draw may hold
            // it). Some effects make a new 640-wide target at another
            // address every few frames; each is 94 MB at 3x with 2x2
            // super-sampling, and with only the 600-frame expiry the Area 51
            // boss made 81 of them, past the GPU's memory (findings/51).
            void makeRoom(uint64_t needed)
            {
                uint64_t total = surfaceBytes();
                if (needed != UINT64_MAX && total + needed <= m_surfaceBudget)
                    return;
                m_imagePool.clear();
                m_replacedTextures.clear();
                m_replacedBytes = 0u;
                // Smooth Motion's twins the last pictures did not use: before
                // any surface of the game's (drawFrame makes them again).
                m_twins.erase(std::remove_if(m_twins.begin(), m_twins.end(),
                                             [&](const std::shared_ptr<Surface> &s) { return s->lastUse + 2u < m_frameNumber; }),
                              m_twins.end());
                total = surfaceBytes();
                while (needed == UINT64_MAX || total + needed > m_surfaceBudget)
                {
                    Surface *oldest = nullptr;
                    for (auto &o : m_surfaces)
                        if (o->lastUse < m_frameNumber && (!oldest || o->lastUse < oldest->lastUse))
                            oldest = o.get();
                    if (!oldest)
                        break; // everything is this frame's: over the budget for now
                    endPass();
                    const uint64_t freed = oldest->image ? imageBytes(oldest->width, oldest->height, oldest->depth) : 0u;
                    m_surfaces.erase(std::remove_if(m_surfaces.begin(), m_surfaces.end(),
                                                    [&](const std::shared_ptr<Surface> &o) { return o.get() == oldest; }),
                                     m_surfaces.end());
                    total -= std::min(total, freed);
                    ++m_stats.surfacesEvicted;
                }
            }

            bool alive(const Surface *surface) const
            {
                for (const auto &s : m_surfaces)
                    if (s.get() == surface)
                        return true;
                return false;
            }

            void removeSurface(Surface *surface)
            {
                endPass();
                // Its image goes to the pool, in the attachment layout (a
                // reused surface starts with initialized = false and is
                // cleared before use).
                if (m_smooth && surface->image && readLater(surface))
                    m_retired.push_back({surface->shared_from_this(), m_frameNumber});
                else if (surface->image && (!surface->sampled || m_cmd) && m_imagePool.size() < 8u)
                {
                    if (surface->sampled)
                        ensureAttachment(*surface);
                    m_imagePool.push_back(surface->image);
                    surface->image.reset(); // a kept frame may still know the surface: the image is another's now
                }
                m_surfaces.erase(std::remove_if(m_surfaces.begin(), m_surfaces.end(),
                                                [&](const std::shared_ptr<Surface> &s) { return s.get() == surface; }),
                                 m_surfaces.end());
            }

            // Surfaces not used for a while are let go (a buffer the game no
            // longer draws into).
            void evictUnused()
            {
                const uint64_t now = m_frameNumber;
                m_surfaces.erase(std::remove_if(m_surfaces.begin(), m_surfaces.end(),
                                                [&](const std::shared_ptr<Surface> &s) { return now - s->lastUse > 600u; }),
                                 m_surfaces.end());
                m_twins.erase(std::remove_if(m_twins.begin(), m_twins.end(),
                                             [&](const std::shared_ptr<Surface> &s) { return now - s->lastUse > 30u; }),
                              m_twins.end());
                for (auto it = m_textures.begin(); it != m_textures.end();)
                {
                    if (now - it->second.lastUse > 120u)
                        it = m_textures.erase(it);
                    else
                        ++it;
                }
                for (auto it = m_replacedTextures.begin(); it != m_replacedTextures.end();)
                {
                    if (now - it->second.lastUse > kReplacedTextureFrames)
                    {
                        m_replacedBytes -= it->second.bytes;
                        it = m_replacedTextures.erase(it);
                    }
                    else
                        ++it;
                }
            }

            // The copy for a draw that samples its own colour surface: the
            // texture's rows (TEX0 TW/TH from sourceRow, in target pixels) go
            // from the surface to a scratch image of the same size, at the same
            // place, so the draw's texture coordinates stay as they are. Null
            // when no scratch image could be made (the draw is then skipped).
            Vulkan::Image *feedbackCopy(Surface &surface, const DrawKey &k, uint32_t sourceRow)
            {
                endPass(); // copies and barriers only outside a render pass
                if (!surface.initialized)
                    initializeSurface(surface);
                if (!m_feedbackImage || m_feedbackImage->get_width() != surface.width ||
                    m_feedbackImage->get_height() != surface.height)
                {
                    auto info = Vulkan::ImageCreateInfo::immutable_2d_image(surface.width, surface.height,
                                                                           VK_FORMAT_R16G16B16A16_SFLOAT);
                    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                    info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                    info.misc = 0;
                    m_feedbackImage = m_device->create_image(info);
                    m_feedbackSampled = false;
                    if (!m_feedbackImage)
                        return nullptr;
                }
                // The rows and columns the texture can address, in PS2 pixels,
                // then in the surface's pixels.
                const uint32_t texWidth = 1u << std::min<uint32_t>(k.tex0.tw, 10u);
                const uint32_t texHeight = 1u << std::min<uint32_t>(k.tex0.th, 10u);
                const uint32_t psWidth = std::min(texWidth, surface.fbw * 64u);
                const uint32_t psTop = std::min(sourceRow, surface.lines);
                const uint32_t psBottom = std::min(sourceRow + texHeight, surface.lines);
                const uint32_t x1 = std::min(surface.width, uint32_t(std::ceil(psWidth * m_scaleX)));
                const uint32_t y0 = std::min(surface.height, uint32_t(std::floor(psTop * m_scaleY)));
                const uint32_t y1 = std::min(surface.height, uint32_t(std::ceil(psBottom * m_scaleY)));
                if (x1 == 0u || y1 <= y0)
                    return nullptr;
                const VkImageLayout from =
                    surface.sampled ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
                m_cmd->image_barrier(*surface.image, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_READ_BIT);
                // The scratch image's earlier contents outside the copied rows
                // are never sampled by this draw: UNDEFINED discards them.
                m_cmd->image_barrier(*m_feedbackImage,
                                     m_feedbackSampled ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                const VkOffset3D offset = {0, int32_t(y0), 0};
                const VkExtent3D extent = {x1, y1 - y0, 1u};
                m_cmd->copy_image(*m_feedbackImage, *surface.image, offset, offset, extent,
                                  {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
                m_cmd->image_barrier(*surface.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                surface.sampled = false;
                m_cmd->image_barrier(*m_feedbackImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                m_feedbackSampled = true;
                return m_feedbackImage.get();
            }

            void ensureAttachment(Surface &s)
            {
                if (!s.sampled)
                    return;
                m_cmd->image_barrier(*s.image, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                s.sampled = false;
            }

            void ensureSampled(Surface &s)
            {
                if (s.sampled)
                    return;
                if (!s.initialized)
                    initializeSurface(s);
                m_cmd->image_barrier(*s.image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                s.sampled = true;
            }

            // A surface's first use clears it (GS memory starts as zeros
            // here, as in the CPU GS).
            void initializeSurface(Surface &s)
            {
                Vulkan::RenderPassInfo rp;
                if (s.depth)
                {
                    rp.depth_stencil = &s.image->get_view();
                    rp.op_flags = Vulkan::RENDER_PASS_OP_CLEAR_DEPTH_STENCIL_BIT |
                                  Vulkan::RENDER_PASS_OP_STORE_DEPTH_STENCIL_BIT;
                    rp.clear_depth_stencil.depth = 0.0f;
                }
                else
                {
                    rp.num_color_attachments = 1;
                    rp.color_attachments[0] = &s.image->get_view();
                    rp.clear_attachments = 1u;
                    rp.store_attachments = 1u;
                }
                m_cmd->begin_render_pass(rp);
                m_cmd->end_render_pass();
                s.initialized = true;
            }

            // ---- passes --------------------------------------------------

            // A pass into these two. A draw without a depth buffer also goes
            // into an open pass that has one, with the test ALWAYS and no write
            // (nothing of it is used, and the two share pixel positions): the
            // 2D and effects between the 3D's draws do not end its pass
            // (findings/80 s.4). m_passDepth says what the pass has.
            void beginPass(Surface *color, Surface *depth)
            {
                if (m_passOpen && color == m_passColor && (depth == m_passDepth || !depth))
                    return;
                if (m_passOpen)
                    ++(color == m_passColor ? m_stats.passesForDepth : m_stats.passesForTarget);
                endPass();
                for (Surface *s : {color, depth})
                {
                    if (!s)
                        continue;
                    ensureAttachment(*s);
                    if (!s->initialized)
                        initializeSurface(*s);
                }
                Vulkan::RenderPassInfo rp;
                if (color)
                {
                    rp.num_color_attachments = 1;
                    rp.color_attachments[0] = &color->image->get_view();
                    rp.load_attachments = 1u;
                    rp.store_attachments = 1u;
                }
                if (depth)
                {
                    rp.depth_stencil = &depth->image->get_view();
                    rp.op_flags = Vulkan::RENDER_PASS_OP_LOAD_DEPTH_STENCIL_BIT |
                                  Vulkan::RENDER_PASS_OP_STORE_DEPTH_STENCIL_BIT;
                }
                m_cmd->begin_render_pass(rp);
                m_passOpen = true;
                m_passColor = color;
                m_passDepth = depth;
                m_passWidth = color ? color->width : depth->width;
                m_passHeight = color ? color->height : depth->height;
                ++m_stats.passes;
            }

            void endPass()
            {
                if (!m_passOpen)
                    return;
                flushDraw();
                m_cmd->end_render_pass();
                m_passOpen = false;
                m_state.key = nullptr;
                m_passColor = nullptr;
                m_passDepth = nullptr;
            }

            // ---- GS memory -----------------------------------------------

            // A host-to-local transfer starts: colour surfaces in its pages
            // (a conservative range) end.
            void endUploadedSurfaces(const GSTransferCommand &t)
            {
                uint32_t firstPage = 0, endPage = 0;
                pageRange(t.bitbltbuf.dbp, t.bitbltbuf.dbw, t.bitbltbuf.dpsm,
                          uint32_t(t.trxpos.dsay) + std::max<uint32_t>(1u, t.trxreg.rrh), firstPage, endPage);
                // The pages now hold the upload: a colour surface drawn
                // there ends (a depth surface stays: the game uploads
                // pictures into the depth buffer's memory between 3D frames
                // and clears it before the next, findings/33 s.4).
                for (size_t i = 0; i < m_surfaces.size();)
                {
                    Surface &s = *m_surfaces[i];
                    if (firstPage < s.base + s.usedPages() && endPage > s.base && !s.depth)
                    {
                        removeSurface(&s);
                        continue;
                    }
                    ++i;
                }
            }

            // The transfer's data changed GS memory (often it does not: the
            // game uploads many textures again every frame). Textures made
            // from those pages are checked the next time they are used.
            void markUploaded(const GSTransferCommand &t)
            {
                // DBW 0 counts as 1, as in GSCpuBackend::UploadImage.
                forEachPageRun(t.bitbltbuf.dpsm, t.bitbltbuf.dbp, std::max<uint32_t>(1u, t.bitbltbuf.dbw), t.trxpos.dsax,
                               t.trxpos.dsay, t.trxreg.rrw, t.trxreg.rrh,
                               [&](uint32_t first, uint32_t count) { m_pageWrites.mark(first, count); });
            }

            // CLD (GS manual 7.2, TEX0): when a CLUT load happens; CBP0/1
            // remember the last loaded address for the compare modes.
            void loadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
            {
                switch (tex0.cld)
                {
                case 1u:
                    break;
                case 2u:
                    m_clutCbp[0] = tex0.cbp;
                    break;
                case 3u:
                    m_clutCbp[1] = tex0.cbp;
                    break;
                case 4u:
                    if (m_clutCbp[0] == tex0.cbp)
                        return;
                    m_clutCbp[0] = tex0.cbp;
                    break;
                case 5u:
                    if (m_clutCbp[1] == tex0.cbp)
                        return;
                    m_clutCbp[1] = tex0.cbp;
                    break;
                default:
                    return;
                }
                const bool fourBit = tex0.psm == 0x14u || tex0.psm == 0x24u || tex0.psm == 0x2Cu;
                const bool sixteenBit = tex0.cpsm == 0x02u || tex0.cpsm == 0x0Au;
                const uint32_t entries = fourBit ? 16u : 256u;
                // CSA in units of 16 entries (32-bit CLUTs: 0-15). As
                // PS2Recomp's CPU GS (GSCpuBackend::LoadClutUnlocked): a
                // 4-bit CLUT goes to entries CSA*16 on; an 8-bit 32-bit CSM1
                // CLUT loads only its entries from CSA*16 up, each to its
                // own index.
                const uint32_t start = (uint32_t(tex0.csa) & (sixteenBit ? 0x1Fu : 0x0Fu)) * 16u;
                const bool suffix = tex0.csm == 0u && !sixteenBit && !fourBit;
                // CSM1: a 16x16 (or 8x2) image. CSM2: a line at COU, COV in a
                // buffer CBW wide.
                uint32_t source[256];
                if (tex0.csm == 0u)
                    GSMem::ReadRows(m_vram.data(), tex0.cpsm, tex0.cbp, 1u, 0u, 0u, fourBit ? 8u : 16u, fourBit ? 2u : 16u, source);
                else
                    GSMem::ReadRows(m_vram.data(), tex0.cpsm, tex0.cbp, texclut.cbw ? texclut.cbw : 1u, uint32_t(texclut.cou) * 16u,
                                    texclut.cov, entries, 1u, source);
                for (uint32_t i = suffix ? start : 0u; i < entries; ++i)
                {
                    // CSM1 has entries 8-15 and 16-23 of each 32 swapped.
                    const uint32_t at = (tex0.csm != 0u || fourBit) ? i : ((i & ~0x18u) | ((i & 0x08u) << 1u) | ((i & 0x10u) >> 1u));
                    const uint32_t raw = source[at];
                    m_clut[(suffix ? i : start + i) & 0x1FFu] = sixteenBit ? expand16(raw, 0u) : raw;
                    m_clutIsSixteen = sixteenBit;
                }
                // Textures key on the CLUT's contents, not on the load: the
                // game reloads the same CLUT with every TEX0.
                m_clutHash = hashContent(m_clut, sizeof(m_clut), m_clutIsSixteen ? 1u : 2u);
            }

            // A 16-bit texel (or CLUT entry) as 32-bit RGBA; alpha from TEXA
            // later (A bit kept in bit 31 here).
            static uint32_t expand16(uint32_t c, uint32_t)
            {
                const uint32_t r = (c & 0x1Fu) << 3;
                const uint32_t g = ((c >> 5) & 0x1Fu) << 3;
                const uint32_t b = ((c >> 10) & 0x1Fu) << 3;
                return r | (g << 8) | (b << 16) | ((c & 0x8000u) ? 0x80000000u : 0u);
            }

            // Mip levels beyond the first a draw can read (TEX1 MXL when MMIN
            // is a mipmap filter, 2-5; at most 6; none for UV-addressed
            // draws, which the GS does not mipmap here, as the CPU GS).
            static uint32_t mipLevels(const DrawKey &k)
            {
                const uint32_t mmin = uint32_t((k.tex1 >> 6) & 7u);
                if (mmin < 2u || mmin > 5u || k.fst)
                    return 0u;
                const uint32_t mxl = std::min<uint32_t>(uint32_t((k.tex1 >> 2) & 7u), 6u);
                const uint32_t tw = std::min<uint32_t>(k.tex0.tw, 10u), th = std::min<uint32_t>(k.tex0.th, 10u);
                return std::min(mxl, std::max(tw, th));
            }

            // The texture for a draw, decoded from GS memory (cached).
            Vulkan::ImageHandle texture(const DrawKey &k)
            {
                const GSTex0Reg &t = k.tex0;
                const uint32_t w = 1u << std::min<uint32_t>(t.tw, 10u);
                const uint32_t h = 1u << std::min<uint32_t>(t.th, 10u);
                // Key: address, format, size, width, TEXA, and the CLUT
                // load it uses (indexed formats).
                uint64_t hash = 1469598103934665603ull;
                auto mix = [&](uint64_t v) { hash = (hash ^ v) * 1099511628211ull; };
                mix(t.tbp0);
                mix(t.tbw);
                mix(t.psm);
                mix(w);
                mix(h);
                mix(t.tcc);
                mix(k.ta0 | (k.ta1 << 8) | (k.aem << 16));
                const uint32_t levels = mipLevels(k) + 1u;
                if (levels > 1u)
                {
                    mix(levels);
                    mix(k.miptbp1);
                    mix(k.miptbp2);
                }
                if (isIndexedPsm(t.psm))
                {
                    mix(m_clutHash);
                    mix(t.csa);
                    mix(t.cpsm);
                }
                // Each level's address and width (TEX0 for level 0, MIPTBP1
                // for 1-3, MIPTBP2 for 4-6: TBP 14 bits, TBW 6 bits, 20 bits
                // per level).
                uint32_t levelTbp[7] = {t.tbp0};
                uint32_t levelTbw[7] = {std::max<uint32_t>(1u, t.tbw)};
                for (uint32_t level = 1; level < levels; ++level)
                {
                    const uint64_t mip = level <= 3u ? k.miptbp1 : k.miptbp2;
                    const uint32_t slot = (level - 1u) % 3u;
                    levelTbp[level] = uint32_t((mip >> (20u * slot)) & 0x3FFFu);
                    levelTbw[level] = std::max<uint32_t>(1u, uint32_t((mip >> (20u * slot + 14u)) & 0x3Fu));
                }
                // The pages of GS memory the texture is read from.
                auto forEachRun = [&](auto &&visit) {
                    for (uint32_t level = 0; level < levels; ++level)
                        forEachPageRun(t.psm, levelTbp[level], levelTbw[level], 0u, 0u, std::max(1u, w >> level),
                                       std::max(1u, h >> level), visit);
                };
                uint64_t content = 0;
                auto found = m_textures.find(hash);
                if (found != m_textures.end())
                {
                    DecodedTexture &cached = found->second;
                    cached.lastUse = m_frameNumber;
                    uint64_t newest = 0;
                    forEachRun([&](uint32_t first, uint32_t count) { newest = std::max(newest, m_pageWrites.newest(first, count)); });
                    if (newest <= cached.checkedAt)
                        return cached.image;
                }
                content = 1469598103934665603ull;
                forEachRun([&](uint32_t first, uint32_t count) {
                    content = hashContent(m_vram.data() + size_t(first) * kGsPageBytes, size_t(count) * kGsPageBytes, content);
                });
                DecodedTexture &entry = found != m_textures.end() ? found->second : m_textures[hash];
                const uint64_t checkedAt = m_pageWrites.now();
                if (entry.image && entry.contentHash == content)
                {
                    entry.checkedAt = checkedAt;
                    ++m_stats.revalidated;
                    return entry.image;
                }
                // Other contents: this texture is put aside, and its former
                // contents may be among the ones put aside before (pages used
                // for one texture after another, in every frame).
                if (entry.image)
                    keepReplaced(hash, entry);
                entry.lastUse = m_frameNumber;
                entry.contentHash = content;
                entry.checkedAt = checkedAt;
                entry.image = takeReplaced(hash, content);
                if (entry.image)
                {
                    ++m_stats.foundAgain;
                    return entry.image;
                }
                // Decoded: indexed formats through a table of their final
                // colours, the others texel by texel.
                const bool indexed = isIndexedPsm(t.psm);
                uint32_t colours[256];
                if (indexed)
                    for (uint32_t i = 0; i < 256u; ++i)
                        colours[i] = decodeTexel(i, k);
                Vulkan::ImageInitialData initial[7];
                for (uint32_t level = 0; level < levels; ++level)
                {
                    const uint32_t lw = std::max(1u, w >> level);
                    const uint32_t lh = std::max(1u, h >> level);
                    std::vector<uint32_t> &texels = m_texels[level];
                    texels.resize(size_t(lw) * lh);
                    GSMem::ReadRows(m_vram.data(), t.psm, levelTbp[level], levelTbw[level], 0u, 0u, lw, lh, texels.data());
                    if (indexed)
                        for (uint32_t &texel : texels)
                            texel = colours[texel & 0xFFu];
                    else
                        for (uint32_t &texel : texels)
                            texel = decodeTexel(texel, k);
                    initial[level] = {texels.data(), 0, 0};
                }
                auto info = Vulkan::ImageCreateInfo::immutable_2d_image(w, h, VK_FORMAT_R8G8B8A8_UNORM);
                info.levels = levels;
                entry.image = m_device->create_image(info, initial);
                ++m_stats.decoded;
                return entry.image;
            }

            // The textures put aside, by texture key and contents.
            static uint64_t replacedKey(uint64_t key, uint64_t content) { return key + content * 0x9E3779B97F4A7C15ull; }

            void keepReplaced(uint64_t key, const DecodedTexture &texture)
            {
                ReplacedTexture replaced;
                replaced.image = texture.image;
                replaced.lastUse = m_frameNumber;
                for (uint32_t level = 0; level < texture.image->get_create_info().levels; ++level)
                    replaced.bytes += uint64_t(texture.image->get_width(level)) * texture.image->get_height(level) * 4u;
                if (m_replacedBytes + replaced.bytes > kReplacedTextureBytes)
                    return; // dropped, as every replaced texture was before
                if (m_replacedTextures.emplace(replacedKey(key, texture.contentHash), replaced).second)
                    m_replacedBytes += replaced.bytes;
            }

            // The image of texture `key` with these contents, or null.
            Vulkan::ImageHandle takeReplaced(uint64_t key, uint64_t content)
            {
                const auto found = m_replacedTextures.find(replacedKey(key, content));
                if (found == m_replacedTextures.end())
                    return {};
                Vulkan::ImageHandle image = found->second.image;
                m_replacedBytes -= found->second.bytes;
                m_replacedTextures.erase(found);
                return image;
            }

            // A displayed buffer that was never drawn into (only uploaded):
            // its rectangle decoded from GS memory, 1 pixel per PS2 pixel.
            Vulkan::ImageHandle decodeDisplay(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t dbx, uint32_t dby,
                                              uint32_t width, uint32_t height)
            {
                std::vector<uint32_t> pixels(size_t(width) * height);
                const bool sixteen = psm == 0x02u || psm == 0x0Au;
                GSMem::ReadRows(m_vram.data(), psm, fbp * 32u, fbw, dbx, dby, width, height, pixels.data());
                for (uint32_t &c : pixels)
                    c = (sixteen ? expand16(c, 0u) : c) | 0xFF000000u;
                auto info = Vulkan::ImageCreateInfo::immutable_2d_image(width, height, VK_FORMAT_R8G8B8A8_UNORM);
                Vulkan::ImageInitialData initial = {pixels.data(), 0, 0};
                return m_device->create_image(info, &initial);
            }

            // A texel as GS RGBA (0-255), with TEXA for formats without a
            // full alpha (GS manual 7.2 "TEXA").
            uint32_t decodeTexel(uint32_t raw, const DrawKey &k) const
            {
                const uint32_t psm = k.tex0.psm;
                uint32_t c;
                bool sixteen = false;
                bool twentyFour = false;
                if (isIndexedPsm(psm))
                {
                    c = m_clut[(raw + (k.tex0.csa & 0x0Fu) * 16u * (psm == 0x13u || psm == 0x1Bu ? 0u : 1u)) & 0x1FFu];
                    sixteen = m_clutIsSixteen;
                    twentyFour = k.tex0.cpsm == 0x01u;
                }
                else if (psm == 0x02u || psm == 0x0Au)
                {
                    c = expand16(raw, 0u);
                    sixteen = true;
                }
                else
                {
                    c = raw;
                    twentyFour = psm == 0x01u;
                }
                if (sixteen)
                {
                    const bool aBit = (c & 0x80000000u) != 0u;
                    const uint32_t rgb = c & 0x00FFFFFFu;
                    const uint32_t a = aBit ? k.ta1 : ((k.aem && rgb == 0u) ? 0u : k.ta0);
                    return rgb | (a << 24);
                }
                if (twentyFour)
                {
                    const uint32_t rgb = c & 0x00FFFFFFu;
                    const uint32_t a = (k.aem && rgb == 0u) ? 0u : k.ta0;
                    return rgb | (a << 24);
                }
                return c;
            }

            // ---- drawing -------------------------------------------------

            // What a draw's commands depend on, but for its vertices.
            struct DrawState
            {
                const DrawKey *key = nullptr; // in the frame being drawn; null: nothing to compare with
                const Surface *depth = nullptr;
                const Surface *source = nullptr;
                uint32_t row = 0;
                uint32_t sourceRow = 0;
                const Vulkan::Image *texture = nullptr;

                bool sameAs(const DrawState &o) const
                {
                    return key && depth == o.depth && source == o.source && row == o.row && sourceRow == o.sourceRow &&
                           texture == o.texture && key->drawsAs(*o.key);
                }
            };

            struct BlendSetup
            {
                bool enable = false;
                VkBlendFactor src = VK_BLEND_FACTOR_ONE;
                VkBlendFactor dst = VK_BLEND_FACTOR_ZERO;
                VkBlendOp op = VK_BLEND_OP_ADD;
                float constant = 1.0f;
            };

            // (A - B) * C + D (GS manual 7.2 "ALPHA"): A, B, D are Cs, Cd
            // or 0, C is As, Ad or FIX (128 = 1.0). The colour target holds
            // alpha / 128, so As and Ad are SRC_ALPHA and DST_ALPHA.
            BlendSetup blend(const DrawKey &k)
            {
                BlendSetup b;
                if (!k.abe)
                    return b;
                const uint32_t A = k.alpha & 3u, B = (k.alpha >> 2) & 3u, C = (k.alpha >> 4) & 3u,
                               D = (k.alpha >> 6) & 3u;
                b.enable = true;
                b.constant = static_cast<float>((k.alpha >> 32) & 0xFFu) / 128.0f;
                const VkBlendFactor c = C == 0u ? VK_BLEND_FACTOR_SRC_ALPHA
                                        : C == 1u ? VK_BLEND_FACTOR_DST_ALPHA
                                                  : VK_BLEND_FACTOR_CONSTANT_ALPHA;
                const VkBlendFactor oneMinusC = C == 0u ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
                                                : C == 1u ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA
                                                          : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
                constexpr uint32_t Cs = 0u, Cd = 1u, Z = 2u;
                auto set = [&](VkBlendFactor src, VkBlendFactor dst, VkBlendOp op) {
                    b.src = src;
                    b.dst = dst;
                    b.op = op;
                };
                if (A == B || (A == Z && B == 3u) || (A == 3u && B == Z))
                {
                    // (x - x) * C + D = D
                    set(D == Cs ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO,
                        D == Cd ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
                }
                else if (A == Cs && B == Cd)
                {
                    if (D == Cd)
                        set(c, oneMinusC, VK_BLEND_OP_ADD);
                    else if (D == Z)
                        set(c, c, VK_BLEND_OP_SUBTRACT);
                    else
                    {
                        set(c, oneMinusC, VK_BLEND_OP_ADD); // Cs*(1+C) - Cd*C: approximated
                        ++m_stats.blendApproximated;
                    }
                }
                else if (A == Cs && B == Z)
                {
                    if (D == Cd)
                        set(c, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD);
                    else if (D == Z)
                        set(c, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
                    else
                    {
                        set(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD); // Cs*(1+C): approximated
                        ++m_stats.blendApproximated;
                    }
                }
                else if (A == Cd && B == Cs)
                {
                    if (D == Cs)
                        set(oneMinusC, c, VK_BLEND_OP_ADD);
                    else if (D == Z)
                        set(c, c, VK_BLEND_OP_REVERSE_SUBTRACT);
                    else
                    {
                        set(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD); // approximated
                        ++m_stats.blendApproximated;
                    }
                }
                else if (A == Cd && B == Z)
                {
                    if (D == Cs)
                        set(VK_BLEND_FACTOR_ONE, c, VK_BLEND_OP_ADD);
                    else if (D == Z)
                        set(VK_BLEND_FACTOR_ZERO, c, VK_BLEND_OP_ADD);
                    else
                    {
                        set(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD); // Cd*(1+C): approximated
                        ++m_stats.blendApproximated;
                    }
                }
                else if (A == Z && B == Cs)
                {
                    if (D == Cd)
                        set(c, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_REVERSE_SUBTRACT);
                    else if (D == Cs)
                        set(oneMinusC, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
                    else
                        set(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
                }
                else if (A == Z && B == Cd)
                {
                    if (D == Cs)
                        set(VK_BLEND_FACTOR_ONE, c, VK_BLEND_OP_SUBTRACT);
                    else if (D == Cd)
                        set(VK_BLEND_FACTOR_ZERO, oneMinusC, VK_BLEND_OP_ADD);
                    else
                        set(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
                }
                else
                {
                    ++m_stats.blendApproximated; // reserved values
                }
                return b;
            }

            // ---- vertices ------------------------------------------------

            // A frame's vertices go into one buffer, in the order they are
            // drawn, so a draw has no buffer of its own to make, bind or
            // give back (Granite's allocate_vertex_data makes a Vulkan buffer
            // for every draw over 4 KB, about 110 vertices). There is one
            // buffer per frame context: execute() and drawSmooth()
            // end with next_frame_context(), so when a buffer's turn comes again the
            // GPU is done with it (findings/80 s.3).
            void openVertexBuffer(size_t vertices)
            {
                Vulkan::BufferHandle &buffer = m_vertexBuffers[m_contextNumber % kFrameContexts];
                // Room for the few draws that write their vertices twice.
                const VkDeviceSize needed = VkDeviceSize(vertices + 1024u) * sizeof(Vertex);
                if (!buffer || buffer->get_create_info().size < needed)
                {
                    VkDeviceSize size = 1u << 20;
                    while (size < needed)
                        size <<= 1u;
                    Vulkan::BufferCreateInfo info = {};
                    info.domain = Vulkan::BufferDomain::LinkedDeviceHost; // as Granite's own vertex blocks
                    info.size = size;
                    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
                    buffer = m_device->create_buffer(info);
                }
                m_vertexBuffer = buffer.get();
                m_vertexMemory = buffer ? static_cast<Vertex *>(m_device->map_host_buffer(*buffer, Vulkan::MEMORY_ACCESS_WRITE_BIT))
                                        : nullptr;
                m_vertexRoom = m_vertexMemory ? uint32_t(buffer->get_create_info().size / sizeof(Vertex)) : 0u;
                m_vertexCount = 0;
            }

            void closeVertexBuffer()
            {
                if (m_vertexMemory)
                    m_device->unmap_host_buffer(*m_vertexBuffer, Vulkan::MEMORY_ACCESS_WRITE_BIT);
                m_vertexBuffer = nullptr;
                m_vertexMemory = nullptr;
                m_vertexRoom = 0;
            }

            // Vertices for the next draws, bound: where the first one is.
            // `out` is GPU memory mapped write-combined: write it once, from
            // the start to the end, and never read it (reads are many times
            // slower, findings/65 s.9).
            uint32_t allocateVertices(uint32_t count, Vertex *&out)
            {
                const bool elsewhere = count > m_vertexRoom - m_vertexCount;
                if (elsewhere || m_vertexElsewhere)
                    flushDraw(); // it is in the buffer bound until now
                m_vertexElsewhere = elsewhere;
                if (elsewhere)
                {
                    out = static_cast<Vertex *>(m_cmd->allocate_vertex_data(0, count * sizeof(Vertex), sizeof(Vertex)));
                    return 0u;
                }
                m_cmd->set_vertex_binding(0, *m_vertexBuffer, 0, sizeof(Vertex));
                out = m_vertexMemory + m_vertexCount;
                const uint32_t first = m_vertexCount;
                m_vertexCount += count;
                return first;
            }

            // A draw's vertices for the GPU.
            uint32_t placeVertices(const Vertex *vertices, uint32_t count, bool closeGaps)
            {
                Vertex *out = nullptr;
                const uint32_t first = allocateVertices(count, out);
                if (closeGaps)
                {
                    m_gapCloser.find(vertices, count, m_scaleX, m_scaleY, closeGapsAmount());
                    if (m_keepShown)
                    {
                        m_gapCloser.write(m_keepShown, vertices, count);
                        std::memcpy(static_cast<void *>(out), m_keepShown, count * sizeof(Vertex));
                    }
                    else
                        m_gapCloser.write(out, vertices, count);
                }
                else
                    std::memcpy(static_cast<void *>(out), vertices, count * sizeof(Vertex));
                return first;
            }

            // The same with each vertex's depth replaced by its colour read as
            // a depth value of format `zpsm` (colour drawn at a depth
            // buffer's address).
            uint32_t placeDepthVertices(const Vertex *vertices, uint32_t count, uint32_t zpsm)
            {
                Vertex *out = nullptr;
                const uint32_t first = allocateVertices(count, out);
                const uint32_t mask = zpsm == 0x31u                       ? 0xFFFFFFu
                                      : (zpsm == 0x32u || zpsm == 0x3Au) ? 0xFFFFu
                                                                         : 0xFFFFFFFFu;
                for (uint32_t i = 0; i < count; ++i)
                {
                    Vertex v = vertices[i];
                    v.depth = static_cast<float>(double(v.rgba & mask) * (1.0 / 4294967296.0));
                    out[i] = v;
                }
                return first;
            }

            // ---- draw calls ----------------------------------------------

            // Draws `count` vertices from `first` on with the state set now.
            // The call waits until something changes, so that draws that
            // follow each other in the buffer with the same state are one
            // (Vulkan blends a call's primitives in their order, as it does
            // calls).
            void emit(uint32_t first, uint32_t count)
            {
                if (m_waitingCount != 0u && first == m_waitingFirst + m_waitingCount)
                {
                    m_waitingCount += count;
                    ++m_stats.drawsJoined;
                    return;
                }
                flushDraw();
                m_waitingFirst = first;
                m_waitingCount = count;
            }

            // Before anything in m_cmd changes: prepareDraw, usePipeline,
            // pushFlags and endPass call it.
            void flushDraw()
            {
                if (m_waitingCount == 0u)
                    return;
                const uint32_t count = std::exchange(m_waitingCount, 0u);
                if (m_newPipeline == 0u)
                {
                    m_cmd->draw(count, 1, m_waitingFirst);
                    return;
                }
                const double from = steadySeconds();
                {
                    hitch_log::Scope timed(hitch_log::Cause::ShaderCompile); // the log's [hitch] lines (findings/77)
                    m_cmd->draw(count, 1, m_waitingFirst);
                }
                m_pipelines.firstDraw(m_newPipeline - 1u, (steadySeconds() - from) * 1000.0);
                m_newPipeline = 0u;
            }

            // The pipeline of the next emit().
            void usePipeline(const PipelineKey &state)
            {
                flushDraw();
                const PipelineKey key = state.canonical();
                setKeyState(*m_cmd, key);
                const uint32_t packed = key.pack();
                if (m_pipelines.drawing(packed))
                    m_newPipeline = packed + 1u;
            }

            void setScissor(const DrawKey &k, uint32_t rowOffset)
            {
                const float sx = m_scaleX;
                const float sy = m_scaleY;
                int32_t x0 = int32_t(std::floor(k.scissorX0 * sx));
                int32_t y0 = int32_t(std::floor((k.scissorY0 + rowOffset) * sy));
                int32_t x1 = int32_t(std::ceil((k.scissorX1 + 1u) * sx));
                int32_t y1 = int32_t(std::ceil((k.scissorY1 + 1u + rowOffset) * sy));
                x0 = std::clamp<int32_t>(x0, 0, int32_t(m_passWidth));
                y0 = std::clamp<int32_t>(y0, 0, int32_t(m_passHeight));
                x1 = std::clamp<int32_t>(x1, x0, int32_t(m_passWidth));
                y1 = std::clamp<int32_t>(y1, y0, int32_t(m_passHeight));
                m_cmd->set_scissor({{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}});
            }

            // Tools (BEN10_NATIVE_PIXEL=x,y): on frames whose VBlank is a
            // multiple of 300, every draw whose bounding box holds that
            // pixel of its buffer is printed, with its state.
            void tracePixel(const Frame &frame, const Command &c, const DrawKey &k, const Vertex *v, const char *what)
            {
                if (m_tracePixelX < 0 || (frame.vblank % 300u) != 0u)
                    return;
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (uint32_t i = 0; i < c.count; ++i)
                {
                    x0 = std::min(x0, v[i].x);
                    x1 = std::max(x1, v[i].x);
                    y0 = std::min(y0, v[i].y);
                    y1 = std::max(y1, v[i].y);
                }
                if (m_tracePixelX < x0 || m_tracePixelX > x1 || m_tracePixelY < y0 || m_tracePixelY > y1)
                    return;
                std::fprintf(stderr,
                             "[gs-native-pixel] vblank %llu %s: fbp 0x%x fbw %u fpsm 0x%x fbmsk %08x zbp 0x%x zmsk %u test %llx "
                             "alpha %llx abe %u fba %u pabe %u | tme %u fst %u tbp0 0x%x tbw %u psm 0x%x tw %u th %u tcc %u "
                             "tfx %u tex1 %llx clamp %llx | %u vertices, rgba %08x q %g\n",
                             static_cast<unsigned long long>(frame.vblank), what, k.fbp, k.fbw, k.fpsm, k.fbmsk, k.zbp,
                             k.zmsk, static_cast<unsigned long long>(k.test), static_cast<unsigned long long>(k.alpha),
                             k.abe, k.fba, k.pabe, k.tme, k.fst, uint32_t(k.tex0.tbp0), uint32_t(k.tex0.tbw),
                             uint32_t(k.tex0.psm), uint32_t(k.tex0.tw), uint32_t(k.tex0.th), uint32_t(k.tex0.tcc),
                             uint32_t(k.tex0.tfx), static_cast<unsigned long long>(k.tex1),
                             static_cast<unsigned long long>(k.clamp), c.count, v[0].rgba, v[0].q);
            }

            void draw(const Frame &frame, const Command &c)
            {
                const DrawKey &k = frame.keys[c.key];
                const Vertex *vertices = frame.vertices.data() + c.first;
                const TriangleName *names = frame.named && frame.names.size() * 3u == frame.vertices.size()
                                                ? frame.names.data() + c.first / 3u
                                                : nullptr;
                ++m_stats.draws;
                tracePixel(frame, c, k, vertices, "draw");
                if (m_smooth)
                    frameBoundary(k);

                const uint64_t test = k.test;
                const bool zte = (test >> 16) & 1u;
                const uint32_t ztst = (test >> 17) & 3u;
                const bool depthWrite = zte && !k.zmsk;
                const bool depthTest = zte && ztst != 1u;
                const bool needDepth = depthWrite || depthTest;

                // Colour target. Colour at a depth buffer's address writes
                // that depth buffer (the game's depth clear, findings/33 s.4).
                uint32_t colourRow = 0;
                Surface *colour = findSurface(k.fbp, k.fbw, colourRow, k.scissorY1 + 1u);
                const bool writesColour = k.fbmsk != 0xFFFFFFFFu;
                if (colour && colour->depth)
                {
                    ++m_stats.colourIntoDepth;
                    colour->lastUse = m_frameNumber;
                    ResolvedDraw fill;
                    fill.key = &k;
                    fill.colour = colour;
                    fill.colourRow = colourRow;
                    fill.count = c.count;
                    fill.fill = true;
                    record(fill, vertices, names);
                    issueFill(fill, vertices);
                    // The draw's own depth write, if any, follows below
                    // without a colour target.
                    if (!depthWrite)
                        return;
                    colour = nullptr;
                }
                else if (!colour && writesColour)
                {
                    colour = createSurface(false, k.fbp, k.fbw, k.fpsm);
                    colourRow = 0;
                }
                if (colour)
                    colour->lastUse = m_frameNumber;

                // Depth buffer.
                Surface *depth = nullptr;
                uint32_t depthRow = 0;
                if (needDepth)
                {
                    depth = findSurface(k.zbp, k.fbw, depthRow, k.scissorY1 + 1u);
                    if (depth && !depth->depth)
                    {
                        // A depth buffer first seen as colour (its clear came
                        // before the first frame's 3D): it is depth now, from
                        // the same address.
                        const uint32_t base = depth->base;
                        if (colour == depth)
                            colour = nullptr;
                        removeSurface(depth);
                        depth = createSurface(true, base, k.fbw, k.zpsm);
                    }
                    if (!depth)
                    {
                        depth = createSurface(true, k.zbp, k.fbw, k.zpsm);
                        depthRow = 0;
                    }
                    // Creating a surface can remove surfaces inside it.
                    if (colour && !alive(colour))
                    {
                        colour = findSurface(k.fbp, k.fbw, colourRow, k.scissorY1 + 1u);
                        if (!colour && writesColour)
                        {
                            colour = createSurface(false, k.fbp, k.fbw, k.fpsm);
                            colourRow = 0;
                        }
                    }
                    if (depth)
                        depth->lastUse = m_frameNumber;
                    if (depth && colour && (colourRow != depthRow || colour->width != depth->width ||
                                   colour->height != depth->height))
                    {
                        // Colour and depth must share pixel positions in one
                        // pass: not the case here.
                        ++m_stats.depthMismatch;
                        depth = nullptr;
                    }
                }
                if (!colour && !depth)
                    return;
                if (depth)
                    depth->usedLines = std::min(depth->lines, std::max(depth->usedLines, k.scissorY1 + 1u + depthRow));

                // A texture that is a colour surface is sampled from it.
                Surface *sourceSurface = nullptr;
                uint32_t sourceRow = 0;
                if (k.tme && (k.tex0.tbp0 % 32u) == 0u)
                {
                    sourceSurface = findSurface(k.tex0.tbp0 / 32u, k.tex0.tbw, sourceRow);
                    if (sourceSurface && sourceSurface->depth)
                        sourceSurface = nullptr;
                    if (sourceSurface)
                        sourceSurface->lastUse = m_frameNumber; // read this frame: kept by makeRoom
                }
                if (sourceSurface)
                    tracePixel(frame, c, k, vertices,
                               sourceSurface == colour ? "texture from a copy of its own surface" : "texture from a surface");
                ResolvedDraw r;
                r.key = &k;
                r.colour = colour;
                r.depth = depth;
                r.source = sourceSurface;
                r.colourRow = colourRow;
                r.depthRow = depthRow;
                r.sourceRow = sourceRow;
                r.count = c.count;
                if (k.tme && !sourceSurface)
                    r.texture = texture(k);
                record(r, vertices, names);
                issue(r, vertices, 0u);
            }

            // Colour drawn at a depth buffer's address: the depth it means.
            void issueFill(const ResolvedDraw &r, const Vertex *vertices)
            {
                Surface *target = r.colour;
                beginPass(nullptr, target);
                prepareDraw(*r.key, target, r.colourRow, false, false);
                PipelineKey clear;
                clear.colour = false;
                clear.depth = clear.depthTest = clear.depthWrite = true;
                usePipeline(clear);
                pushFlags(0u, 0.0f);
                emit(placeDepthVertices(vertices, r.count, target->psm), r.count);
            }

            // The Vulkan side of a draw. `vertices`: to be placed in the
            // frame's buffer now; null: they are there, from `placed` on.
            void issue(const ResolvedDraw &r, const Vertex *vertices, uint32_t placed)
            {
                const DrawKey &k = *r.key;
                Surface *const colour = r.colour;
                Surface *const depth = r.depth;
                Surface *const sourceSurface = r.source;
                const uint32_t sourceRow = r.sourceRow;
                const Vulkan::ImageHandle &decoded = r.texture;
                const uint64_t test = k.test;
                const bool zte = (test >> 16) & 1u;
                const uint32_t ztst = (test >> 17) & 3u;
                const bool depthWrite = zte && !k.zmsk;
                const bool depthTest = zte && ztst != 1u;
                // Reading the buffer being drawn (a texture inside the colour
                // surface: art kept below the picture, or the picture itself
                // for an effect). The GS reads what memory held before the
                // draw; here the rows the texture can address are copied to
                // a scratch image of the surface's size first, and the draw
                // samples the copy (findings/59). Before, such draws were
                // skipped: HUD parts and effects vanished and flickered.
                Vulkan::Image *feedbackImage = nullptr;
                if (sourceSurface && sourceSurface == colour)
                {
                    feedbackImage = feedbackCopy(*colour, k, sourceRow);
                    if (!feedbackImage)
                    {
                        ++m_stats.feedback;
                        return;
                    }
                    ++m_stats.feedbackCopied;
                }
                if (sourceSurface && !feedbackImage && !sourceSurface->sampled)
                {
                    endPass();
                    ensureSampled(*sourceSurface);
                }

                beginPass(colour, depth);
                const uint32_t row = colour ? r.colourRow : r.depthRow;
                // findings/65 s.7: mesh outlines above 1x, blended or not.
                const bool closeGaps = closeGapsEnabled() && !k.sprite &&
                                       (m_scaleX > 1.001f || m_scaleY > 1.001f);
                uint32_t first = placed;
                if (vertices)
                    first = placeVertices(vertices, r.count, closeGaps);
                else
                    m_cmd->set_vertex_binding(0, *m_vertexBuffer, 0, sizeof(Vertex)); // a pass starts without one
                // As the draw before it in this pass (the game loads the same
                // CLUT or flushes the texture cache between the parts of a
                // model): everything is set already.
                const DrawState state = {&k, depth, sourceSurface, row, sourceRow, decoded.get()};
                if (m_state.sameAs(state))
                {
                    emit(first, r.count);
                    return;
                }
                prepareDraw(k, colour ? colour : depth, row, k.tme != 0u, sourceSurface != nullptr);
                if (k.tme)
                {
                    if (feedbackImage)
                        m_cmd->set_texture(0, 0, feedbackImage->get_view(), Vulkan::StockSampler::NearestClamp);
                    else if (sourceSurface)
                        m_cmd->set_texture(0, 0, sourceSurface->image->get_view(), Vulkan::StockSampler::NearestClamp);
                    else
                        m_cmd->set_texture(0, 0, decoded->get_view(), Vulkan::StockSampler::NearestClamp);
                    setTexturePush(k, sourceSurface, sourceRow);
                }

                // Pipeline state: depth, blend, colour mask.
                PipelineKey key;
                key.textured = k.tme != 0u;
                key.colour = colour != nullptr;
                // The pass may have a depth buffer that this draw does not use:
                // ALWAYS without a write then, one of commonPipelines().
                key.depth = key.depthTest = m_passDepth != nullptr;
                key.depthWrite = depth && depthWrite;
                static const VkCompareOp kZtst[4] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_ALWAYS,
                                                     VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_GREATER};
                key.depthCompare = static_cast<uint8_t>(depth && depthTest ? kZtst[ztst] : VK_COMPARE_OP_ALWAYS);
                const BlendSetup b = blend(k);
                key.blend = b.enable;
                key.src = static_cast<uint8_t>(b.src);
                key.dst = static_cast<uint8_t>(b.dst);
                key.op = static_cast<uint8_t>(b.op);
                if (b.enable)
                {
                    // FIX: a command, not part of the pipeline
                    // (patches/granite/0001, findings/75).
                    const float constants[4] = {b.constant, b.constant, b.constant, b.constant};
                    m_cmd->set_blend_constants(constants);
                }
                uint32_t mask = 0xFu;
                if (!colour)
                    mask = 0u;
                else
                {
                    // FBMSK: a channel whose 8 bits are all masked is not
                    // written; CT24 has no alpha.
                    for (uint32_t ch = 0; ch < 4; ++ch)
                        if (((k.fbmsk >> (ch * 8u)) & 0xFFu) == 0xFFu)
                            mask &= ~(1u << ch);
                    if (k.fpsm == 0x01u)
                        mask &= ~8u;
                }
                key.writeMask = static_cast<uint8_t>(mask);
                usePipeline(key);

                // Alpha test (TEST ATE/ATST/AREF/AFAIL): one draw, or two
                // when failing pixels still write something.
                const bool ate = test & 1u;
                const uint32_t afail = (test >> 12) & 3u;
                if (!ate || ((test >> 1) & 7u) == 1u)
                {
                    pushFlags(0u, 0.0f);
                    emit(first, r.count);
                    remember(state, decoded);
                    return;
                }
                const uint32_t atstFlags = FLAG_ATE | ((test >> 1) & 7u);
                const float aref = static_cast<float>((test >> 4) & 0xFFu);
                pushFlags(atstFlags, aref);
                emit(first, r.count);
                if (afail == 0u)
                {
                    remember(state, decoded);
                    return; // KEEP: failing pixels write nothing
                }
                // The failing pixels: FB_ONLY writes colour without depth,
                // ZB_ONLY depth without colour, RGB_ONLY colour without
                // alpha or depth.
                if (afail == 2u)
                    key.writeMask = 0u;
                else
                {
                    key.depthWrite = false;
                    if (afail == 3u)
                        key.writeMask = static_cast<uint8_t>(mask & 7u);
                }
                usePipeline(key);
                pushFlags(atstFlags | FLAG_ATST_INVERT, aref);
                emit(first, r.count); // the same vertices again; its state is this pass's, not the draw's
            }

            void remember(const DrawState &state, const Vulkan::ImageHandle &texture)
            {
                m_state = state;
                m_stateTexture = texture;
            }

            void prepareDraw(const DrawKey &k, Surface *target, uint32_t rowOffset, bool textured, bool)
            {
                flushDraw();
                m_state.key = nullptr;
                target->usedLines = std::min(target->lines, std::max(target->usedLines, k.scissorY1 + 1u + rowOffset));
                setBaseState(*m_cmd, textured ? m_programTextured : m_program);
                setScissor(k, rowOffset);
                std::memset(&m_push, 0, sizeof(m_push));
                m_push.scale[0] = m_scaleX;
                m_push.scale[1] = m_scaleY;
                m_push.invTargetSize[0] = 1.0f / float(target->width);
                m_push.invTargetSize[1] = 1.0f / float(target->height);
                m_push.rowOffset = float(rowOffset);
                m_push.sourceScale = 1.0f;
                m_push.sourceScaleY = 1.0f;
                m_pushBaseFlags = 0u;
                // 16-bit targets: 5 bits per channel (and DTHE), unless the
                // full-colour option is on.
                m_pushTargetFlags = k.fba ? FLAG_FBA : 0u;
                // Sprites edge-aligned above 1x (prim.vert, findings/43).
                if (k.sprite)
                    m_pushTargetFlags |= FLAG_SPRITE;
                const bool sixteen = !target->depth && (k.fpsm == 0x02u || k.fpsm == 0x0Au);
                if (sixteen && m_options.sixteenBitBuffers)
                {
                    m_pushTargetFlags |= FLAG_DEST16;
                    if (k.dthe)
                    {
                        m_pushTargetFlags |= FLAG_DITHER;
                        m_push.dimx[0] = uint32_t(k.dimx);
                        m_push.dimx[1] = uint32_t(k.dimx >> 32);
                    }
                }
            }

            void setTexturePush(const DrawKey &k, const Surface *source, uint32_t sourceRow)
            {
                const GSTex0Reg &t = k.tex0;
                m_push.textureSize[0] = float(1u << std::min<uint32_t>(t.tw, 10u));
                m_push.textureSize[1] = float(1u << std::min<uint32_t>(t.th, 10u));
                // CLAMP (GS manual 7.2): MINU 4-13, MAXU 14-23, MINV 24-33,
                // MAXV 34-43.
                m_push.regionMin[0] = float((k.clamp >> 4) & 0x3FFu);
                m_push.regionMax[0] = float((k.clamp >> 14) & 0x3FFu);
                m_push.regionMin[1] = float((k.clamp >> 24) & 0x3FFu);
                m_push.regionMax[1] = float((k.clamp >> 34) & 0x3FFu);
                uint32_t flags = (uint32_t(t.tfx) << FLAG_TFX_SHIFT) | (t.tcc ? FLAG_TCC : 0u) |
                                 (k.fst ? FLAG_FST : 0u) | (uint32_t(k.clamp & 3u) << FLAG_WMS_SHIFT) |
                                 (uint32_t((k.clamp >> 2) & 3u) << FLAG_WMT_SHIFT);
                // TEX1 MMAG (bit 5): bilinear when magnifying. With mipmaps
                // the shader picks the level and the filter (MMIN) from Q.
                if ((k.tex1 >> 5) & 1u)
                    flags |= FLAG_LINEAR;
                if (!source)
                {
                    const uint32_t mxl = mipLevels(k);
                    int32_t lodK = int32_t((k.tex1 >> 32) & 0xFFFu);
                    if (lodK & 0x800)
                        lodK -= 0x1000;
                    m_push.lodK = float(lodK);
                    m_push.lodScale = std::ldexp(1.0f, int((k.tex1 >> 19) & 3u) + 4);
                    m_push.mipInfo = mxl | (uint32_t((k.tex1 >> 6) & 7u) << 3) | (uint32_t(k.tex1 & 1u) << 6) |
                                     (uint32_t((k.tex1 >> 5) & 1u) << 7);
                    m_push.lodBias = m_lodBias;
                }
                if (source)
                {
                    flags |= FLAG_SOURCE_RT;
                    m_push.sourceScale = m_scaleX;
                    m_push.sourceScaleY = m_scaleY;
                    m_push.sourceOffset[1] = float(sourceRow);
                }
                m_pushBaseFlags = flags;
            }

            void pushFlags(uint32_t extra, float aref)
            {
                flushDraw();
                m_push.flags = m_pushBaseFlags | m_pushTargetFlags | extra;
                m_push.alphaRef = aref;
                m_cmd->push_constants(&m_push, 0, sizeof(m_push));
            }

            // ---- tools ---------------------------------------------------

            void snapshot(uint32_t page, uint32_t fbw)
            {
                endPass();
                uint32_t row = 0;
                Surface *s = findSurface(page, fbw, row, 448u);
                if (!s || s->depth)
                    return;
                if (!s->initialized)
                    initializeSurface(*s);
                const bool wasSampled = s->sampled;
                m_cmd->image_barrier(*s->image,
                                     wasSampled ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                     VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_READ_BIT);
                // From the buffer's first line in the surface down.
                const uint32_t firstRow = std::min(s->height - 1u, uint32_t(std::lround(row * m_scaleY)));
                m_snapshotWidth = s->width;
                m_snapshotHeight = s->height - firstRow;
                Vulkan::BufferCreateInfo info = {};
                info.domain = Vulkan::BufferDomain::CachedHost;
                info.size = VkDeviceSize(m_snapshotWidth) * m_snapshotHeight * 8u;
                info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                m_snapshotBuffer = m_device->create_buffer(info);
                m_cmd->copy_image_to_buffer(*m_snapshotBuffer, *s->image, 0, {0, int32_t(firstRow), 0},
                                            {m_snapshotWidth, m_snapshotHeight, 1}, 0, 0,
                                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
                m_cmd->image_barrier(*s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     wasSampled ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                     VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
                m_cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                               VK_ACCESS_2_HOST_READ_BIT);
                m_snapshotPending = true;
                m_snapshotFence.reset();
            }

            struct Stats
            {
                uint64_t draws = 0;
                uint64_t drawsJoined = 0;     // part of the draw call before (emit)
                uint64_t passes = 0;
                uint64_t passesForTarget = 0; // ended another open pass: another colour buffer
                uint64_t passesForDepth = 0;  // the same colour buffer, now with a depth buffer
                uint64_t decoded = 0;
                uint64_t colourIntoDepth = 0;
                uint64_t depthMismatch = 0;
                uint64_t blendApproximated = 0;
                uint64_t feedback = 0;       // draws sampling their own surface, skipped
                uint64_t feedbackCopied = 0; // the same, drawn from a copy (findings/59)
                uint64_t presented = 0;
                uint64_t revalidated = 0;      // textures whose pages changed and changed back
                uint64_t foundAgain = 0;       // textures with contents they had some frames before
                uint64_t uploadsUnchanged = 0; // data that GS memory held already
                uint64_t imagesCreated = 0;
                uint64_t surfacesEvicted = 0;    // freed for the memory budget
                uint64_t allocationFailures = 0; // surfaces the GPU had no memory for
            };
            uint64_t m_surfaceBudget = 768ull << 20; // bytes (set in init)
            bool m_logSurfaces = false;              // BEN10_NATIVE_SURFACE_LOG
            uint32_t m_surfacesLogged = 0;

            float m_tracePixelX = -1.0f, m_tracePixelY = -1.0f; // tools: BEN10_NATIVE_PIXEL

            GapCloser m_gapCloser;      // findings/65 s.7
            float m_scaleX = 1.0f;      // surface pixels per PS2 pixel, across
            float m_scaleY = 1.0f;      // and down
            float m_outputScaleX = 1.0f; // presented pixels per PS2 pixel, across
            float m_outputScaleY = 1.0f; // and down (the same unless a picture size was asked for)
            uint32_t m_superSampling = 1;
            float m_lodBias = 0.0f;
            bool m_scaleSwitched = false; // tools: BEN10_NATIVE_SCALE_FROM=<V> done
            std::filesystem::file_time_type m_scaleFileStamp{}; // tools: BEN10_NATIVE_SCALE_FROM=<file>'s last change
            std::unique_ptr<Vulkan::Context> m_context;
            std::unique_ptr<Vulkan::Device> m_device;
            PipelineKeeper m_pipelines;   // findings/75
            uint32_t m_newPipeline = 0;   // the next emit()'s key + 1 when it is its first draw
            Vulkan::Program *m_program = nullptr;
            Vulkan::Program *m_programTextured = nullptr;
            Vulkan::Program *m_presentProgram = nullptr;
            RendererOptions m_options;
            std::string m_description;
            Vulkan::CommandBufferHandle m_cmd;
            uint64_t m_frameNumber = 0;

            uint64_t m_contextNumber = 0; // Granite frame contexts begun (openVertexBuffer)

            // Smooth Motion (findings/82).
            static constexpr size_t kMostFrameVertices = 1u << 20;
            struct Retired
            {
                std::shared_ptr<Surface> surface;
                uint64_t frame = 0;
            };
            struct SmoothStats
            {
                uint64_t pictures = 0;
                uint64_t frames = 0;
                uint64_t skipped = 0; // game frames no picture showed
                uint64_t cuts = 0;
                uint64_t triangles = 0;
                uint64_t matched = 0;
                uint64_t followed = 0;
                uint64_t still = 0;
                uint64_t named = 0;    // findings/85
                uint64_t byName = 0;
                uint64_t newNames = 0;
                uint64_t refused = 0;
                double took = 0.0;     // the comparisons, seconds
                double longest = 0.0;  // since the last line
            };
            bool m_smoothWanted = false;
            bool m_smooth = false;
            MotionWorker m_motion;
            SmoothClock m_clock;
            std::deque<std::unique_ptr<GameFrame>> m_frames; // finished, oldest first
            std::vector<std::unique_ptr<GameFrame>> m_spareFrames;
            std::vector<std::unique_ptr<GameFrame>> m_ended; // in this VBlank's work (finishFrames)
            std::unique_ptr<GameFrame> m_building;
            std::vector<std::shared_ptr<Surface>> m_twins;
            std::vector<Surface *> m_twinTargets; // drawFrame's, by GameFrame::Target
            std::vector<Retired> m_retired;
            uint64_t m_vblankRegs[15] = {};
            double m_vblankTime = 0.0;
            uint64_t m_vblankNumber = 0;
            uint64_t m_lastGameFrame = 0;       // the VBlank it ended in
            uint32_t m_displayPages[2] = {~0u, ~0u};
            bool m_copying = false;             // the last draw went to the display
            bool m_whole = false;               // the frame being kept is so from its first draw
            bool m_showTwins = false;           // the next presentation shows the twins
            Vertex *m_keepShown = nullptr;      // record()
            uint64_t m_stateNumber = 0;         // of the building frame's last key
            uint64_t m_frameSerial = 0;
            uint64_t m_shownFrame = 0;
            float m_shownShare = 0.0f;
            SmoothStats m_smoothStats;
            SmoothStats m_smoothReported; // at the last smoothLine()
            GpuShare m_share;                             // findings/83
            std::deque<Vulkan::Fence> m_picturesQueued;   // drawn, not finished by the GPU
            Vulkan::Fence m_vblankFence;                  // of the last VBlank's draws

            GpuTimes m_times;
            EdgeSmoother m_edges;

            std::vector<std::shared_ptr<Surface>> m_surfaces;
            std::vector<Vulkan::ImageHandle> m_imagePool; // images of ended surfaces
            Vulkan::ImageHandle m_feedbackImage;          // scratch copy for feedback draws
            bool m_feedbackSampled = false;               // m_feedbackImage in READ_ONLY_OPTIMAL
            // openVertexBuffer: one per frame context, and the current one's.
            static constexpr uint32_t kFrameContexts = 3;
            Vulkan::BufferHandle m_vertexBuffers[kFrameContexts];
            const Vulkan::Buffer *m_vertexBuffer = nullptr;
            Vertex *m_vertexMemory = nullptr;
            uint32_t m_vertexRoom = 0;
            uint32_t m_vertexCount = 0;
            bool m_vertexElsewhere = false; // the last ones did not fit: in a block of Granite's
            uint32_t m_waitingFirst = 0; // the draw call not made yet (emit)
            uint32_t m_waitingCount = 0;
            DrawState m_state;                  // of the draw before, in the open pass
            Vulkan::ImageHandle m_stateTexture; // kept: another image could get its address
            bool m_passOpen = false;
            Surface *m_passColor = nullptr;
            Surface *m_passDepth = nullptr;
            uint32_t m_passWidth = 0;
            uint32_t m_passHeight = 0;

            std::vector<uint8_t> m_vram;
            std::unique_ptr<GSCpuBackend> m_memory;
            GSTransferCommand m_transfer{}; // the host-to-local transfer in progress
            PageWrites m_pageWrites;        // what the uploads changed
            uint32_t m_clut[512] = {};
            bool m_clutIsSixteen = false;
            uint32_t m_clutCbp[2] = {0u, 0u}; // as PS2Recomp's CPU GS
            uint64_t m_clutHash = 0;
            std::unordered_map<uint64_t, DecodedTexture> m_textures;
            std::unordered_map<uint64_t, ReplacedTexture> m_replacedTextures;
            uint64_t m_replacedBytes = 0;
            std::vector<uint32_t> m_texels[7]; // texture(): a level each

            PushConstants m_push = {};
            uint32_t m_pushBaseFlags = 0;
            uint32_t m_pushTargetFlags = 0;

            Vulkan::ImageHandle m_output;
            Readback m_readbacks[2];
            struct SharedSlot
            {
                Vulkan::ImageHandle image;
                Vulkan::Semaphore ready; // kept until the slot is drawn again
            };
            SharedSlot m_shared[kSharedSlots];
            uint32_t m_readbackIndex = 0;
            Vulkan::BufferHandle m_snapshotBuffer;
            Vulkan::Fence m_snapshotFence;
            bool m_snapshotPending = false;
            uint32_t m_snapshotWidth = 0;
            uint32_t m_snapshotHeight = 0;

            Stats m_stats;
        };
    }

    void requestScale(float scale, float scaleY, uint32_t superSampling, float mipBias, bool smoothEdges)
    {
        ScaleRequest &request = scaleRequest();
        std::lock_guard<std::mutex> lock(request.lock);
        request.pending = true;
        request.scale = scale;
        request.scaleY = scaleY;
        request.superSampling = superSampling;
        request.mipBias = mipBias;
        request.smoothEdges = smoothEdges;
    }

    void requestPictureOptions(bool mergeCircuits, bool sixteenBitBuffers)
    {
        g_pictureOptions.store(4u | (mergeCircuits ? 1u : 0u) | (sixteenBitBuffers ? 2u : 0u), std::memory_order_release);
    }

    std::unique_ptr<Renderer> Renderer::create(const RendererOptions &options, std::string &error)
    {
        auto renderer = std::make_unique<GraniteRenderer>();
        if (!renderer->init(options, error))
            return nullptr;
        return renderer;
    }
}
