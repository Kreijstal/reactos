/* SPDX-License-Identifier: GPL-2.0-or-later
 * Register layouts from Linux nouveau/nvkm/engine/disp/{nv50,gf119}.c
 * (nv50_head_state and gf119_head_state, armed rather than pending state).
 * Shared with the host tests. ULONG is 32 bits.
 */
#pragma once
#include "chip.h"

#define NV_MMIO_SIZE 0x641000

typedef ULONG (*NV_READ)(void *Base, ULONG Offset);

static ULONG
NvIdentify(ULONG Device, ULONG Boot)
{
    ULONG Chip = (Boot >> 20) & 0x1ff;
    if ((Device == 0x1200 && Chip == NV_GF114) ||
        (Device == 0x1c03 && Chip == NV_GP106))
        return Chip;
    return 0;
}

static ULONG
NvSurfaceSize(ULONGLONG Bar, ULONG Length, ULONGLONG Base, ULONG Size,
              ULONG Width, ULONG Height, ULONG Pitch, ULONG Depth)
{
    ULONGLONG Offset, Bytes;
    if (!Bar || Base < Bar || !Width || !Height || Pitch < Width ||
        Depth != 32 || Pitch > 0xffffffffu / 4)
        return 0;
    Offset = Base - Bar;
    Bytes = (ULONGLONG)Pitch * 4 * Height;
    if (Offset >= Length || Bytes > Length - Offset || Bytes > Size)
        return 0;
    return (ULONG)Bytes;
}

static ULONG
NvRefresh(void *Base, NV_READ Read, ULONG Chip, ULONG Width, ULONG Height)
{
    ULONG Mask, Head, Offset, Total, Start, End, Clock, Rate = 0;
    ULONGLONG Pixels;

    if (Chip == NV_GF114)
        Mask = 3;
    else if (Chip == NV_GP106)
        Mask = Read(Base, 0x612004) & 15;
    else
        return 0;

    for (Head = 0; Head < 4; ++Head)
    {
        if (!(Mask & (1u << Head)))
            continue;
        if (Chip == NV_GF114)
        {
            Offset = Head * 0x540 + 4;
            Total = Read(Base, 0x610af8 + Offset);
            Start = Read(Base, 0x610af0 + Offset);
            End = Read(Base, 0x610ae8 + Offset);
            Clock = (Read(Base, 0x610ad0 + Offset) & 0x3fffff) * 1000;
        }
        else
        {
            Offset = Head * 0x300;
            Total = Read(Base, 0x640414 + Offset);
            Start = Read(Base, 0x640420 + Offset);
            End = Read(Base, 0x64041c + Offset);
            Clock = Read(Base, 0x640450 + Offset);
        }
        if ((Start & 0xffff) >= (Total & 0xffff) || (Start >> 16) >= (Total >> 16) ||
            (Start & 0xffff) <= (End & 0xffff) || (Start >> 16) <= (End >> 16) ||
            (Start & 0xffff) - (End & 0xffff) != Width ||
            (Start >> 16) - (End >> 16) != Height)
            continue;
        Pixels = (ULONGLONG)(Total & 0xffff) * (Total >> 16);
        /* Multiple matching heads make identification ambiguous. */
        if (Rate)
            return 0;
        Rate = (ULONG)((Clock + Pixels / 2) / Pixels);
        if (Rate < 20 || Rate > 1000)
            return 0;
    }
    return Rate;
}
