// vblank_slack.h: whether the VIF1 worker gets one frame of slack at the VBlank (findings/35 s.13).
//
// With BEN10_60FPS and decoupled VIF1 completion (patch 0098), the game
// waits for the VIF1 worker at each VBlank start. With the slack (patch
// 0101) it waits only for the kicks made before the previous VBlank, so a
// slow frame of VU1 work does not hold the VBlank; the picture is then
// shown one VBlank late, which only the native renderer does
// (src/gs/native/native_install.cpp). So the slack is on when all of these
// hold: BEN10_60FPS on, async VIF1 on (BEN10_ASYNC_VU1 not 0), decoupled
// completion on (BEN10_ASYNC_VU1_DECOUPLED not 0), BEN10_GS_GPU=native, and
// BEN10_VBLANK_SLACK not 0. Both src/vu/async_vu1_install.cpp and the
// native renderer ask this function, so they agree.
#pragma once

#include <cstdlib>
#include <cstring>

namespace ben10
{
    inline bool envOff(const char *name)
    {
        const char *value = std::getenv(name);
        return value != nullptr && value[0] == '0';
    }

    inline bool vblankSlackOn()
    {
        const char *sixty = std::getenv("BEN10_60FPS");
        if (sixty == nullptr || sixty[0] == '\0' || std::strcmp(sixty, "0") == 0)
            return false;
        // The native renderer is the default (unset or empty, findings/51).
        const char *gpu = std::getenv("BEN10_GS_GPU");
        if (gpu != nullptr && gpu[0] != '\0' && std::strcmp(gpu, "native") != 0)
            return false;
        return !envOff("BEN10_ASYNC_VU1") && !envOff("BEN10_ASYNC_VU1_DECOUPLED") && !envOff("BEN10_VBLANK_SLACK");
    }
}
