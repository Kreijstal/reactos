/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from LiberNT drivers/usb/lntuvc/pin.c
 * Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

/* Data is borrowed until this callback returns. Do not reenter UvcPayload. */
typedef void (*UVC_DELIVER)(void *Context, const uint8_t *Data, size_t Size, int Still);

typedef struct _UVC_STREAM
{
    uint8_t *Buffer;
    size_t Capacity;
    size_t Used;
    UVC_DELIVER Deliver;
    void *Context;
    unsigned int Dropped;
    uint8_t Flags;
    int FixedSize;
    int HaveFrameId;
    int Active;
    int Error;
} UVC_STREAM;

/* Provide a zero-initialized stream, a buffer, its capacity and a callback.
 * FixedSize requires exactly Capacity bytes per video frame. Pass one complete
 * UVC payload per call (one isochronous packet or a reassembled bulk payload).
 * A null payload signals a failed transfer. */
void UvcPayload(UVC_STREAM *Stream, const uint8_t *Packet, size_t Size);
