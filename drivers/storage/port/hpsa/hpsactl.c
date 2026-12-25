/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller discovery, transport setup and logical volume scan
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include "hpsa.h"

#define NDEBUG
#include <debug.h>

typedef struct _HPSA_BOARD
{
    ULONG BoardId;
    PCSTR Name;
} HPSA_BOARD;

/* Subsystem IDs (device << 16 | vendor) of the Gen6 to Gen9 boards */
static const HPSA_BOARD HpsaBoards[] =
{
    { 0x3241103C, "Smart Array P212" },
    { 0x3243103C, "Smart Array P410" },
    { 0x3245103C, "Smart Array P410i" },
    { 0x3247103C, "Smart Array P411" },
    { 0x3249103C, "Smart Array P812" },
    { 0x324A103C, "Smart Array P712m" },
    { 0x324B103C, "Smart Array P711m" },
    { 0x3350103C, "Smart Array P222" },
    { 0x3351103C, "Smart Array P420" },
    { 0x3352103C, "Smart Array P421" },
    { 0x3353103C, "Smart Array P822" },
    { 0x3354103C, "Smart Array P420i" },
    { 0x3355103C, "Smart Array P220i" },
    { 0x3356103C, "Smart Array P721m" },
    { 0x1920103C, "Smart Array P430i" },
    { 0x1921103C, "Smart Array P830i" },
    { 0x1922103C, "Smart Array P430" },
    { 0x1923103C, "Smart Array P431" },
    { 0x1924103C, "Smart Array P830" },
    { 0x1926103C, "Smart Array P731m" },
    { 0x1928103C, "Smart Array P230i" },
    { 0x1929103C, "Smart Array P530" },
    { 0x21BD103C, "Smart Array P244br" },
    { 0x21BE103C, "Smart Array P741m" },
    { 0x21BF103C, "Smart HBA H240ar" },
    { 0x21C0103C, "Smart Array P440ar" },
    { 0x21C1103C, "Smart Array P840ar" },
    { 0x21C2103C, "Smart Array P440" },
    { 0x21C3103C, "Smart Array P441" },
    { 0x21C5103C, "Smart Array P841" },
    { 0x21C6103C, "Smart HBA H244br" },
    { 0x21C7103C, "Smart HBA H240" },
    { 0x21C8103C, "Smart HBA H241" },
    { 0x21CA103C, "Smart Array P246br" },
    { 0x21CB103C, "Smart Array P840" },
};

static
VOID
HpsaStall(
    _In_ ULONG Milliseconds)
{
    while (Milliseconds--)
        StorPortStallExecution(1000);
}


/**
 * @brief Finds the access range of the BAR whose config space dword is at Offset.
 */
static
PACCESS_RANGE
HpsaFindBarRange(
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    _In_ PPCI_COMMON_HEADER Pci,
    _In_ ULONG Offset)
{
    ULONG Index = (Offset - FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.BaseAddresses)) / sizeof(ULONG);
    ULONGLONG Bar;
    ULONG Range;

    if (Offset < 0x10 || Offset > 0x24 || (Offset & 3))
        return NULL;

    Bar = Pci->u.type0.BaseAddresses[Index];
    if (Bar & PCI_ADDRESS_IO_SPACE)
        return NULL;
    if ((Bar & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT && Index < 5)
        Bar |= (ULONGLONG)Pci->u.type0.BaseAddresses[Index + 1] << 32;
    Bar &= ~0xFULL;

    for (Range = 0; Range < ConfigInfo->NumberOfAccessRanges; Range++)
    {
        PACCESS_RANGE Access = &(*ConfigInfo->AccessRanges)[Range];

        if (Access->RangeInMemory && (ULONGLONG)Access->RangeStart.QuadPart == Bar)
            return Access;
    }

    return NULL;
}


static
PVOID
HpsaMapRange(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    _In_ PACCESS_RANGE Range)
{
    return StorPortGetDeviceBase(Adapter,
                                 ConfigInfo->AdapterInterfaceType,
                                 ConfigInfo->SystemIoBusNumber,
                                 Range->RangeStart,
                                 Range->RangeLength,
                                 FALSE);
}


