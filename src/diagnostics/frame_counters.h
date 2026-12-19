// frame_counters.h: counters shared by the game's hooks and the log's
// per-level summary (level_log.cpp).
//
//   vblanks       VBlanks the game's VBlank handler ran (hang_watch.cpp);
//                 60 a second when the port keeps up, fewer in slow motion.
//   frames        frames the game drew: VIF1 DMA ends of a kicked frame
//                 (hang_watch.cpp).
//   holdingThirty the 60 fps option has fallen back to 30 fps for now
//                 (frame_rate_60.cpp).
// Without the hang watch (BEN10_HANG_WATCH=0) vblanks and frames stay 0.

#pragma once

#include <atomic>
#include <cstdint>

namespace ben10::frame_counters
{
    inline std::atomic<uint64_t> vblanks{0};
    inline std::atomic<uint64_t> frames{0};
    inline std::atomic<bool> holdingThirty{false};
}
