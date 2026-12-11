/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     In-driver text log ring
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Every DPRINT1 of the miniport and every message of the rtlwifi hardware
 * layer (pr_err/pr_info, rtl_dbg, RtwDbgPrint) goes to the kernel
 * debugger and also into this ring, timestamped, so a post-mortem with KD
 * (`db rtl8723be!gRtl8723beLogRing`) still has the bring-up story when the boot
 * log was lost.  Same scheme as the ar9485 driver's log.c.
 */

#include "rtl8723be.h"
#undef DbgPrint     /* this file talks to the real one */

#include <stdarg.h>
#include <ntstrsafe.h>

#define RTL8723BE_LOG_SIZE 16384

static CHAR gRtl8723beLogRing[RTL8723BE_LOG_SIZE];
static ULONG gRtl8723beLogHead;        /* next byte to write */
static ULONG gRtl8723beLogTotal;       /* bytes ever written; > SIZE = wrapped */
static BOOLEAN gRtl8723beLogAtLineStart = TRUE;
static KSPIN_LOCK gRtl8723beLogLock;
static LONG gRtl8723beLogLockInit;

static VOID
RTL8723BELogAppend(_In_reads_(Length) const CHAR *Text, _In_ ULONG Length)
{
    ULONG i;

    for (i = 0; i < Length; ++i)
    {
        gRtl8723beLogRing[gRtl8723beLogHead] = Text[i];
        gRtl8723beLogHead = (gRtl8723beLogHead + 1) % RTL8723BE_LOG_SIZE;
        gRtl8723beLogTotal++;
    }
}

static VOID
RTL8723BEVLog(_In_ PCSTR Format, _In_ va_list Args)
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

    if (InterlockedCompareExchange(&gRtl8723beLogLockInit, 1, 0) == 0)
        KeInitializeSpinLock(&gRtl8723beLogLock);

    KeAcquireSpinLock(&gRtl8723beLogLock, &OldIrql);
    if (gRtl8723beLogAtLineStart)
    {
        CHAR Stamp[24];
        ULONGLONG Now = KeQueryInterruptTime() / 10000ULL;   /* ms */
        RtlStringCbPrintfA(Stamp, sizeof(Stamp), "[%7I64u.%03I64u] ",
                           Now / 1000, Now % 1000);
        RTL8723BELogAppend(Stamp, (ULONG)strlen(Stamp));
    }
    RTL8723BELogAppend(Line, Length);
    gRtl8723beLogAtLineStart = (Length != 0 && Line[Length - 1] == '\n');
    KeReleaseSpinLock(&gRtl8723beLogLock, OldIrql);
}

ULONG
__cdecl
RTL8723BEDbgPrint(_In_ PCSTR Format, ...)
{
    va_list Args;

    va_start(Args, Format);
    RTL8723BEVLog(Format, Args);
    va_end(Args);
    return 0;
}

/* The hardware layer's printk (rtw_compat.h). */
int
RtwDbgPrint(const char *Format, ...)
{
    va_list Args;

    va_start(Args, Format);
    RTL8723BEVLog(Format, Args);
    va_end(Args);
    return 0;
}

/* Copy the ring, oldest byte first, into Buffer.  Returns bytes copied. */
ULONG
RTL8723BELogCopy(_Out_writes_bytes_(Length) PUCHAR Buffer, _In_ ULONG Length)
{
    KIRQL OldIrql;
    ULONG Available, Start, i;

    if (gRtl8723beLogLockInit == 0 || Length == 0)
        return 0;

    KeAcquireSpinLock(&gRtl8723beLogLock, &OldIrql);
    Available = (gRtl8723beLogTotal >= RTL8723BE_LOG_SIZE) ? RTL8723BE_LOG_SIZE
                                                     : gRtl8723beLogHead;
    if (Available > Length)
        Available = Length;
    Start = (gRtl8723beLogHead + RTL8723BE_LOG_SIZE - Available) % RTL8723BE_LOG_SIZE;
    for (i = 0; i < Available; ++i)
        Buffer[i] = (UCHAR)gRtl8723beLogRing[(Start + i) % RTL8723BE_LOG_SIZE];
    KeReleaseSpinLock(&gRtl8723beLogLock, OldIrql);

    return Available;
}
