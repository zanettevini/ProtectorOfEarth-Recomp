#pragma once

// libsd_api.h: Sony's libsd as a C++ API for the port's own IOP code.
//
// The interpreted IOP modules reach the port's native libsd through the
// import hook (src/iop/libsd_native.cpp, patch 0076). Native IOP modules
// (the sound driver ALASD, src/iop/alasd_native.cpp, D18 step 3) call the
// same functions directly through this header. Each call first brings the
// SPU2 up to the context's IOP cycle (spu2AdvanceTo) and is traced like an
// import call (BEN10_TRACE_LIBSD), so traces of the interpreted and the
// native driver can be compared line by line.
//
// Entries and values are libsd's (entry = core | voice << 1 | register << 8;
// see libsd_native.cpp's header comment). Batches and effect attributes are
// passed in host memory; VoiceTrans and BlockTrans still take IOP addresses,
// as the data lives in IOP RAM.

#include "ps2x/iop/iop_native_imports.h"

#include <cstdint>
#include <functional>

namespace ben10::libsd
{
    using Context = ps2x::iop::NativeImportCall;

    // One sceSdProcBatch entry: {u16 func, u16 entry, u32 value} (8 bytes).
    struct BatchEntry
    {
        uint16_t func = 0;
        uint16_t entry = 0;
        uint32_t value = 0;
    };

    // sceSdEffectAttr: {int core; int mode; short depth_L, depth_R; int delay;
    // int feedback} (20 bytes in libsd).
    struct EffectAttr
    {
        uint32_t core = 0;
        uint32_t mode = 0;
        int16_t depthL = 0;
        int16_t depthR = 0;
        uint32_t delay = 0;
        uint32_t feedback = 0;
    };

    // True when the native libsd is on (BEN10_NATIVE_LIBSD is not 0).
    [[nodiscard]] bool enabled();

    int32_t init(Context &ctx, uint32_t flag);
    void setParam(Context &ctx, uint16_t entry, uint16_t value);
    [[nodiscard]] uint16_t getParam(Context &ctx, uint16_t entry);
    void setSwitch(Context &ctx, uint16_t entry, uint32_t value);
    [[nodiscard]] uint32_t getSwitch(Context &ctx, uint16_t entry);
    void setAddr(Context &ctx, uint16_t entry, uint32_t value);
    [[nodiscard]] uint32_t getAddr(Context &ctx, uint16_t entry);
    void setCoreAttr(Context &ctx, uint16_t entry, uint32_t value);
    // sceSdProcBatchEx(batch, NULL, count, voices); returns the entries done.
    int32_t procBatchEx(Context &ctx, const BatchEntry *entries, uint32_t count, uint32_t voices);
    int32_t voiceTrans(Context &ctx, uint32_t channel, uint32_t mode, uint32_t iopAddress, uint32_t spuAddress,
                       uint32_t size);
    int32_t voiceTransStatus(Context &ctx, uint32_t channel, uint32_t flag);
    int32_t blockTrans(Context &ctx, uint32_t channel, uint32_t mode, uint32_t iopAddress, uint32_t size);
    [[nodiscard]] uint32_t blockTransStatus(Context &ctx, uint32_t channel, uint32_t flag);
    int32_t setEffectAttr(Context &ctx, int core, const EffectAttr &attr);
    int32_t clearEffectWorkArea(Context &ctx, int core, uint32_t channel, uint32_t mode);
    uint32_t setTransIntrHandler(Context &ctx, uint32_t channel, uint32_t function, uint32_t argument);
    // The same for a native module: `handler(context, core)` runs where the
    // guest handler would (each half of a block transfer, the end of a
    // voice transfer); nullptr clears it. Clears the guest handler.
    using NativeTransIntrHandler = std::function<void(Context &context, int core)>;
    void setNativeTransIntrHandler(Context &ctx, uint32_t channel, NativeTransIntrHandler handler);
}
