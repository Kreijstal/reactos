/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from LiberNT drivers/usb/lntuvc/pin.c
 * Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */
#include "payload.h"
#include <string.h>

#define UVC_HDR_FID 0x01
#define UVC_HDR_EOF 0x02
#define UVC_HDR_STI 0x20
#define UVC_HDR_ERR 0x40

static void
UvcFinishFrame(UVC_STREAM *Stream)
{
    int Still = (Stream->Flags & UVC_HDR_STI) != 0;

    Stream->Active = 0;
    if (Stream->Error || !Stream->Used ||
        (!Still && Stream->FixedSize && Stream->Used != Stream->Capacity))
    {
        ++Stream->Dropped;
        return;
    }
    Stream->Deliver(Stream->Context, Stream->Buffer, Stream->Used, Still);
}

void
UvcPayload(UVC_STREAM *Stream, const uint8_t *Packet, size_t Size)
{
    uint8_t Flags;
    size_t Length;

    if (!Packet || Size < 2 || Packet[0] < 2 || Packet[0] > Size)
    {
        if (Stream->Active)
            Stream->Error = 1;
        return;
    }

    Flags = Packet[1];
    Length = Size - Packet[0];
    if (Stream->Active && ((Flags ^ Stream->Flags) & UVC_HDR_FID))
        UvcFinishFrame(Stream);

    if (!Stream->Active)
    {
        /* After EOF, ignore duplicates until the camera toggles FID. */
        if (Stream->HaveFrameId && !((Flags ^ Stream->Flags) & UVC_HDR_FID))
            return;
        if (!Length && !(Flags & UVC_HDR_ERR))
            return;
        Stream->Active = 1;
        Stream->HaveFrameId = 1;
        Stream->Flags = Flags;
        Stream->Used = 0;
        Stream->Error = 0;
    }

    if ((Flags & UVC_HDR_ERR) || Length > Stream->Capacity - Stream->Used)
        Stream->Error = 1;
    if (!Stream->Error && Length)
    {
        memcpy(Stream->Buffer + Stream->Used, Packet + Packet[0], Length);
        Stream->Used += Length;
    }

    if (Flags & UVC_HDR_EOF)
        UvcFinishFrame(Stream);
}
