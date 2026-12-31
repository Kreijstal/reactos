/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Host unit test for the buffers of a miniport without 64-bit DMA.
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Not built by CMake.  It compiles the functions under test out of the driver:
 *     sed -n -e 's/\r$//' -e '/^#define LOW_BUFFER_COUNT/,/^ \* @brief Reserves the memory/p' \
 *         fdo.c | sed -e '$d' | sed -e '$d' > lowbuffer_fdo.h
 *     gcc -std=gnu99 -Wall -o test_lowbuffer test_lowbuffer.c && ./test_lowbuffer
 *
 * The buffers must exist exactly when the HAL would copy, answers must go
 * through them but plain reads and writes must not, and no two requests may
 * ever get the same one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define _In_
#define VOID void
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096
#define SRB_FLAGS_DATA_IN 0x40
#define SRB_FLAGS_DATA_OUT 0x80
#define SRB_FUNCTION_EXECUTE_SCSI 0
#define SRB_FUNCTION_IO_CONTROL 2
#define SCSIOP_READ6 0x08
#define SCSIOP_WRITE6 0x0A
#define SCSIOP_WRITE 0x2A
#define SCSIOP_WRITE16 0x8A
#define SCSIOP_WRITE12 0xAA
#define SCSIOP_INQUIRY 0x12
#define SCSIOP_READ_CAPACITY 0x25
#define SCSIOP_READ 0x28
#define SCSIOP_READ16 0x88
#define SCSIOP_READ12 0xA8
#define STOR_MAP_NO_BUFFERS 0
#define STOR_MAP_NON_READ_WRITE_BUFFERS 2
#define STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE 3
#define SCSI_DMA64_MINIPORT_SUPPORTED 0x01
#define SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED 0x02
#define MmCached 1
#define DPRINT1(...) ((void)0)

typedef int LONG;
typedef unsigned int ULONG;
typedef unsigned char UCHAR, *PUCHAR, BOOLEAN;
typedef union { long long QuadPart; } PHYSICAL_ADDRESS;
typedef struct { PHYSICAL_ADDRESS BaseAddress, NumberOfBytes; } PHYSICAL_MEMORY_RANGE, *PPHYSICAL_MEMORY_RANGE;
typedef struct { ULONG ByteCount; } MDL;
typedef struct { MDL *MdlAddress; } IRP, *PIRP;
typedef struct { ULONG SrbFlags, DataTransferLength; UCHAR Function, Cdb[16]; } SCSI_REQUEST_BLOCK, *PSCSI_REQUEST_BLOCK;
typedef struct
{
    ULONG NumberOfElements;
    size_t Reserved;
    struct { PHYSICAL_ADDRESS Address; ULONG Length; size_t Reserved; } Elements[1];
} SCATTER_GATHER_LIST, *PSCATTER_GATHER_LIST;
typedef struct
{
    struct
    {
        BOOLEAN IsVirtual;
        struct { ULONG MapBuffers; UCHAR Dma64BitAddresses; } PortConfig;
    } Miniport;
    void *DmaAdapter;
    PUCHAR LowBuffers;
    PHYSICAL_ADDRESS LowBuffersPhysical;
    volatile LONG LowBuffersInUse;
} FDO_DEVICE_EXTENSION, *PFDO_DEVICE_EXTENSION;

#define PHYSICAL 0x12340000
static int Failures, Live;
static BOOLEAN HighMemory;

static PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void)
{
    PPHYSICAL_MEMORY_RANGE Ranges = calloc(3, sizeof(*Ranges));

    Ranges[0].BaseAddress.QuadPart = 0x100000;
    Ranges[0].NumberOfBytes.QuadPart = 0xFFF00000;    /* Ends at 4 GB exactly */
    if (HighMemory)
    {
        Ranges[1].BaseAddress.QuadPart = 0x100000000;
        Ranges[1].NumberOfBytes.QuadPart = PAGE_SIZE;
    }
    return Ranges;
}
#define ExFreePool free

static void *MmAllocateContiguousMemorySpecifyCache(size_t Size, PHYSICAL_ADDRESS Low, PHYSICAL_ADDRESS High,
                                                    PHYSICAL_ADDRESS Boundary, int Type)
{
    Live++;
    return High.QuadPart == 0xFFFFFFFF ? calloc(1, Size) : NULL;
}

static PHYSICAL_ADDRESS MmGetPhysicalAddress(void *Address)
{
    PHYSICAL_ADDRESS Physical = { PHYSICAL };
    return Physical;
}

#define MmGetMdlByteCount(Mdl) ((Mdl)->ByteCount)
#define InterlockedBitTestAndSet(p, b) ((__sync_fetch_and_or(p, 1 << (b)) >> (b)) & 1)
#define InterlockedBitTestAndReset(p, b) ((__sync_fetch_and_and(p, ~(1 << (b))) >> (b)) & 1)

#include "lowbuffer_fdo.h"

static void Check(int Ok, const char *What)
{
    if (!Ok)
    {
        printf("FAIL: %s\n", What);
        Failures++;
    }
}

static BOOLEAN Allocates(BOOLEAN High, UCHAR Dma64, ULONG MapBuffers, BOOLEAN Virtual)
{
    FDO_DEVICE_EXTENSION Fdo = { { Virtual, { MapBuffers, Dma64 } }, &Fdo };

    HighMemory = High;
    PortAllocateLowBuffers(&Fdo);
    return Fdo.LowBuffers != NULL;
}

