// async_vu1.h: what other parts of the port ask of the async VIF1/VU1 set-up (async_vu1_install.cpp).
#pragma once

class PS2Runtime;

namespace ben10::async_vu1
{
    // The 60 fps option changed while the game runs (the PC Settings menu,
    // findings/49): the VIF1 delivery limit, decoupled completion and the
    // VBlank slack are set again from BEN10_60FPS (and their own variables),
    // as at start. Game thread.
    void applyFrameRate(PS2Runtime &runtime);
}
