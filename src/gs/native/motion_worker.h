// motion_worker.h: compares a game frame with the one before it, on a thread of its own (Smooth Motion, findings/82).
//
// WHAT IT IS FOR
//   Finding where each vertex came from (frame_motion.h) takes some
//   milliseconds in a heavy frame. The renderer's thread draws meanwhile;
//   it takes a frame once `ready` is set. When the worker falls behind,
//   frames go without motion until it has caught up, so the picture stays
//   within a few frames of the game.
//
// WHO OWNS WHAT
//   The renderer keeps every MotionFrame it has pushed, and the one before
//   it, until the frame's `ready` is set; the worker only holds pointers.
//   Before `ready` the worker alone touches `from` and `stats`; after it
//   nobody writes them.
//
// TOOL (BEN10_SMOOTH_SAVE=<folder>)
//   Every two seconds the pair of frames that was matched worst goes to a
//   file in that folder (at most kMostFiles): the triangles' places,
//   texture coordinates and names, no pictures. It is still what the game drew, so it
//   never goes into the repository (AGENTS.md s.2).

#pragma once

#include "gs/native/frame_motion.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ben10::native
{
    // This thread's name for profilers and debuggers (native_recorder.cpp). Not
    // through ThreadNaming.h here: it declares a few Windows functions itself,
    // and native_renderer.cpp also gets <windows.h> from Granite when built
    // with Microsoft's headers (the two do not go together).
    void nameThisThread(const char *name);

    inline double motionSeconds()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // The triangles of one game frame.
    struct MotionFrame
    {
        std::vector<Vertex> vertices; // as the game drew them
        std::vector<Vertex> shown;    // as they are drawn (Close Gaps moves some a little)
        std::vector<MotionRun> runs;
        std::vector<TriangleName> names; // of the triangles, or not one for each: none
        std::vector<Vertex> from;     // `shown` one frame ago
        MotionStats stats;
        double readyAt = 0.0;         // motionSeconds()
        double took = 0.0;            // seconds of the worker
        std::atomic<bool> ready{false};

        void clear()
        {
            vertices.clear();
            shown.clear();
            runs.clear();
            names.clear();
            from.clear();
            stats = MotionStats{};
            readyAt = took = 0.0;
            ready.store(false, std::memory_order_relaxed);
        }
    };

    class MotionWorker
    {
    public:
        ~MotionWorker() { stop(); }

        // `before` null: nothing to come from (a cut).
        void push(const MotionFrame *before, MotionFrame *now, float farthest)
        {
            {
                std::lock_guard<std::mutex> lock(m_lock);
                if (!m_thread.joinable())
                    m_thread = std::thread([this] {
                        nameThisThread("Motion");
                        loop();
                    });
                // Two may come at once (finishFrames()); more waiting: behind.
                m_queue.push_back({m_queue.size() >= 2u ? nullptr : before, now, farthest});
            }
            m_work.notify_one();
        }

        // Everything pushed is ready.
        void finish()
        {
            std::unique_lock<std::mutex> lock(m_lock);
            m_done.wait(lock, [this] { return m_queue.empty() && !m_busy; });
        }

        void stop()
        {
            {
                std::lock_guard<std::mutex> lock(m_lock);
                m_quit = true;
                m_queue.clear(); // finish() must not wait for them
            }
            m_work.notify_one();
            if (m_thread.joinable())
                m_thread.join();
        }

        // Called on the worker's thread after each frame (wakes the renderer).
        void setListener(void (*listener)(void *), void *user)
        {
            std::lock_guard<std::mutex> lock(m_lock);
            m_listener = listener;
            m_listenerUser = user;
        }

    private:
        struct Job
        {
            const MotionFrame *before;
            MotionFrame *now;
            float farthest;
        };

        void loop()
        {
            if (const char *folder = std::getenv("BEN10_SMOOTH_SAVE"); folder && *folder && std::string(folder) != "0")
                m_folder = folder;
            for (;;)
            {
                Job job;
                void (*listener)(void *) = nullptr;
                void *user = nullptr;
                {
                    std::unique_lock<std::mutex> lock(m_lock);
                    m_work.wait(lock, [this] { return m_quit || !m_queue.empty(); });
                    if (m_quit)
                        return;
                    job = m_queue.front();
                    m_queue.pop_front();
                    m_busy = true;
                    listener = m_listener;
                    user = m_listenerUser;
                }
                MotionFrame &now = *job.now;
                const double started = motionSeconds();
                if (job.before)
                    now.stats = m_matcher.find(job.before->vertices, job.before->runs, now.vertices, now.runs, job.farthest,
                                               now.from, &job.before->names, &now.names);
                else
                {
                    now.from = now.vertices;
                    now.stats = MotionStats{};
                    now.stats.cut = true;
                }
                // The little moves of Close Gaps, at both ends of the way.
                for (size_t i = 0; i < now.from.size(); ++i)
                {
                    now.from[i].x += now.shown[i].x - now.vertices[i].x;
                    now.from[i].y += now.shown[i].y - now.vertices[i].y;
                }
                if (!m_folder.empty() && job.before && !now.stats.cut)
                    keepWorst(*job.before, now);
                now.readyAt = motionSeconds();
                now.took = now.readyAt - started;
                now.ready.store(true, std::memory_order_release); // the renderer's from here
                if (listener)
                    listener(user);
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    m_busy = false;
                }
                m_done.notify_all();
            }
        }

        // ---- the tool ---------------------------------------------------

        static constexpr uint32_t kMostFiles = 40u;
        static constexpr double kSaveEvery = 2.0;

        void keepWorst(const MotionFrame &before, const MotionFrame &now)
        {
            const double time = motionSeconds();
            if (m_windowStart == 0.0)
                m_windowStart = time;
            const double bad = now.stats.triangles
                                   ? double(now.stats.still * 2u + now.stats.followed) / now.stats.triangles
                                   : 0.0;
            if (bad > m_worst)
            {
                m_worst = bad;
                for (std::vector<uint8_t> &part : m_saved)
                    part.clear();
                put(m_saved[0], before.runs);
                put(m_saved[0], before.vertices);
                put(m_saved[0], before.names);
                put(m_saved[1], now.runs);
                put(m_saved[1], now.vertices);
                put(m_saved[1], now.names);
            }
            if (time - m_windowStart < kSaveEvery)
                return;
            m_windowStart = time;
            if (m_worst > 0.0 && m_files < kMostFiles)
            {
                std::error_code error;
                std::filesystem::create_directories(m_folder, error);
                char name[64];
                std::snprintf(name, sizeof(name), "motion-%02u.bin", m_files);
                const std::string path = (std::filesystem::path(m_folder) / name).string();
                if (std::FILE *file = std::fopen(path.c_str(), "wb"))
                {
                    std::fwrite("B10MOT2\n", 1, 8, file);
                    for (const std::vector<uint8_t> &part : m_saved)
                        std::fwrite(part.data(), 1, part.size(), file);
                    std::fclose(file);
                    ++m_files;
                }
            }
            m_worst = 0.0;
        }

        template <typename T>
        static void put(std::vector<uint8_t> &out, const std::vector<T> &items)
        {
            const uint64_t count = items.size();
            const size_t at = out.size();
            out.resize(at + sizeof(count) + items.size() * sizeof(T));
            std::memcpy(out.data() + at, &count, sizeof(count));
            if (!items.empty())
                std::memcpy(out.data() + at + sizeof(count), items.data(), items.size() * sizeof(T));
        }

        std::thread m_thread;
        std::mutex m_lock;
        std::condition_variable m_work;
        std::condition_variable m_done;
        std::deque<Job> m_queue;
        bool m_busy = false;
        bool m_quit = false;
        void (*m_listener)(void *) = nullptr;
        void *m_listenerUser = nullptr;

        MotionMatcher m_matcher; // the worker's thread only, from here
        std::string m_folder;
        double m_windowStart = 0.0;
        double m_worst = 0.0;
        std::vector<uint8_t> m_saved[2];
        uint32_t m_files = 0;
    };
}