BOOLEAN
HpsaWaitForReady(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ ULONG TimeoutMs)
{
    ULONG Waited;

    for (Waited = 0; Waited < TimeoutMs; Waited += 10)
    {
        if (HpsaRead(Adapter, CISS_REG_SCRATCHPAD) == CISS_FIRMWARE_READY)
            return TRUE;
        HpsaStall(10);
    }

    return FALSE;
}


/**
 * @brief Maps the registers and the configuration table and reads what the board offers.
 */
BOOLEAN
HpsaFindController(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo)
{
    PCI_COMMON_HEADER Pci;
    PACCESS_RANGE Range = NULL;
    PUCHAR TableBase;
    ULONG Offset, Index, TableBar, TableOffset;
    CHAR Version[32] = "ReactOS hpsa 1.0";

    if (StorPortGetBusData(Adapter, PCIConfiguration, ConfigInfo->SystemIoBusNumber,
                           ConfigInfo->SlotNumber, &Pci, sizeof(Pci)) != sizeof(Pci))
    {
        DPRINT1("HPSA: cannot read the PCI configuration header\n");
        return FALSE;
    }

    Adapter->DeviceId = Pci.DeviceID;
    Adapter->BoardId = ((ULONG)Pci.u.type0.SubSystemID << 16) | Pci.u.type0.SubVendorID;
    Adapter->ProductName = "Smart Array";
    for (Index = 0; Index < RTL_NUMBER_OF(HpsaBoards); Index++)
    {
        if (HpsaBoards[Index].BoardId == Adapter->BoardId)
            Adapter->ProductName = HpsaBoards[Index].Name;
    }

    /* The register block is at the start of the first memory BAR */
    for (Offset = 0x10; Offset <= 0x24; Offset += 4)
    {
        if (Pci.u.type0.BaseAddresses[(Offset - 0x10) / 4] & PCI_ADDRESS_IO_SPACE)
            continue;
        Range = HpsaFindBarRange(ConfigInfo, &Pci, Offset);
        break;
    }
    if (Range == NULL || Range->RangeLength < CISS_REG_SIZE)
    {
        DPRINT1("HPSA: %04X:%04X has no usable memory BAR\n", Pci.VendorID, Pci.DeviceID);
        return FALSE;
    }

    Adapter->Registers = HpsaMapRange(Adapter, ConfigInfo, Range);
    if (Adapter->Registers == NULL)
    {
        DPRINT1("HPSA: cannot map the registers\n");
        return FALSE;
    }

    DPRINT1("HPSA: %s (PCI %04X:%04X, board %08lX), registers at %I64X\n",
            Adapter->ProductName, Pci.VendorID, Pci.DeviceID, Adapter->BoardId,
            Range->RangeStart.QuadPart);

    if (!HpsaWaitForReady(Adapter, HPSA_READY_TIMEOUT_MS))
    {
        DPRINT1("HPSA: firmware not ready (scratchpad %08lX)\n",
                HpsaRead(Adapter, CISS_REG_SCRATCHPAD));
        return FALSE;
    }

    /* Find the configuration table: a BAR (by config space offset) and an offset in it */
    TableBar = HpsaRead(Adapter, CISS_REG_CFGTABLE_BAR) & 0xFFFF;
    TableOffset = HpsaRead(Adapter, CISS_REG_CFGTABLE_OFFSET);
    if (TableBar == Offset || HpsaFindBarRange(ConfigInfo, &Pci, TableBar) == Range)
    {
        TableBase = Adapter->Registers;
    }
    else
    {
        PACCESS_RANGE TableRange = HpsaFindBarRange(ConfigInfo, &Pci, TableBar);

        if (TableRange == NULL)
        {
            DPRINT1("HPSA: configuration table in unknown BAR at %lX\n", TableBar);
            return FALSE;
        }
        TableBase = HpsaMapRange(Adapter, ConfigInfo, TableRange);
        Range = TableRange;
    }
    if (TableBase == NULL ||
        TableOffset + sizeof(CISS_CONFIG_TABLE) > Range->RangeLength)
    {
        DPRINT1("HPSA: configuration table at %lX+%lX does not fit its BAR\n", TableBar, TableOffset);
        return FALSE;
    }
    Adapter->Config = (PCISS_CONFIG_TABLE)(TableBase + TableOffset);

    if (StorPortReadRegisterUlong(Adapter, (PULONG)Adapter->Config->Signature) !=
        ('C' | ('I' << 8) | ('S' << 16) | ('S' << 24)))
    {
        DPRINT1("HPSA: no CISS signature in the configuration table\n");
        return FALSE;
    }

    Offset = HpsaReadConfig(Adapter, &Adapter->Config->TransportTableOffset);
    if (TableOffset + Offset + sizeof(CISS_TRANSPORT_TABLE) <= Range->RangeLength)
        Adapter->Transport = (PCISS_TRANSPORT_TABLE)((PUCHAR)Adapter->Config + Offset);

    Adapter->TransportSupport = HpsaReadConfig(Adapter, &Adapter->Config->TransportSupport);
    Adapter->MaxSgController = HpsaReadConfig(Adapter, &Adapter->Config->MaxScatterGatherElements);
    Adapter->MiscFirmwareSupport = HpsaReadConfig(Adapter, &Adapter->Config->MiscFirmwareSupport);
    if (Adapter->Transport == NULL)
        Adapter->TransportSupport &= ~CISS_TRANSPORT_PERFORMANT;
    if (Adapter->TransportSupport & CISS_TRANSPORT_PERFORMANT)
        Adapter->MaxCommandsController = HpsaReadConfig(Adapter, &Adapter->Config->MaxPerformantModeCommands);
    else
        Adapter->MaxCommandsController = HpsaReadConfig(Adapter, &Adapter->Config->CommandsOutMax);

    DPRINT1("HPSA: transport support %lX, active %lX, %lu commands, %lu SG entries, firmware flags %lX\n",
            Adapter->TransportSupport,
            HpsaReadConfig(Adapter, &Adapter->Config->TransportActive),
            Adapter->MaxCommandsController, Adapter->MaxSgController,
            Adapter->MiscFirmwareSupport);

    if (!(Adapter->TransportSupport & (CISS_TRANSPORT_SIMPLE | CISS_TRANSPORT_PERFORMANT)) ||
        Adapter->MaxCommandsController < 4)
    {
        DPRINT1("HPSA: no transport this driver can use\n");
        return FALSE;
    }

    /* Tell the firmware who is driving it; a reset clears this */
    StorPortWriteRegisterBufferUchar(Adapter, Adapter->Config->DriverVersion,
                                     (PUCHAR)Version, sizeof(Version));

    /* Report unit attentions, so a changed volume set is seen */
    HpsaWriteConfig(Adapter, &Adapter->Config->DriverSupport,
                    HpsaReadConfig(Adapter, &Adapter->Config->DriverSupport) |
                    CISS_DRIVER_UNIT_ATTENTION);

    return TRUE;
}


