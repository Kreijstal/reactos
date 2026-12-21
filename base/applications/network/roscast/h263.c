/* SPDX-License-Identifier: GPL-3.0-or-later
 * H.263 Profile 0 intra encoder for VDP. Every picture is independently
 * decodable. Allocate the remaining Level 10 budget to the strongest
 * low-frequency AC terms across the picture, using escape VLCs.
 */
#include "cast.h"
#include <string.h>

#define BLOCKS (VDP_WIDTH * VDP_HEIGHT / 64 * 3 / 2)
#define TERMS 9
#define QP 8

typedef struct
{
    uint8_t dc;
    int8_t ac[TERMS];
} BLOCK;

typedef struct
{
    uint8_t *data;
    unsigned bit;
} WRITER;

static void Put(WRITER *w, unsigned value, unsigned count)
{
    while (count--)
    {
        if ((value >> count) & 1)
            w->data[w->bit / 8] |= 0x80 >> (w->bit % 8);
        ++w->bit;
    }
}

static void Transform(BLOCK *block, const uint8_t *p, unsigned stride, unsigned *histogram)
{
    /* First four orthonormal DCT basis vectors scaled by 256. */
    static const int basis[4][8] = {
        {90,90,90,90,90,90,90,90}, {126,106,71,25,-25,-71,-106,-126},
        {118,49,-49,-118,-118,-49,49,118}, {106,-25,-126,-71,71,126,25,-106}
    };
    static const unsigned zigzag[TERMS] = {1,8,16,9,2,3,10,17,24};
    unsigned x, y, i, sum = 0;
    int row[8][4] = {{0}};
    for (y = 0; y < 8; ++y)
        for (x = 0; x < 8; ++x)
        {
            int sample = p[y * stride + x];
            sum += sample;
            for (i = 0; i < 4; ++i)
                row[y][i] += basis[i][x] * sample;
        }
    sum = (sum + 32) / 64;
    block->dc = sum == 128 ? 255 : (sum == 0 ? 1 : sum > 254 ? 254 : sum);
    for (i = 0; i < TERMS; ++i)
    {
        int value = 0;
        for (y = 0; y < 8; ++y)
            value += row[y][zigzag[i] % 8] * basis[zigzag[i] / 8][y];
        value /= 65536 * 2 * QP;
        block->ac[i] = (int8_t)value;
        histogram[value < 0 ? -value : value]++;
    }
}

size_t VdpEncode(uint8_t *picture, const uint8_t *yuv, uint8_t temporal)
{
    static const uint8_t cbpy[16] = {3,5,4,9,3,7,2,11,2,3,5,10,4,8,6,3};
    static const uint8_t bits[16] = {4,5,5,4,5,4,6,4,5,6,4,4,4,4,4,2};
    BLOCK blocks[BLOCKS];
    WRITER w = {picture, 0};
    unsigned histogram[128] = {0}, b = 0, x, y, i, j, threshold;
    /* At most 9 header bits and six DC bytes per macroblock. Each
     * remaining nonzero coefficient consumes exactly 22 bits. */
    unsigned remaining = (VDP_BYTES * 8 - 50 - (BLOCKS / 6) * 57) / 22;
    for (y = 0; y < VDP_HEIGHT; y += 16)
        for (x = 0; x < VDP_WIDTH; x += 16)
        {
            const uint8_t *chroma = yuv + VDP_WIDTH * VDP_HEIGHT + y / 2 * (VDP_WIDTH / 2) + x / 2;
            for (i = 0; i < 4; ++i)
                Transform(&blocks[b++], yuv + (y + 8 * (i / 2)) * VDP_WIDTH + x + 8 * (i % 2),
                          VDP_WIDTH, histogram);
            Transform(&blocks[b++], chroma, VDP_WIDTH / 2, histogram);
            Transform(&blocks[b++], chroma + VDP_WIDTH * VDP_HEIGHT / 4, VDP_WIDTH / 2, histogram);
        }
    for (threshold = 127; threshold && histogram[threshold] <= remaining; --threshold)
        remaining -= histogram[threshold];

    memset(picture, 0, VDP_BYTES);
    Put(&w, 32, 22); /* PSC */
    Put(&w, temporal, 8);
    Put(&w, 0x82, 8); /* PTYPE, QCIF */
    Put(&w, 0, 5); /* intra, no optional modes */
    Put(&w, QP, 5);
    Put(&w, 0, 2); /* CPM, PEI */
    for (b = 0; b < BLOCKS; b += 6)
    {
        unsigned mask = 0, last[6] = {0};
        for (i = 0; i < 6; ++i)
        {
            for (j = 0; j < TERMS; ++j)
            {
                int value = blocks[b+i].ac[j];
                unsigned strength = value < 0 ? -value : value;
                if (!value || strength < threshold || (strength == threshold && !remaining))
                    blocks[b+i].ac[j] = 0;
                else
                {
                    if (strength == threshold)
                        --remaining;
                    last[i] = j + 1;
                }
            }
            mask = (mask << 1) | (last[i] != 0);
        }
        Put(&w, (mask & 3) ? mask & 3 : 1, (mask & 3) ? 3 : 1); /* INTRA MCBPC */
        Put(&w, cbpy[mask >> 2], bits[mask >> 2]);
        for (i = 0; i < 6; ++i)
        {
            unsigned run = 0;
            Put(&w, blocks[b+i].dc, 8);
            for (j = 0; j < last[i]; ++j)
            {
                if (!blocks[b+i].ac[j])
                {
                    ++run;
                    continue;
                }
                Put(&w, 3, 7);
                Put(&w, j + 1 == last[i], 1);
                Put(&w, run, 6);
                Put(&w, (uint8_t)blocks[b+i].ac[j], 8);
                run = 0;
            }
        }
    }
    return (w.bit + 7) / 8;
}
