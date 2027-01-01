// native_frame.h: one frame of GS work, recorded for the native renderer (decision D19).
//
// WHAT IT IS FOR
//   The native renderer draws the game's primitives as Vulkan triangles
//   (D19, findings/33). PS2Recomp's GS frontend hands every primitive, with
//   its draw state, to a GSRasterBackend on the game's threads; the native
//   backend (native_backend.h) only records them here, in order, together
//   with the GS memory uploads and CLUT loads between them. The renderer
//   (native_renderer.h) replays a whole frame on its own thread, which
//   owns the Vulkan device.
//
// WHAT IS KEPT
//   - Vertices already in PS2 screen pixels (XYOFFSET subtracted, still
//     with the GS's 1/16-pixel precision), depth as Z * 2^-32 (one unit for
//     every depth format, exact in a float for Z24 and Z16), colour as the
//     GS's 8-bit RGBA, S/T/Q and U/V as the frontend gives them. Flat
//     shading already resolved (every vertex has the provoking colour) and
//     sprites already turned into two triangles, so the renderer only
//     draws triangle lists.
//   - Per draw, the GS registers that decide how it is drawn (DrawKey).
//   - Uploads (host-to-local transfers) as their command and raw bytes, so
//     the renderer keeps its own copy of GS memory in step with the draws.

#pragma once

#include "runtime/gs/gs_types.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ben10::native
{
    // A vertex as the vertex shader reads it (shaders/prim.vert).
    struct Vertex
    {
        float x = 0.0f;     // PS2 pixels, XYOFFSET subtracted
        float y = 0.0f;
        float depth = 0.0f; // Z * 2^-32
        uint32_t rgba = 0;  // R in the low byte (GS RGBAQ order)
        float s = 0.0f;     // STQ (perspective-correct texturing)
        float t = 0.0f;
        float q = 1.0f;
        float u = 0.0f;     // UV (texels, FST)
        float v = 0.0f;
    };
    static_assert(sizeof(Vertex) == 36, "the vertex layout in native_renderer.cpp assumes 36 bytes");

    // Which triangle of the game's models this is, the same in every frame
    // (Smooth Motion, findings/85): the mesh by its address in the game's
    // memory, which packet VU1 made of it, and its last vertex in that packet.
    struct TriangleName
    {
        uint32_t source = 0; // 0: none (drawn from what the game writes anew each frame)
        uint8_t kick = 0;
        uint8_t packet = 0;  // another one than that of the packet before
        uint16_t number = 0;
    };

    // The draw state of one draw: everything the renderer needs to pick
    // the buffers, the pipeline and the texture. Compared bytewise to merge
    // consecutive draws, so every field is set (no padding left
    // uninitialised: the constructor zeroes it).
    struct DrawKey
    {
        DrawKey() { std::memset(this, 0, sizeof(*this)); }
        bool operator==(const DrawKey &o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
        bool operator!=(const DrawKey &o) const { return !(*this == o); }
        // The same but for the CLUT load's number, which decides nothing by
        // itself (the renderer looks at what the load brought).
        bool drawsAs(const DrawKey &o) const;

        // FRAME
        uint32_t fbp;   // pages (2048 words)
        uint32_t fbw;   // 64-pixel units
        uint32_t fbmsk; // bits not written
        uint32_t fpsm;
        // ZBUF
        uint32_t zbp;
        uint32_t zpsm;
        uint32_t zmsk;  // 1: depth not written
        // TEST, ALPHA, FBA, PABE, COLCLAMP, DTHE (raw register values)
        uint64_t test;
        uint64_t alpha;
        uint32_t fba;
        uint32_t pabe;
        uint32_t colclamp;
        uint32_t dthe;
        uint64_t dimx;
        // PRIM
        uint32_t abe;
        uint32_t tme;
        uint32_t fst;
        uint32_t fge;
        // Texturing (zero unless tme)
        GSTex0Reg tex0;
        uint64_t tex1;
        uint64_t clamp;
        uint64_t miptbp1;
        uint64_t miptbp2;
        uint32_t ta0;
        uint32_t ta1;
        uint32_t aem;
        uint32_t clutSerial; // which CLUT load this draw's texture uses
        // SCISSOR (inclusive, PS2 pixels)
        uint32_t scissorX0;
        uint32_t scissorX1;
        uint32_t scissorY0;
        uint32_t scissorY1;
        uint32_t fogRgb;
        // 1: the primitives are sprites (drawn edge-aligned above 1x,
        // prim.vert, findings/43)
        uint32_t sprite;
    };

    inline bool DrawKey::drawsAs(const DrawKey &o) const
    {
        constexpr size_t kSerial = offsetof(DrawKey, clutSerial), kAfter = kSerial + sizeof(clutSerial);
        const auto *a = reinterpret_cast<const char *>(this);
        const auto *b = reinterpret_cast<const char *>(&o);
        return std::memcmp(a, b, kSerial) == 0 && std::memcmp(a + kAfter, b + kAfter, sizeof(DrawKey) - kAfter) == 0;
    }

    struct Command
    {
        enum class Kind : uint8_t
        {
            Draw,          // vertices [first, first + count) of Frame::vertices, triangle list
            Transfer,      // a host-to-local transfer starts (transfer)
            TransferData,  // bytes [first, first + count) of Frame::data for the transfer in progress
            Clut,          // a CLUT load (tex0, texclut); bumps the CLUT serial
            TextureFlush,  // TEXFLUSH: textures read from GS memory may have changed
            Snapshot,      // tools only: copy a surface now (snapshotPage, snapshotFbw)
            LoadVram,      // GS memory becomes bytes [first, first + count) of Frame::data (the renderer switch)
        };
        Kind kind = Kind::Draw;
        uint32_t first = 0;
        uint32_t count = 0;
        uint32_t key = 0;          // Draw: index into Frame::keys
        GSTransferCommand transfer{};
        GSTex0Reg tex0{};
        GSTexClutReg texclut{};
        uint32_t snapshotPage = 0;
        uint32_t snapshotFbw = 0;
    };

    // One frame: everything between two VBlanks.
    struct Frame
    {
        std::vector<Command> commands;
        std::vector<Vertex> vertices;
        std::vector<DrawKey> keys;
        std::vector<uint8_t> data;
        std::vector<TriangleName> names; // one for every three vertices when `named`
        bool named = false;
        uint64_t vblank = 0;

        void clear()
        {
            commands.clear();
            vertices.clear();
            keys.clear();
            data.clear();
            names.clear();
        }
        bool empty() const { return commands.empty(); }
    };
}
