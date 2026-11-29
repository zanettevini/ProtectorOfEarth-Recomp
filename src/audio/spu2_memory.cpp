// spu2_memory.cpp: the port's native SPU2 sound RAM (see spu2_memory.h).
//
// The RAM lives in the game's SPU2 model (spu2_device.h), so what the native
// CDARB loads here is what the voices play.

#include "spu2_memory.h"

#include "spu2_device.h"

namespace ben10::audio
{
    bool spu2Write(uint32_t address, const uint8_t *data, size_t size)
    {
        return spu2Device()->writeRam(address, data, size);
    }

    bool spu2Read(uint32_t address, uint8_t *data, size_t size)
    {
        return spu2Device()->readRam(address, data, size);
    }
}