VOID
HpsaSetInterruptMask(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ BOOLEAN Enable)
{
    ULONG Off = Adapter->Performant ? CISS_PERF_INTR_OFF : CISS_SIMPLE_INTR_OFF;

    Adapter->InterruptsMasked = !Enable;
    HpsaWrite(Adapter, CISS_REG_INTR_MASK, Enable ? 0 : Off);
    (VOID)HpsaRead(Adapter, CISS_REG_INTR_MASK);
}


static
BOOLEAN
HpsaChangeTransport(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ ULONG Request)
{
    ULONG Waited, Active;

    HpsaWriteConfig(Adapter, &Adapter->Config->TransportRequest, Request);
    HpsaWriteConfig(Adapter, &Adapter->Config->CommandPoolAddressHigh, 0);
    HpsaWrite(Adapter, CISS_REG_INBOUND_DOORBELL, CISS_DB_CHANGE_REQUEST);

    for (Waited = 0; Waited < HPSA_MODE_CHANGE_TIMEOUT_MS; Waited++)
    {
        if (!(HpsaRead(Adapter, CISS_REG_INBOUND_DOORBELL) & CISS_DB_CHANGE_REQUEST))
            break;
        HpsaStall(1);
    }

    Active = HpsaReadConfig(Adapter, &Adapter->Config->TransportActive);
    if (Waited == HPSA_MODE_CHANGE_TIMEOUT_MS || !(Active & Request & (CISS_TRANSPORT_SIMPLE | CISS_TRANSPORT_PERFORMANT)))
    {
        DPRINT1("HPSA: transport change to %lX failed (active %lX, waited %lu ms)\n",
                Request, Active, Waited);
        return FALSE;
    }

    return TRUE;
}


/**
 * @brief Picks for each embedded SG count the smallest block fetch size that holds it.
 */
