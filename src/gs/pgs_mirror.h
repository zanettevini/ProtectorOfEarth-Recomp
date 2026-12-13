#pragma once

#include <memory>

class PS2Runtime;
class GSRasterBackend;

namespace ben10::pgs_mirror
{
    // Reads BEN10_GS_GPU and sets the picture up for that mode, once (later
    // calls return the first result). gpu (the default), native and cpu
    // start the renderer switch (findings/49), which owns the CPU GS's
    // backend too: true. The comparison modes (mirror, show, record): true
    // when paraLLEl-GS draws alone, so that the CPU GS must not start its
    // band threads.
    bool setUp(PS2Runtime &runtime);

    // The CPU GS's backend for the renderer switch (gs_async_install.cpp:
    // its row bands, BEN10_GS_THREADS...). Set before main().
    using CpuBackendFactory = std::unique_ptr<GSRasterBackend> (*)();
    void setCpuBackendFactory(CpuBackendFactory factory);
}
