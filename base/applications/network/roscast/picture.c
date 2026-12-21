/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cast.h"

/* BT.601 limited range. Average chroma across each four-pixel cell. */
void CastConvert(uint8_t *yuv, const uint8_t *bgra, unsigned width, unsigned height)
{
    uint8_t *u = yuv + width * height, *v = u + width * height / 4;
    unsigned x, y, i;
    for (y = 0; y < height; y += 2)
    {
        for (x = 0; x < width; x += 2)
        {
            int cb = 0, cr = 0;
            for (i = 0; i < 4; ++i)
            {
                unsigned pos = (y + i / 2) * width + x + i % 2;
                const uint8_t *p = bgra + 4 * pos;
                yuv[pos] = (66 * p[2] + 129 * p[1] + 25 * p[0] + 128) / 256 + 16;
                cb += -38 * p[2] - 74 * p[1] + 112 * p[0];
                cr += 112 * p[2] - 94 * p[1] - 18 * p[0];
            }
            *u++ = (cb + 128 * 1024 + 512) / 1024;
            *v++ = (cr + 128 * 1024 + 512) / 1024;
        }
    }
}