static
VOID
HpsaBuildBlockFetch(
    _In_ PHPSA_ADAPTER Adapter)
{
    static const ULONG Sizes[CISS_BLOCK_FETCH_ENTRIES] =
        { 5, 6, 8, 10, 12, 20, 28, CISS_SG_EMBEDDED + CISS_COMMAND_BASE_BLOCKS };
    ULONG Sg, Bucket;

    RtlCopyMemory(Adapter->BlockFetch, Sizes, sizeof(Sizes));
    for (Sg = 0; Sg <= CISS_SG_EMBEDDED; Sg++)
    {
        for (Bucket = 0; Bucket < CISS_BLOCK_FETCH_ENTRIES - 1; Bucket++)
        {
            if (Sizes[Bucket] >= Sg + CISS_COMMAND_BASE_BLOCKS)
                break;
        }
        Adapter->BucketForSg[Sg] = (UCHAR)Bucket;
    }
}


/**
 * @brief Puts the controller in simple mode, then in performant mode if it has it.
 *
 * Interrupts stay masked.  Also used again after a controller reset.
 */
BOOLEAN
HpsaEnterTransport(
    _In_ PHPSA_ADAPTER Adapter)
{
    ULONG Index;

    Adapter->Performant = FALSE;
    HpsaSetInterruptMask(Adapter, FALSE);

    if ((Adapter->TransportSupport & CISS_TRANSPORT_SIMPLE) &&
        !HpsaChangeTransport(Adapter, CISS_TRANSPORT_SIMPLE))
    {
        return FALSE;
    }

    if (!(Adapter->TransportSupport & CISS_TRANSPORT_PERFORMANT))
    {
        DPRINT1("HPSA: simple transport, %lu commands\n", Adapter->CommandCount);
        return TRUE;
    }

    /* The controller must find the reply ring zeroed */
    RtlZeroMemory(Adapter->ReplyRing, Adapter->CommandCount * sizeof(ULONGLONG));
    Adapter->ReplyIndex = 0;
    Adapter->ReplyCycle = 1;

    for (Index = 0; Index < CISS_BLOCK_FETCH_ENTRIES; Index++)
        HpsaWriteConfig(Adapter, &Adapter->Transport->BlockFetch[Index], Adapter->BlockFetch[Index]);
    HpsaWriteConfig(Adapter, &Adapter->Transport->ReplyQueueSize, Adapter->CommandCount);
    HpsaWriteConfig(Adapter, &Adapter->Transport->ReplyQueueCount, 1);
    HpsaWriteConfig(Adapter, &Adapter->Transport->ReplyQueueCounterLow, 0);
    HpsaWriteConfig(Adapter, &Adapter->Transport->ReplyQueueCounterHigh, 0);
    HpsaWriteConfig(Adapter, &Adapter->Transport->ReplyQueueAddress[0].Low, Adapter->ReplyRingPhysical);
    HpsaWriteConfig(Adapter, &Adapter->Transport->ReplyQueueAddress[0].High, 0);

    if (!HpsaChangeTransport(Adapter, CISS_TRANSPORT_PERFORMANT))
    {
        /* Simple mode still works; a board with neither left would have failed above */
        if (!(Adapter->TransportSupport & CISS_TRANSPORT_SIMPLE))
            return FALSE;
        DPRINT1("HPSA: staying in simple transport\n");
        return HpsaChangeTransport(Adapter, CISS_TRANSPORT_SIMPLE);
    }

    Adapter->Performant = TRUE;
    HpsaSetInterruptMask(Adapter, FALSE);
    DPRINT1("HPSA: performant transport, %lu commands, reply ring at %lX\n",
            Adapter->CommandCount, Adapter->ReplyRingPhysical);
    return TRUE;
}


/**
 * @brief Sends a polled command with no data or with the scratch buffer.
 */
