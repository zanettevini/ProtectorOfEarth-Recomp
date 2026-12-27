// edge_smoother.h: light anti-aliasing of the finished picture, SMAA (findings/83).
//
// WHY
//   Super-sampling draws every triangle of the frame into 4 or 16 times the
//   pixels: at the screen's size that is more than a GPU can do 60 times a
//   second. This works on the picture alone, whatever the game drew.
//
// WHAT IT DOES
//   "SMAA: Enhanced Subpixel Morphological Antialiasing" (Jimenez, Echevarria,
//   Sousa, Gutierrez, 2012; MIT) in three passes over the picture:
//   1. edges: where the colour jumps from a pixel to the one beside or above;
//   2. weights: along each edge, the shape of its steps (looked up in the
//      "area" and "search" tables) says how much of the pixel the line that
//      made them would have covered;
//   3. blending: those pixels take that much of their neighbour.
//   Pixels with no edge cost a few reads and stay as they are.
//
//   The shader (SMAA.hlsl) and its two tables come from Granite's download
//   (assets/, at the commit CMakeLists.txt pins); smaa_textures.h is written
//   from them by CMakeLists.txt.
//
// THREADS: the renderer's.

#pragma once

#include "context.hpp"
#include "device.hpp"

#include "smaa_blend_frag.h"
#include "smaa_blend_vert.h"
#include "smaa_edges_frag.h"
#include "smaa_edges_vert.h"
#include "smaa_textures.h"
#include "smaa_weights_frag.h"
#include "smaa_weights_vert.h"

#include <cstdint>
#include <initializer_list>

namespace ben10::native
{
    class EdgeSmoother
    {
    public:
        // Before its device goes.
        void reset() { *this = EdgeSmoother(); }

        // The image to draw the picture into, in ATTACHMENT_OPTIMAL (its old
        // contents are gone); null when there is no memory for it.
        Vulkan::Image *begin(Vulkan::Device &device, Vulkan::CommandBuffer &cmd, uint32_t width, uint32_t height)
        {
            if (m_failed || (!m_programs[0] && !load(device)))
                return nullptr;
            if (!m_picture || m_picture->get_width() != width || m_picture->get_height() != height)
            {
                m_picture = image(device, width, height, VK_FORMAT_R8G8B8A8_UNORM);
                m_edges = image(device, width, height, VK_FORMAT_R8G8_UNORM);
                m_weights = image(device, width, height, VK_FORMAT_R8G8B8A8_UNORM);
                if (!m_picture || !m_edges || !m_weights)
                {
                    m_picture.reset();
                    return nullptr;
                }
            }
            toDraw(cmd, *m_picture);
            return m_picture.get();
        }

        // The picture drawn into begin()'s image, smoothed, into `target`
        // (ATTACHMENT_OPTIMAL, the same size).
        void finish(Vulkan::CommandBuffer &cmd, Vulkan::Image &target)
        {
            const float width = float(target.get_width()), height = float(target.get_height());
            const float size[4] = {1.0f / width, 1.0f / height, width, height};
            toRead(cmd, *m_picture);
            toDraw(cmd, *m_edges);
            pass(cmd, 0u, *m_edges, size, {m_picture.get()});
            toRead(cmd, *m_edges);
            toDraw(cmd, *m_weights);
            pass(cmd, 1u, *m_weights, size, {m_edges.get(), m_area.get(), m_search.get()});
            toRead(cmd, *m_weights);
            pass(cmd, 2u, target, size, {m_picture.get(), m_weights.get()});
        }

    private:
        static Vulkan::ImageHandle image(Vulkan::Device &device, uint32_t width, uint32_t height, VkFormat format)
        {
            auto info = Vulkan::ImageCreateInfo::render_target(width, height, format);
            info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
            return device.create_image(info);
        }

        bool load(Vulkan::Device &device)
        {
            m_failed = true;
            const auto program = [&](const uint32_t *vert, size_t vertBytes, const uint32_t *frag, size_t fragBytes,
                                     uint32_t textures) {
                Vulkan::ResourceLayout v, f;
                v.push_constant_size = f.push_constant_size = 4u * sizeof(float);
                f.output_mask = 1u;
                f.sets[0].sampled_image_mask = f.sets[0].fp_mask = (1u << textures) - 1u;
                for (uint32_t i = 0; i < textures; ++i)
                    f.sets[0].meta[i].array_size = 1;
                return device.request_program(vert, vertBytes, frag, fragBytes, &v, &f);
            };
            m_programs[0] = program(kSmaaEdgesVert, sizeof(kSmaaEdgesVert), kSmaaEdgesFrag, sizeof(kSmaaEdgesFrag), 1u);
            m_programs[1] =
                program(kSmaaWeightsVert, sizeof(kSmaaWeightsVert), kSmaaWeightsFrag, sizeof(kSmaaWeightsFrag), 3u);
            m_programs[2] = program(kSmaaBlendVert, sizeof(kSmaaBlendVert), kSmaaBlendFrag, sizeof(kSmaaBlendFrag), 2u);
            const auto table = [&](uint32_t width, uint32_t height, VkFormat format, const uint8_t *data) {
                const Vulkan::ImageInitialData initial = {data, 0, 0};
                return device.create_image(Vulkan::ImageCreateInfo::immutable_2d_image(width, height, format), &initial);
            };
            m_area = table(kSmaaAreaWidth, kSmaaAreaHeight, VK_FORMAT_R8G8_UNORM, kSmaaArea);
            m_search = table(kSmaaSearchWidth, kSmaaSearchHeight, VK_FORMAT_R8_UNORM, kSmaaSearch);
            m_failed = !m_programs[0] || !m_programs[1] || !m_programs[2] || !m_area || !m_search;
            return !m_failed;
        }

        static void toDraw(Vulkan::CommandBuffer &cmd, const Vulkan::Image &image)
        {
            cmd.image_barrier(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                              VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        }

        static void toRead(Vulkan::CommandBuffer &cmd, const Vulkan::Image &image)
        {
            cmd.image_barrier(image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        }

        void pass(Vulkan::CommandBuffer &cmd, uint32_t number, Vulkan::Image &target, const float (&size)[4],
                  std::initializer_list<const Vulkan::Image *> textures)
        {
            Vulkan::RenderPassInfo rp;
            rp.num_color_attachments = 1;
            rp.color_attachments[0] = &target.get_view();
            rp.clear_attachments = number == 0u ? 1u : 0u; // that shader leaves out the pixels with no edge
            rp.store_attachments = 1u;
            cmd.begin_render_pass(rp);
            cmd.set_quad_state();
            cmd.set_program(m_programs[number]);
            uint32_t binding = 0;
            for (const Vulkan::Image *texture : textures)
                cmd.set_texture(0, binding++, texture->get_view(), Vulkan::StockSampler::LinearClamp);
            cmd.push_constants(size, 0, sizeof(size));
            cmd.set_primitive_topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
            cmd.draw(3);
            cmd.end_render_pass();
        }

        Vulkan::Program *m_programs[3] = {};
        Vulkan::ImageHandle m_area;
        Vulkan::ImageHandle m_search;
        Vulkan::ImageHandle m_picture;
        Vulkan::ImageHandle m_edges;
        Vulkan::ImageHandle m_weights;
        bool m_failed = false;
    };
}
