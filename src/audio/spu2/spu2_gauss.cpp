// spu2_gauss.cpp: the SPU2's 4-point "gaussian" interpolation weights.
//
// The chip interpolates between source samples with a fixed 512-entry table
// (psx-spx, "SPU Pitch / Gaussian interpolation"). The table is not stored
// here: it is rebuilt at first use from the closed-form fit published by
// Near (byuu), with credit to nocash and Ryphecha, the same construction
// PCSX2 documents in pcsx2/SPU2/interpolate_table.h (CREDITS.md). The fit
// reproduces the hardware table; each phase's four weights are then nudged
// so they add up to 0x7F80, like the hardware's.
//
// Layout: gaussTable()[phase][tap], phase = (position >> 4) & 0xFF, tap 0 =
// the oldest of the four samples in the voice's window (spu2_model.h).

#include "spu2_model.h"

#include <cmath>

namespace ben10::audio::spu2
{
    namespace
    {
        std::array<std::array<int16_t, 4>, 256> build()
        {
            const double pi = 3.14159265358979323846;
            double table[512] = {};
            for (int n = 0; n < 512; ++n)
            {
                const double k = 0.5 + n;
                const double s = std::sin(pi * k * 2.048 / 1024.0);
                const double t = (std::cos(pi * k * 2.000 / 1023.0) - 1.0) * 0.50;
                const double u = (std::cos(pi * k * 4.000 / 1023.0) - 1.0) * 0.08;
                table[511 - n] = s * (t + u + 1.0) / k;
            }
            double sum = 0.0;
            for (double v : table)
                sum += v;
            const double scale = 0x7F80 * 128 / sum;
            for (double &v : table)
                v *= scale;

            std::array<std::array<int16_t, 4>, 256> result{};
            for (int phase = 0; phase < 256; ++phase)
            {
                const double a = table[phase + 0];
                const double b = table[phase + 256];
                const double c = table[511 - phase];
                const double d = table[255 - phase];
                const double diff = (a + b + c + d - 0x7F80) / 4.0;
                auto &row = result[255 - phase];
                row[0] = static_cast<int16_t>(std::lround(a - diff));
                row[1] = static_cast<int16_t>(std::lround(b - diff));
                row[2] = static_cast<int16_t>(std::lround(c - diff));
                row[3] = static_cast<int16_t>(std::lround(d - diff));
            }
            return result;
        }
    }

    const std::array<std::array<int16_t, 4>, 256> &gaussTable()
    {
        static const std::array<std::array<int16_t, 4>, 256> table = build();
        return table;
    }
}