static
BOOLEAN
HpsaPolledCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_reads_(8) const UCHAR *Lun,
    _In_ UCHAR Type,
    _In_ UCHAR Direction,
    _In_reads_(CdbLength) const UCHAR *Cdb,
    _In_ UCHAR CdbLength,
    _In_ ULONG Length,
    _Out_opt_ PULONG Transferred)
{
    PHPSA_COMMAND Command;
    KIRQL OldIrql;
    BOOLEAN Ok;
    USHORT Status = CISS_CMD_SUCCESS;

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    Command = HpsaAllocateCommand(Adapter, TRUE);
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);
    if (Command == NULL)
        return FALSE;

    HpsaInitCommand(Adapter, Command, HpsaKindPolled, Lun);
    Command->Block->CdbLength = CdbLength;
    Command->Block->TypeAttrDir = CISS_TYPE_ATTR_DIR(Type,
                                                     Type == CISS_TYPE_MESSAGE ? CISS_ATTR_HEAD_OF_QUEUE : CISS_ATTR_SIMPLE,
                                                     Direction);
    RtlCopyMemory(Command->Block->Cdb, Cdb, CdbLength);
    if (Length)
    {
        Command->Block->SgEmbedded = 1;
        Command->Block->SgTotal = 1;
        Command->Block->Sg[0].Address = Adapter->ScratchPhysical;
        Command->Block->Sg[0].Length = Length;
        Command->Block->Sg[0].Extension = CISS_SG_LAST;
        if (Direction == CISS_XFER_READ)
            RtlZeroMemory(Adapter->Scratch, Length);
    }

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    HpsaSubmit(Adapter, Command, HPSA_POLL_COMMAND_MS / 1000);
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    Ok = HpsaPollCommand(Adapter, Command, HPSA_POLL_COMMAND_MS);
    if (Ok && (Command->CompletedTag & CISS_TAG_ERROR))
    {
        Status = Command->ErrorInfo->CommandStatus;
        if (Status != CISS_CMD_DATA_UNDERRUN)
        {
            DPRINT1("HPSA: command %02X to %02X%02X%02X%02X failed: status %u, SCSI status %02X, sense %02X/%02X/%02X\n",
                    Cdb[0], Lun[3], Lun[2], Lun[1], Lun[0], Status,
                    Command->ErrorInfo->ScsiStatus, Command->ErrorInfo->SenseInfo[2] & 0xF,
                    Command->ErrorInfo->SenseInfo[12], Command->ErrorInfo->SenseInfo[13]);
            Ok = FALSE;
        }
    }
    if (Transferred)
    {
        *Transferred = Length;
        if (Status == CISS_CMD_DATA_UNDERRUN && Command->ErrorInfo->ResidualCount <= Length)
            *Transferred = Length - Command->ErrorInfo->ResidualCount;
    }

    if (Command->State == HpsaCommandDone)
    {
        KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
        HpsaFreeCommand(Adapter, Command);
        KeReleaseSpinLock(&Adapter->Lock, OldIrql);
    }
    /* else: the controller still owns it; it is reclaimed when it completes or on reset */

    return Ok;
}


/**
 * @brief Reads the logical volume list and the size of each volume.
 */
