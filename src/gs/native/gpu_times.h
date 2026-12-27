// gpu_times.h: how long the GPU takes for each kind of the renderer's work (findings/83).
//
// Two timestamps around the work, both taken when everything before them is
// done, so work still in the queue from before does not count. The results
// come some frames later. A command buffer with timestamps must be submitted,
// never discarded: Granite waits for every one it wrote when the frame context
// comes round again. THREADS: the renderer's.

#pragma once

#include "context.hpp"
#include "device.hpp"

#include <cstdint>
#include <deque>
#include <utility>

namespace ben10::native
{
    class GpuTimes
    {
    public:
        enum Kind : uint32_t
        {
            VBlank,  // the game's draws of one VBlank
            Picture, // a picture between frames (Smooth Motion)
            Show,    // the CRT output, with its anti-aliasing
            kKinds
        };

        void begin(Vulkan::CommandBuffer &cmd) { m_begun = cmd.write_timestamp(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT); }

        void end(Vulkan::CommandBuffer &cmd, Kind kind)
        {
            Vulkan::QueryPoolHandle end = cmd.write_timestamp(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            if (m_begun && end)
                m_waiting.push_back({std::move(m_begun), std::move(end), kind});
            m_begun.reset();
        }

        // Takes the results that have come.
        void collect(const Vulkan::Device &device)
        {
            while (!m_waiting.empty() && m_waiting.front().begin->is_signalled() && m_waiting.front().end->is_signalled())
            {
                const Waiting &w = m_waiting.front();
                const double ms =
                    device.convert_device_timestamp_delta(w.begin->get_timestamp_ticks(), w.end->get_timestamp_ticks()) * 1e3;
                add(w.kind, ms);
                m_waiting.pop_front();
            }
            // Without results (a driver without timestamps): not kept for ever.
            while (m_waiting.size() > 64u)
                m_waiting.pop_front();
        }

        void add(Kind kind, double ms)
        {
            Time &t = m_times[kind];
            t.sum += ms;
            ++t.count;
            // About the last half second of VBlanks.
            t.recent = ++t.seen <= 30u ? t.recent + (ms - t.recent) / double(t.seen) : t.recent + (ms - t.recent) / 30.0;
        }

        // The mean of the last ones, in ms; 0 before there are enough.
        double recent(Kind kind) const { return m_times[kind].seen >= 30u ? m_times[kind].recent : 0.0; }

        // The mean since the last call, in ms, for the log.
        double takeMean(Kind kind)
        {
            Time &t = m_times[kind];
            const double mean = t.count ? t.sum / double(t.count) : 0.0;
            t.sum = 0.0;
            t.count = 0;
            return mean;
        }

        // Another scale: what was measured says nothing about it.
        void forget()
        {
            m_waiting.clear();
            m_begun.reset();
            for (Time &t : m_times)
                t = Time();
        }

    private:
        struct Waiting
        {
            Vulkan::QueryPoolHandle begin;
            Vulkan::QueryPoolHandle end;
            Kind kind;
        };
        struct Time
        {
            double recent = 0.0;
            uint32_t seen = 0;
            double sum = 0.0;
            uint32_t count = 0;
        };
        Vulkan::QueryPoolHandle m_begun;
        std::deque<Waiting> m_waiting;
        Time m_times[kKinds];
    };
}
