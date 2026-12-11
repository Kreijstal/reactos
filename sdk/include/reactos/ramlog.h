/*
 * PROJECT:     ReactOS Boot Loader / Kernel Debugger
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Layout of the persistent RAM debug log (/DEBUGPORT=RAM)
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * The UEFI loader keeps a region of RAM at the same physical address from one
 * boot to the next (the address is remembered in an EFI variable) and passes
 * it to the kernel with /PSTORE=<physical address>,<size>. With
 * /DEBUGPORT=RAM the kernel appends its debug output there. A warm reset
 * leaves RAM alone, so the next time the loader starts it finds the log of
 * the previous boot and writes it to a FAT volume as \rosdebug-prev.log.
 *
 * The region starts with this header, in a page of its own; the data follows.
 * The first HeadSize bytes of data are written once, in order, so the start of
 * the boot always survives; the rest is a ring that keeps the latest output.
 * Written counts every byte ever written: bytes are copied first, and Written
 * is updated after them, so a log cut by a reset ends at a whole write.
 */

#pragma once

#define RAMLOG_MAGIC        0x474C4D4152534F52ULL /* "ROSRAMLG" */
#define RAMLOG_VERSION      1
#define RAMLOG_HEADER_SIZE  0x1000
#define RAMLOG_DEFAULT_SIZE (8 * 1024 * 1024)

typedef struct _RAMLOG_HEADER
{
    /* Set when the log is reset, covered by Checksum */
    ULONGLONG Magic;
    ULONG Version;
    ULONG HeaderSize;
    ULONGLONG PhysicalAddress;
    ULONG DataSize;
    ULONG HeadSize;
    ULONG BootId;
    ULONG Checksum;

    /* Updated by the writers */
    volatile ULONGLONG Written;
    volatile ULONG Flags;
} RAMLOG_HEADER, *PRAMLOG_HEADER;

/* Flags: who wrote to the log */
#define RAMLOG_FLAG_LOADER  0x00000001
#define RAMLOG_FLAG_KERNEL  0x00000002

FORCEINLINE
ULONG
RamLogChecksum(
    _In_ const RAMLOG_HEADER *Header)
{
    const ULONG *p = (const ULONG *)Header;
    ULONG i, Sum = 0x52414D4C;

    for (i = 0; i < FIELD_OFFSET(RAMLOG_HEADER, Checksum) / sizeof(ULONG); i++)
        Sum = ((Sum << 5) | (Sum >> 27)) ^ p[i];
    return Sum;
}

FORCEINLINE
BOOLEAN
RamLogIsValid(
    _In_ const RAMLOG_HEADER *Header,
    _In_ ULONGLONG PhysicalAddress,
    _In_ ULONG RegionSize)
{
    return (Header->Magic == RAMLOG_MAGIC) &&
           (Header->Version == RAMLOG_VERSION) &&
           (Header->HeaderSize == RAMLOG_HEADER_SIZE) &&
           (Header->PhysicalAddress == PhysicalAddress) &&
           (Header->DataSize + (ULONGLONG)RAMLOG_HEADER_SIZE <= RegionSize) &&
           (Header->HeadSize < Header->DataSize) &&
           (Header->Checksum == RamLogChecksum(Header));
}

/* Write the cache lines of a range back to RAM: a reset may drop dirty lines */
FORCEINLINE
VOID
RamLogFlush(
    _In_ const volatile VOID *Start,
    _In_ SIZE_T Length)
{
#if defined(_M_IX86) || defined(_M_AMD64)
    ULONG_PTR p = (ULONG_PTR)Start & ~(ULONG_PTR)63;
    ULONG_PTR End = (ULONG_PTR)Start + Length;

    for (; p < End; p += 64)
    {
#if defined(__GNUC__) || defined(__clang__)
        __asm__ __volatile__("clflush %0" : "+m" (*(volatile CHAR *)p));
#else
        _mm_clflush((const void *)p);
#endif
    }
#if defined(__GNUC__) || defined(__clang__)
    __asm__ __volatile__("mfence" ::: "memory");
#else
    _mm_mfence();
#endif
#else
    UNREFERENCED_PARAMETER(Start);
    UNREFERENCED_PARAMETER(Length);
#endif
}

/* Offset in the data of the byte with this index */
FORCEINLINE
ULONG
RamLogOffset(
    _In_ const RAMLOG_HEADER *Header,
    _In_ ULONGLONG Index)
{
    if (Index < Header->HeadSize)
        return (ULONG)Index;
    return Header->HeadSize +
           (ULONG)((Index - Header->HeadSize) % (Header->DataSize - Header->HeadSize));
}

/*
 * Append a string to the log. The data reaches RAM before Written counts it,
 * and Written right after, so that what a reset leaves behind is consistent.
 * The caller serializes the writers.
 */
FORCEINLINE
VOID
RamLogAppend(
    _Inout_ PRAMLOG_HEADER Header,
    _Out_ PUCHAR Data,
    _In_reads_(Length) const CHAR *String,
    _In_ ULONG Length)
{
    ULONGLONG Index = Header->Written;
    ULONG Offset, Chunk;

    while (Length != 0)
    {
        Offset = RamLogOffset(Header, Index);
        Chunk = ((Index < Header->HeadSize) ? Header->HeadSize : Header->DataSize) - Offset;
        if (Chunk > Length)
            Chunk = Length;
        RtlCopyMemory(Data + Offset, String, Chunk);
        RamLogFlush(Data + Offset, Chunk);
        String += Chunk;
        Length -= Chunk;
        Index += Chunk;
    }

    Header->Written = Index;
    RamLogFlush(&Header->Written, sizeof(Header->Written));
}