BOOLEAN
HpsaDiscoverVolumes(
    _In_ PHPSA_ADAPTER Adapter)
{
    static const UCHAR Controller[8] = { 0 };
    PCISS_REPORT_LUNS_HEADER Header;
    UCHAR Cdb[16];
    ULONG Length, Count, Index, Got;
    PHPSA_VOLUME Volume;

    RtlZeroMemory(Cdb, sizeof(Cdb));
    Cdb[0] = CISS_REPORT_LOGICAL;
    Length = sizeof(CISS_REPORT_LUNS_HEADER) + HPSA_MAX_VOLUMES * 8;
    Cdb[6] = (UCHAR)(Length >> 24);
    Cdb[7] = (UCHAR)(Length >> 16);
    Cdb[8] = (UCHAR)(Length >> 8);
    Cdb[9] = (UCHAR)Length;
    if (!HpsaPolledCommand(Adapter, Controller, CISS_TYPE_COMMAND, CISS_XFER_READ, Cdb, 12, Length, &Got))
    {
        DPRINT1("HPSA: REPORT LOGICAL LUNS failed\n");
        return FALSE;
    }

    Header = (PCISS_REPORT_LUNS_HEADER)Adapter->Scratch;
    Count = ((ULONG)Header->ListLength[0] << 24 | (ULONG)Header->ListLength[1] << 16 |
             (ULONG)Header->ListLength[2] << 8 | Header->ListLength[3]) / 8;
    if (Count > (Got - sizeof(*Header)) / 8)
        Count = (Got - sizeof(*Header)) / 8;
    if (Count > HPSA_MAX_VOLUMES)
    {
        DPRINT1("HPSA: %lu logical volumes, only %u are used\n", Count, HPSA_MAX_VOLUMES);
        Count = HPSA_MAX_VOLUMES;
    }

    RtlZeroMemory(Adapter->Volumes, sizeof(Adapter->Volumes));
    Adapter->VolumeCount = 0;
    for (Index = 0; Index < Count; Index++)
    {
        PUCHAR Entry = Adapter->Scratch + sizeof(*Header) + Index * 8;

        if (!CISS_LUN_IS_LOGICAL(Entry))
            continue;
        Volume = &Adapter->Volumes[Adapter->VolumeCount++];
        RtlCopyMemory(Volume->Address, Entry, 8);
        Volume->Present = TRUE;
    }

    /* Sizes, for the log only: the disk class asks again */
    for (Index = 0; Index < Adapter->VolumeCount; Index++)
    {
        Volume = &Adapter->Volumes[Index];
        RtlZeroMemory(Cdb, sizeof(Cdb));
        Cdb[0] = 0x9E;          /* SERVICE ACTION IN (16) */
        Cdb[1] = 0x10;          /* READ CAPACITY (16) */
        Cdb[13] = 32;
        if (HpsaPolledCommand(Adapter, Volume->Address, CISS_TYPE_COMMAND, CISS_XFER_READ, Cdb, 16, 32, NULL))
        {
            PUCHAR D = Adapter->Scratch;
            Volume->Blocks = (((ULONGLONG)D[0] << 56) | ((ULONGLONG)D[1] << 48) |
                              ((ULONGLONG)D[2] << 40) | ((ULONGLONG)D[3] << 32) |
                              ((ULONGLONG)D[4] << 24) | ((ULONGLONG)D[5] << 16) |
                              ((ULONGLONG)D[6] << 8) | D[7]) + 1;
            Volume->BlockSize = ((ULONG)D[8] << 24) | ((ULONG)D[9] << 16) | ((ULONG)D[10] << 8) | D[11];
        }
        DPRINT1("HPSA: logical volume %lu (LUN %02X%02X%02X%02X): %I64u blocks of %lu bytes, %I64u MB\n",
                Index, Volume->Address[3], Volume->Address[2], Volume->Address[1], Volume->Address[0],
                Volume->Blocks, Volume->BlockSize,
                (Volume->Blocks * Volume->BlockSize) >> 20);
    }

    DPRINT1("HPSA: %lu logical volume(s)\n", Adapter->VolumeCount);
    return TRUE;
}


/**
 * @brief Flushes the controller's write cache, polling; used when interrupts cannot be relied on.
 */
BOOLEAN
HpsaFlushCachePolled(
    _In_ PHPSA_ADAPTER Adapter)
{
    static const UCHAR Controller[8] = { 0 };
    UCHAR Cdb[12];

    RtlZeroMemory(Cdb, sizeof(Cdb));
    Cdb[0] = BMIC_WRITE;
    Cdb[6] = BMIC_CACHE_FLUSH;
    Cdb[8] = 4;
    RtlZeroMemory(Adapter->Scratch, 4);
    return HpsaPolledCommand(Adapter, Controller, CISS_TYPE_COMMAND, CISS_XFER_WRITE, Cdb, 12, 4, NULL);
}


/**
 * @brief Lays out the uncached memory, enters a transport and scans the volumes.
 */
