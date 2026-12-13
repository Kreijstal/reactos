/*
 * Copyright 2012, 2016 Red Hat Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Ben Skeggs
 */
/* Adapted from Nouveau nvkm/engine/fifo/{gf100,gk104,gp100}.c.
 * Only prepare memory. Do not assign a PFIFO channel or switch a runlist
 * until the instance, page tables and engine objects are pinned.
 */
#ifndef NV_HOST_TEST
#include "../uefifb/uefifb.h"
#endif
#include "submit.h"

NV_RESULT
NvPrepareChannel(ULONG Chip, const NV_CHANNEL_CONFIG *C,
                 ULONG *Page, ULONG Bytes, ULONG Entry[2])
{
    const ULONGLONG Limit = 1ULL << 40;
    ULONG UserBytes = Chip == NV_GF114 ? 4096 : 512;
    ULONG LogSlots = 0, I;

    if (!C || !Page || !Entry || Bytes < 4096 || (Chip != NV_GF114 && Chip != NV_GP106) ||
        !C->Instance || (C->Instance & 4095) || C->Instance > Limit - 4096 ||
        !C->Userd || (C->Userd & (UserBytes - 1)) || C->Userd > Limit - UserBytes ||
        (C->Userd < C->Instance + 4096 && C->Instance < C->Userd + UserBytes) ||
        !C->GpVa || (C->GpVa & 4095) || C->GpVa > Limit - sizeof(NV_DMA) ||
        !C->DeviceMask || C->DeviceMask > 0xfff ||
        C->ChannelId >= C->ChannelCount || C->ChannelCount > 0x4000 ||
        C->RunQueue > 1 || (Chip == NV_GF114 && (C->ChannelCount > 128 || C->RunQueue)))
        return NvInvalid;

    for (I = NV_SLOTS; I > 1; I >>= 1)
        ++LogSlots;
    /* Leave the remainder of the instance page (including VM data) alone. */
    for (I = 0; I < 0x100 / 4; ++I)
        Page[I] = 0;
    Page[0x08 / 4] = (ULONG)C->Userd;
    Page[0x0c / 4] = (ULONG)(C->Userd >> 32);
    Page[0x10 / 4] = 0x0000face;
    Page[0x30 / 4] = 0xfffff902;
    Page[0x48 / 4] = (ULONG)C->GpVa;
    Page[0x4c / 4] = (ULONG)(C->GpVa >> 32) | (LogSlots << 16);
    Page[0x84 / 4] = 0x20400000;
    Page[0x94 / 4] = 0x30000000 | C->DeviceMask;
    Page[0x9c / 4] = 0x00000100;
    Page[0xac / 4] = 0x0000001f;
    Page[0xb8 / 4] = 0xf8000000;
    Page[0xf8 / 4] = 0x10003080;
    Page[0xfc / 4] = 0x10000010;
    if (Chip == NV_GF114)
    {
        Page[0x54 / 4] = 2;
        Page[0xa4 / 4] = Page[0xa8 / 4] = 0x1f1f1f1f;
        Entry[0] = C->ChannelId;
        Entry[1] = 4;
    }
    else
    {
        Page[0xe8 / 4] = C->ChannelId;
        Entry[0] = C->ChannelId | (C->RunQueue << 14);
        Entry[1] = (ULONG)(C->Instance >> 12);
    }
    return NvOk;
}
