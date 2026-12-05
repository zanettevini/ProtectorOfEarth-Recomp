// pgs_mirror.h: the one entry point of pgs_mirror.cpp other port files call (decision D4 step 4, findings/31 s.6).
//
// gs_async_install.cpp must know, before it starts the CPU GS's band
// threads, whether paraLLEl-GS will draw alone (the default when a Vulkan
// device works). Both files install themselves as game overrides, whose
// order is not fixed, so the set-up runs once, from whichever asks first.

#pragma once

class PS2Runtime;

namespace ben10::pgs_mirror
{
    // Reads BEN10_GS_GPU and sets paraLLEl-GS up for that mode, once
    // (later calls return the first result). True when paraLLEl-GS draws
    // alone, so that the CPU GS must not start its band threads.
    bool setUp(PS2Runtime &runtime);
}
