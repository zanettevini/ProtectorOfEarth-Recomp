// native_install.h: the native renderer in the game (decision D19).
//
// pgs_mirror.cpp's renderer switch (BEN10_GS_GPU, the PC Settings menu's
// Renderer, findings/49) drives it: create() starts the renderer's thread
// and the recorder once; while it is the active renderer, the recorder is
// the GS frontend's backend, the switch's VBlank hook calls onVBlank() and
// its frame source takePicture(). See native_install.cpp.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

class PS2Runtime;
class GSRasterBackend;

namespace ben10::native
{
    // The PC Settings appliers of the native renderer's options, at start
    // (whichever renderer draws then).
    void registerAppliers();

    // Starts the renderer (once; later calls return true at once). False,
    // with the reason logged, when no Vulkan device works. Game thread.
    bool create(PS2Runtime &runtime);

    // The recorder (a GSRasterBackend); valid after create().
    GSRasterBackend &backend();

    // The native renderer becomes the one that draws (active), with GS
    // memory as `vram` (4 MB, as the previous renderer left it), or stops
    // drawing. Game thread, at a VBlank, the recorder already set (or no
    // longer set) as the GS frontend's backend.
    void setActive(bool active, const uint8_t *vram, size_t vramBytes);

    // The VBlank's recorded work to the renderer (game thread).
    void onVBlank();

    // The newest picture (window thread); false when none is newer.
    bool takePicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height);

    // From the options: the picture is larger than the PS2's (scaled to the
    // window bilinearly) and the window's starting scale.
    bool wantsLinearFilter();
    float windowScale();
}
