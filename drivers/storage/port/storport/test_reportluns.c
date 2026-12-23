/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host unit test for the REPORT LUNS scan and the DMA defaults.
 *
 * Not built by CMake.  It compiles the functions under test out of the driver:
 *     sed -n -e 's/\r$//' -e '/^PortSendReportLuns(/,/^}/{s/^PortSend/static NTSTATUS &/;p}' \
 *         fdo.c > reportluns_fdo.h
 *     sed -n -e 's/\r$//' -e '/PortConfig->Dma32BitAddresses = /,/PortConfig->DemandMode = /p' \
 *         miniport.c > reportluns_cfg.h
 *     gcc -std=gnu99 -Wall -o test_reportluns test_reportluns.c && ./test_reportluns
 *
 * Every buffer must be freed exactly once whichever allocation fails, and a
 * miniport must be told that the system has 64-bit DMA exactly when it does.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define _In_
#define _Out_
#define _Out_writes_(x)
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_PENDING 0x103
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009A)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185)
#define SRB_STATUS(s) ((s) & 0x3F)
#define SRB_STATUS_PENDING 0x00
#define SRB_STATUS_SUCCESS 0x01
#define SRB_STATUS_BAD_FUNCTION 0x22
#define SRB_STATUS_BAD_SRB_BLOCK_LENGTH 0x15
#define SRB_STATUS_NO_DEVICE 0x08
#define SRB_STATUS_SELECTION_TIMEOUT 0x0A
#define SRB_STATUS_DATA_OVERRUN 0x12
#define SRB_STATUS_QUEUE_FROZEN 0x40
#define SRB_FUNCTION_EXECUTE_SCSI 0
#define SRB_FLAGS_DATA_IN 0x40
#define SRB_FLAGS_DISABLE_SYNCH_TRANSFER 0x08
#define SCSIOP_REPORT_LUNS 0xA0
#define SCSI_DMA64_SYSTEM_SUPPORTED 0x80
#define IOCTL_SCSI_EXECUTE_IN 0
#define SENSE_BUFFER_SIZE 18
#define TAG_SENSE_DATA 1
#define TAG_REPORT_LUN_DATA 2
#define FIELD_OFFSET(t, f) ((ULONG)offsetof(t, f))
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define DPRINT(...) ((void)0)
#define DPRINT1(...) ((void)0)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define KeInitializeEvent(e, t, s) ((void)(e))
#define KeWaitForSingleObject(e, r, m, a, t) ((void)(e))

typedef int NTSTATUS;
typedef unsigned int ULONG, *PULONG;
typedef unsigned char UCHAR, *PUCHAR, BOOLEAN;
typedef int KEVENT;
typedef struct { NTSTATUS Status; } IO_STATUS_BLOCK;
typedef struct { UCHAR Data[SENSE_BUFFER_SIZE]; } *PSENSE_DATA;
typedef union { struct { UCHAR OperationCode, R[5], AllocationLength[4], C[2]; } REPORT_LUNS; } CDB, *PCDB;
typedef struct
{
    ULONG Length, SrbFlags, TimeOutValue, SenseInfoBufferLength, DataTransferLength;
    UCHAR PathId, TargetId, Lun, Function, CdbLength, SrbStatus, Cdb[16];
    void *OriginalRequest, *SenseInfoBuffer, *DataBuffer;
} SCSI_REQUEST_BLOCK;
typedef struct { struct { struct { SCSI_REQUEST_BLOCK *Srb; } Scsi; } Parameters; } IO_STACK_LOCATION, *PIO_STACK_LOCATION;
typedef struct { IO_STACK_LOCATION Stack; } IRP, *PIRP;
typedef struct { void *Device; ULONG Bus, Target, Lun; } *PPDO_DEVICE_EXTENSION;
typedef struct { UCHAR BusId : 6, AddressMethod : 2, Level1Address, Rest[6]; } LUN_DESCRIPTOR, *PLUN_DESCRIPTOR;
typedef struct { UCHAR LunListLength[4], Reserved[4]; LUN_DESCRIPTOR LunDescriptor[1]; }
    REPORT_LUNS_DATA, *PREPORT_LUNS_DATA;