static BOOLEAN Needs(PFDO_DEVICE_EXTENSION Fdo, UCHAR Function, UCHAR Code, ULONG Flags, ULONG Length, ULONG MdlLength)
{
    SCSI_REQUEST_BLOCK Srb = { Flags, Length, Function, { Code } };
    MDL Mdl = { MdlLength };
    IRP Irp = { MdlLength ? &Mdl : NULL };

    return PortNeedsLowBuffer(Fdo, &Srb, &Irp);
}

int main(void)
{
    FDO_DEVICE_EXTENSION Fdo = { { FALSE, { STOR_MAP_NON_READ_WRITE_BUFFERS, 0 } }, &Fdo };
    PSCATTER_GATHER_LIST List, Other;
    PUCHAR Buffers[LOW_BUFFER_COUNT], Old;
    ULONG i, j;

    Check(Allocates(TRUE, 0, STOR_MAP_NON_READ_WRITE_BUFFERS, FALSE), "32-bit DMA, memory above 4 GB");
    Check(Allocates(TRUE, 0x80, STOR_MAP_NON_READ_WRITE_BUFFERS, FALSE), "only the system has 64-bit DMA");
    Check(!Allocates(FALSE, 0, STOR_MAP_NON_READ_WRITE_BUFFERS, FALSE), "no memory above 4 GB");
    Check(!Allocates(TRUE, SCSI_DMA64_MINIPORT_SUPPORTED, STOR_MAP_NON_READ_WRITE_BUFFERS, FALSE), "64-bit DMA");
    Check(!Allocates(TRUE, 0, STOR_MAP_NO_BUFFERS, FALSE), "the miniport never touches the buffer");
    Check(!Allocates(TRUE, 0, STOR_MAP_NON_READ_WRITE_BUFFERS, TRUE), "a virtual miniport");

    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_INQUIRY, SRB_FLAGS_DATA_IN, 36, 36), "no buffers");
    HighMemory = TRUE;
    PortAllocateLowBuffers(&Fdo);
    Old = Fdo.LowBuffers;
    Live = 0;
    PortAllocateLowBuffers(&Fdo);
    Check(Live == 0 && Fdo.LowBuffers == Old, "a second start keeps the buffers");

    Check(Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_INQUIRY, SRB_FLAGS_DATA_IN, 36, 36), "INQUIRY");
    Check(Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_READ_CAPACITY, SRB_FLAGS_DATA_IN, 8, 8), "READ CAPACITY");
    Check(Needs(&Fdo, SRB_FUNCTION_IO_CONTROL, SCSIOP_READ, SRB_FLAGS_DATA_IN, 512, 512), "an I/O control");
    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_READ, SRB_FLAGS_DATA_IN, 512, 512), "READ");
    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_READ16, SRB_FLAGS_DATA_IN, 512, 512), "READ16");
    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, 0x55, SRB_FLAGS_DATA_OUT, 24, 24), "MODE SELECT");
    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_INQUIRY, SRB_FLAGS_DATA_IN, 36, 0), "no MDL");
    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_INQUIRY, SRB_FLAGS_DATA_IN, 36, 35), "a short MDL");
    Check(!Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_INQUIRY, SRB_FLAGS_DATA_IN,
                 LOW_BUFFER_SIZE + 1, LOW_BUFFER_SIZE + 1), "more than a buffer holds");
    Fdo.Miniport.PortConfig.MapBuffers = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    Check(Needs(&Fdo, SRB_FUNCTION_EXECUTE_SCSI, SCSIOP_READ, SRB_FLAGS_DATA_IN, 512, 512), "READ, all mapped");

    for (i = 0; i < LOW_BUFFER_COUNT; i++)
    {
        Buffers[i] = PortAllocateLowBuffer(&Fdo);
        for (j = 0; j < i; j++)
            Check(Buffers[i] != Buffers[j], "every request gets its own buffer");
        List = PortBuildLowBufferList(&Fdo, Buffers[i], LOW_BUFFER_SIZE);
        Check(List->NumberOfElements == 1 && List->Elements[0].Length == LOW_BUFFER_SIZE &&
              List->Elements[0].Address.QuadPart == PHYSICAL + (Buffers[i] - Fdo.LowBuffers), "the list");
        Check((PUCHAR)(List + 1) <= Old + LOW_BUFFER_COUNT * LOW_BUFFER_SIZE + PAGE_SIZE, "the list is in bounds");
    }
    Check(PortAllocateLowBuffer(&Fdo) == NULL, "no buffer is left");
    Other = PortBuildLowBufferList(&Fdo, Buffers[0], 36);
    Check(Other->Elements[0].Length == 36 && List->Elements[0].Length == LOW_BUFFER_SIZE, "every list is its own");
    PortFreeLowBuffer(&Fdo, Buffers[5]);
    Check(PortAllocateLowBuffer(&Fdo) == Buffers[5], "a freed buffer is used again");
    for (i = 0; i < LOW_BUFFER_COUNT; i++)
        PortFreeLowBuffer(&Fdo, Buffers[i]);
    Check(Fdo.LowBuffersInUse == 0, "all are free in the end");

    printf("%d failures\n", Failures);
    return Failures != 0;
}