BOOLEAN
HpsaStartController(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo)
{
    ULONG Count, ChainBytes, Size, Index, Length;
    PUCHAR Va;
    ULONG Pa;
    STOR_PHYSICAL_ADDRESS Physical;
    ULONG Active;

    Count = min(Adapter->MaxCommandsController, HPSA_MAX_COMMANDS);
    if (Adapter->DumpMode)
        Count = min(Count, 16);
    Adapter->CommandCount = Count;

    /* Chained SG blocks are only trusted on boards that say they take many entries */
    Adapter->ChainedSg = Adapter->MaxSgController > 512;
    Adapter->MaxSg = Adapter->ChainedSg ? HPSA_MAX_SG_CHAINED : HPSA_MAX_SG_PLAIN;
    ChainBytes = Adapter->ChainedSg ?
        (HPSA_MAX_SG_CHAINED - (CISS_SG_EMBEDDED - 1)) * sizeof(CISS_SG_DESCRIPTOR) : 0;
    ChainBytes = (ChainBytes + 63) & ~63;

    Size = Count * CISS_COMMAND_STRIDE +            /* command blocks */
           Count * 64 +                             /* error information */
           Count * ChainBytes +                     /* SG chain blocks */
           ((Count * sizeof(ULONGLONG) + 63) & ~63) + /* reply ring */
           HPSA_SCRATCH_SIZE;

    Va = StorPortGetUncachedExtension(Adapter, ConfigInfo, Size + PAGE_SIZE);
    if (Va == NULL)
    {
        DPRINT1("HPSA: no uncached extension of %lu bytes\n", Size);
        return FALSE;
    }
    Physical = StorPortGetPhysicalAddress(Adapter, NULL, Va, &Length);
    if (Physical.HighPart != 0 || Length < Size)
    {
        DPRINT1("HPSA: uncached extension at %I64X is not usable\n", Physical.QuadPart);
        return FALSE;
    }

    /* Align the command blocks to 128 bytes */
    Index = (CISS_COMMAND_ALIGNMENT - (Physical.LowPart & (CISS_COMMAND_ALIGNMENT - 1))) &
            (CISS_COMMAND_ALIGNMENT - 1);
    Va += Index;
    Pa = Physical.LowPart + Index;
    RtlZeroMemory(Va, Size);
    Adapter->Uncached = Va;
    Adapter->UncachedPhysical = Pa;
    Adapter->UncachedSize = Size;

    InitializeListHead(&Adapter->FreeList);
    Adapter->FreeCount = 0;
    for (Index = 0; Index < Count; Index++)
    {
        PHPSA_COMMAND Command = &Adapter->Commands[Index];

        Command->Block = (PCISS_COMMAND)(Va + Index * CISS_COMMAND_STRIDE);
        Command->BlockPhysical = Pa + Index * CISS_COMMAND_STRIDE;
        Command->State = HpsaCommandFree;
        InsertTailList(&Adapter->FreeList, &Command->Link);
        Adapter->FreeCount++;
    }
    Va += Count * CISS_COMMAND_STRIDE;
    Pa += Count * CISS_COMMAND_STRIDE;

    for (Index = 0; Index < Count; Index++)
    {
        Adapter->Commands[Index].ErrorInfo = (PCISS_ERROR_INFO)(Va + Index * 64);
        Adapter->Commands[Index].ErrorInfoPhysical = Pa + Index * 64;
    }
    Va += Count * 64;
    Pa += Count * 64;

    for (Index = 0; Index < Count && ChainBytes; Index++)
    {
        Adapter->Commands[Index].Chain = (PCISS_SG_DESCRIPTOR)(Va + Index * ChainBytes);
        Adapter->Commands[Index].ChainPhysical = Pa + Index * ChainBytes;
    }
    Va += Count * ChainBytes;
    Pa += Count * ChainBytes;

    Adapter->ReplyRing = (PULONGLONG)Va;
    Adapter->ReplyRingPhysical = Pa;
    Va += (Count * sizeof(ULONGLONG) + 63) & ~63;
    Pa += (Count * sizeof(ULONGLONG) + 63) & ~63;

    Adapter->Scratch = Va;
    Adapter->ScratchPhysical = Pa;

    HpsaBuildBlockFetch(Adapter);

    /*
     * Firmware left in performant mode by an earlier driver would post
     * replies into that driver's memory: reset it first, if it can be.
     */
    Active = HpsaReadConfig(Adapter, &Adapter->Config->TransportActive);
    if ((Active & CISS_TRANSPORT_PERFORMANT) &&
        (Adapter->MiscFirmwareSupport & CISS_FW_DOORBELL_RESET2))
    {
        DPRINT1("HPSA: controller is still in performant mode, resetting it\n");
        HpsaWrite(Adapter, CISS_REG_INTR_MASK, CISS_PERF_INTR_OFF);
        HpsaWrite(Adapter, CISS_REG_INBOUND_DOORBELL, CISS_DB_RESET2);
        HpsaStall(10000);
        if (!HpsaWaitForReady(Adapter, HPSA_READY_TIMEOUT_MS))
        {
            DPRINT1("HPSA: controller did not come back from reset\n");
            return FALSE;
        }
    }

    if (!HpsaEnterTransport(Adapter))
        return FALSE;

    if (!HpsaDiscoverVolumes(Adapter))
        return FALSE;

    return TRUE;
}