static int Failures, Allocations, FailAt, Live, NullFrees;
static ULONG Units;
static IRP TheIrp;

static void *ExAllocatePoolWithTag(int Type, size_t Size, ULONG Tag)
{
    if (++Allocations == FailAt)
        return NULL;
    Live++;
    return malloc(Size);
}
#define NonPagedPool 0

static void ExFreePoolWithTag(void *Block, ULONG Tag)
{
    if (Block == NULL)
    {
        NullFrees++;
        return;
    }
    Live--;
    free(Block);
}

#define IoBuildDeviceIoControlRequest(c, d, i, il, o, ol, n, e, s) ((void)(s), &TheIrp)
#define IoGetNextIrpStackLocation(Irp) (&(Irp)->Stack)

/* A device that reports an overrun and the length it needs, as stornvme does */
static NTSTATUS IoCallDriver(void *Device, PIRP Irp)
{
    SCSI_REQUEST_BLOCK *Srb = Irp->Stack.Parameters.Scsi.Srb;
    PUCHAR Data = Srb->DataBuffer;
    ULONG Length = Units * 8, i;

    Data[0] = Length >> 24; Data[1] = Length >> 16; Data[2] = Length >> 8; Data[3] = Length;
    if (Srb->DataTransferLength < Length + 8)
    {
        Srb->SrbStatus = SRB_STATUS_DATA_OVERRUN;
        return STATUS_IO_DEVICE_ERROR;
    }
    for (i = 0; i < Units; i++)
    {
        memset(Data + 8 + i * 8, 0, 8);
        Data[8 + i * 8 + 1] = i;
    }
    Srb->SrbStatus = SRB_STATUS_SUCCESS;
    return STATUS_SUCCESS;
}

#include "reportluns_fdo.h"

static void Check(int Ok, const char *What)
{
    if (!Ok)
    {
        printf("FAIL: %s\n", What);
        Failures++;
    }
}

static void Scan(ULONG UnitCount, int Fail, NTSTATUS Expected)
{
    UCHAR List[255];
    ULONG Count = 0;
    NTSTATUS Status;
    char Name[64];

    memset(&TheIrp, 0, sizeof(TheIrp));
    Units = UnitCount; FailAt = Fail;
    Allocations = Live = NullFrees = 0;
    Status = PortSendReportLuns(calloc(1, 64), &Count, List, sizeof(List));

    snprintf(Name, sizeof(Name), "%u units, allocation %d fails", UnitCount, Fail);
    Check(Status == Expected, Name);
    Check(NullFrees == 0, "NULL is never freed");
    Check(Live == 0, "nothing is leaked");
    if (Expected == STATUS_SUCCESS)
        Check(Count == UnitCount && List[UnitCount - 1] == UnitCount - 1, "all units are listed");
}

static UCHAR Dma64Default(BOOLEAN System)
{
    struct { BOOLEAN Dma32BitAddresses, DemandMode; UCHAR Dma64BitAddresses; } Config = {0}, *PortConfig = &Config;
    BOOLEAN *Mm64BitPhysicalAddress = &System;

    (void)Mm64BitPhysicalAddress;
#include "reportluns_cfg.h"
    return Config.Dma64BitAddresses;
}

int main(void)
{
    Scan(1, 0, STATUS_SUCCESS);
    Scan(255, 0, STATUS_SUCCESS);
    Scan(1, 1, STATUS_INSUFFICIENT_RESOURCES);
    Scan(1, 2, STATUS_INSUFFICIENT_RESOURCES);
    Scan(255, 3, STATUS_INSUFFICIENT_RESOURCES);

    Check(Dma64Default(TRUE) == SCSI_DMA64_SYSTEM_SUPPORTED, "64-bit DMA is offered on a 64-bit system");
    Check(Dma64Default(FALSE) == 0, "64-bit DMA is not offered elsewhere");

    printf("%d failures\n", Failures);
    return Failures != 0;
}
