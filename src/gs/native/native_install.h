// native_install.h: the native renderer in the game, BEN10_GS_GPU=native (decision D19).
//
// pgs_mirror.cpp's set-up calls setUp() when BEN10_GS_GPU is "native". The
// native recorder becomes the GS frontend's backend, a thread of its own
// runs the native renderer, the game's VBlank handler hands it each
// VBlank's recorded work, and the window shows its picture through the
// runtime's host frame source (patch 0090). See native_install.cpp.

#pragma once

class PS2Runtime;

namespace ben10::native
{
    // True when the native renderer draws (the CPU GS must then not start
    // its band threads); false, with the reason logged, when no Vulkan
    // device works or the game's VBlank handler is missing.
    bool setUp(PS2Runtime &runtime);
}
