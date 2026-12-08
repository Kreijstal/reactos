/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     In-driver text log ring
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Every DPRINT1 of the miniport and every message of the rtw88 hardware
 * layer (rtw_err/rtw_warn/rtw_info, RtwDbgPrint) goes to the kernel
 * debugger and also into this ring, timestamped, so a post-mortem with KD
 * (`db rtw88!gRtw88LogRing`) still has the bring-up story when the boot
 * log was lost.  Same scheme as the ar9485 driver's log.c.
 */

#include "rtw88.h"
#undef DbgPrint     /* this file talks to the real one */

#include <stdarg.h>
#include <ntstrsafe.h>

#define RTW88_LOG_SIZE 16384

static CHAR gRtw88LogRing[RTW88_LOG_SIZE];
static ULONG gRtw88LogHead;        /* next byte to write */
static ULONG gRtw88LogTotal;       /* bytes ever written; > SIZE = wrapped */
static BOOLEAN gRtw88LogAtLineStart = TRUE;
static KSPIN_LOCK gRtw88LogLock;
static LONG gRtw88LogLockInit;

static VOID
RTW88LogAppend(_In_reads_(Length) const CHAR *Text, _In_ ULONG Length)
{
    ULONG i;

    for (i = 0; i < Length; ++i)
    {
        gRtw88LogRing[gRtw88LogHead] = Text[i];
        gRtw88LogHead = (gRtw88LogHead + 1) % RTW88_LOG_SIZE;
        gRtw88LogTotal++;
    }
}

static VOID
RTW88VLog(_In_ PCSTR Format, _In_ va_list Args)
{
    CHAR Line[256];
    va_list Copy;
    KIRQL OldIrql;
    ULONG Length = 0;

    va_copy(Copy, Args);
    (VOID)vDbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, Format, Copy);
    va_end(Copy);

    if (NT_SUCCESS(RtlStringCbVPrintfA(Line, sizeof(Line), Format, Args)))
        Length = (ULONG)strlen(Line);
    else
        Length = sizeof(Line) - 1;     /* truncated, keep what fits */

    if (InterlockedCompareExchange(&gRtw88LogLockInit, 1, 0) == 0)
        KeInitializeSpinLock(&gRtw88LogLock);

    KeAcquireSpinLock(&gRtw88LogLock, &OldIrql);
    if (gRtw88LogAtLineStart)
    {
        CHAR Stamp[24];
        ULONGLONG Now = KeQueryInterruptTime() / 10000ULL;   /* ms */
        RtlStringCbPrintfA(Stamp, sizeof(Stamp), "[%7I64u.%03I64u] ",
                           Now / 1000, Now % 1000);
        RTW88LogAppend(Stamp, (ULONG)strlen(Stamp));
    }
    RTW88LogAppend(Line, Length);
    gRtw88LogAtLineStart = (Length != 0 && Line[Length - 1] == '\n');
    KeReleaseSpinLock(&gRtw88LogLock, OldIrql);
}

ULONG
__cdecl
RTW88DbgPrint(_In_ PCSTR Format, ...)
{
    va_list Args;

    va_start(Args, Format);
    RTW88VLog(Format, Args);
    va_end(Args);
    return 0;
}

/* The hardware layer's printk (rtw_compat.h). */
int
RtwDbgPrint(const char *Format, ...)
{
    va_list Args;

    va_start(Args, Format);
    RTW88VLog(Format, Args);
    va_end(Args);
    return 0;
}

/* Copy the ring, oldest byte first, into Buffer.  Returns bytes copied. */
ULONG
RTW88LogCopy(_Out_writes_bytes_(Length) PUCHAR Buffer, _In_ ULONG Length)
{
    KIRQL OldIrql;
    ULONG Available, Start, i;

    if (gRtw88LogLockInit == 0 || Length == 0)
        return 0;

    KeAcquireSpinLock(&gRtw88LogLock, &OldIrql);
    Available = (gRtw88LogTotal >= RTW88_LOG_SIZE) ? RTW88_LOG_SIZE
                                                     : gRtw88LogHead;
    if (Available > Length)
        Available = Length;
    Start = (gRtw88LogHead + RTW88_LOG_SIZE - Available) % RTW88_LOG_SIZE;
    for (i = 0; i < Available; ++i)
        Buffer[i] = (UCHAR)gRtw88LogRing[(Start + i) % RTW88_LOG_SIZE];
    KeReleaseSpinLock(&gRtw88LogLock, OldIrql);

    return Available;
}
