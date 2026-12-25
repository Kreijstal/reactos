/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Commands, completions, SRB translation and error recovery
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Everything here that touches the command pool runs with Adapter->Lock
 * held: StartIo, the completion DPC and the timer all run at DISPATCH_LEVEL,
 * and the interrupt routine itself only masks the interrupt and queues the
 * DPC, so nothing needs the interrupt spin lock.
 */

#include "hpsa.h"

#define NDEBUG
#include <debug.h>

#define HPSA_SECONDS(s)     ((ULONGLONG)(s) * 10000000ULL)

static const UCHAR HpsaControllerLun[8] = { 0 };

ULONGLONG
HpsaNow(VOID)
{
    return KeQueryInterruptTime();
}


PHPSA_COMMAND
HpsaAllocateCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ BOOLEAN Reserved)
{
    PLIST_ENTRY Entry;

    if (IsListEmpty(&Adapter->FreeList))
        return NULL;
    if (!Reserved && Adapter->FreeCount <= HPSA_RESERVED_COMMANDS)
        return NULL;

    Entry = RemoveHeadList(&Adapter->FreeList);
    Adapter->FreeCount--;
    return CONTAINING_RECORD(Entry, HPSA_COMMAND, Link);
}


VOID
HpsaFreeCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command)
{
    Command->State = HpsaCommandFree;
    Command->Srb = NULL;
    InsertTailList(&Adapter->FreeList, &Command->Link);
    Adapter->FreeCount++;
}


VOID
HpsaInitCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ HPSA_COMMAND_KIND Kind,
    _In_reads_(8) const UCHAR *Lun)
{
    ULONG Index = (ULONG)(Command - Adapter->Commands);

    RtlZeroMemory(Command->Block, sizeof(CISS_COMMAND));
    RtlZeroMemory(Command->ErrorInfo, sizeof(CISS_ERROR_INFO));
    Command->Kind = Kind;
    Command->Srb = NULL;
    Command->TimedOut = FALSE;
    Command->CompletedTag = 0;
    Command->Sequence++;
    Command->Block->Tag = ((ULONG)Command->Sequence << 16) | (Index << 4);
    RtlCopyMemory(Command->Block->Lun, Lun, 8);
    Command->Block->ErrorInfoAddress = Command->ErrorInfoPhysical;
    Command->Block->ErrorInfoLength = sizeof(CISS_ERROR_INFO);
}


VOID
HpsaSubmit(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ ULONG TimeoutSeconds)
{
    ULONG Value = Command->BlockPhysical;

    Command->State = HpsaCommandActive;
    Command->Deadline = HpsaNow() + HPSA_SECONDS(TimeoutSeconds);
    Adapter->Outstanding++;

    if (Adapter->Performant)
    {
        /* Bit 0: performant; bits 3:1: how much of the block the controller fetches */
        Command->Bucket = Adapter->BucketForSg[Command->Block->SgEmbedded];
        Value |= 1 | (Command->Bucket << 1);
    }

    KeMemoryBarrier();
    HpsaWrite(Adapter, CISS_REG_REQUEST_PORT, Value);
}


BOOLEAN
HpsaPollCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ ULONG TimeoutMs)
{
    ULONG Step;
    KIRQL OldIrql;

    for (Step = 0; Step < TimeoutMs * 10; Step++)
    {
        KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
        HpsaDrainCompletions(Adapter);
        KeReleaseSpinLock(&Adapter->Lock, OldIrql);

        if (Command->State == HpsaCommandDone)
            return TRUE;
        StorPortStallExecution(100);
    }

    DPRINT1("HPSA: polled command %02X timed out\n", Command->Block->Cdb[0]);
    return FALSE;
}


VOID
HpsaCompleteSrb(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PVOID Srb,
    _In_ UCHAR SrbStatus)
{
    SrbSetSrbStatus(Srb, SrbStatus);
    StorPortNotification(RequestComplete, Adapter, Srb);
}


/**
 * @brief Translates a finished pass-through command into the SRB's status.
 */
static
VOID
HpsaCompleteScsi(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ ULONG Tag)
{
    PVOID Srb = Command->Srb;
    PCISS_ERROR_INFO Error = Command->ErrorInfo;
    UCHAR Status = SRB_STATUS_SUCCESS;
    ULONG Length;

    if (!(Tag & CISS_TAG_ERROR))
    {
        SrbSetScsiStatus(Srb, SCSISTAT_GOOD);
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_SUCCESS);
        return;
    }

    switch (Error->CommandStatus)
    {
        case CISS_CMD_SUCCESS:
            break;

        case CISS_CMD_TARGET_STATUS:
            SrbSetScsiStatus(Srb, Error->ScsiStatus);
            if (Error->ScsiStatus == SCSISTAT_CHECK_CONDITION)
            {
                PVOID Sense = SrbGetSenseInfoBuffer(Srb);
                UCHAR SenseLength = SrbGetSenseInfoBufferLength(Srb);
                ULONG Copy = min(min(Error->SenseLength, CISS_SENSE_BYTES), SenseLength);

                Status = SRB_STATUS_ERROR;
                if (Sense != NULL && Copy != 0)
                {
                    RtlCopyMemory(Sense, Error->SenseInfo, Copy);
                    SrbSetSenseInfoBufferLength(Srb, (UCHAR)Copy);
                    Status |= SRB_STATUS_AUTOSENSE_VALID;
                }

                /* REPORTED LUNS DATA HAS CHANGED: volumes were added or removed */
                if ((Error->SenseInfo[2] & 0xF) == SCSI_SENSE_UNIT_ATTENTION &&
                    Error->SenseInfo[12] == 0x3F && Error->SenseInfo[13] == 0x0E)
                {
                    Adapter->RescanNeeded = TRUE;
                }
            }
            else if (Error->ScsiStatus == SCSISTAT_BUSY ||
                     Error->ScsiStatus == SCSISTAT_QUEUE_FULL)
            {
                Status = SRB_STATUS_BUSY;
            }
            else
            {
                Status = SRB_STATUS_ERROR;
            }
            break;

        case CISS_CMD_DATA_UNDERRUN:
            Length = SrbGetDataTransferLength(Srb);
            if (Error->ResidualCount <= Length)
                SrbSetDataTransferLength(Srb, Length - Error->ResidualCount);
            Status = SRB_STATUS_DATA_OVERRUN;
            break;

        case CISS_CMD_DATA_OVERRUN:
            Status = SRB_STATUS_DATA_OVERRUN;
            break;

        case CISS_CMD_INVALID:
            DPRINT1("HPSA: controller rejected CDB %02X to LUN %u (byte %u)\n",
                    Command->Block->Cdb[0], Command->Lun, Error->MoreInfo[3]);
            Status = SRB_STATUS_INVALID_REQUEST;
            break;

        case CISS_CMD_ABORTED:
        case CISS_CMD_UNSOLICITED_ABORT:
        case CISS_CMD_ABORT_FAILED:
            Status = SRB_STATUS_BUS_RESET;
            break;

        default:
            DPRINT1("HPSA: CDB %02X to LUN %u failed, command status %u\n",
                    Command->Block->Cdb[0], Command->Lun, Error->CommandStatus);
            Status = SRB_STATUS_ERROR;
            break;
    }

    HpsaCompleteSrb(Adapter, Srb, Status);
}


/**
 * @brief The controller acknowledged a reset message: commands it aborted are given back.
 */
static
VOID
HpsaResetFinished(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Reset,
    _In_ ULONG Tag)
{
    ULONG Index;
    UCHAR Lun = Reset->Lun;

    if ((Tag & CISS_TAG_ERROR) && Reset->ErrorInfo->CommandStatus != CISS_CMD_SUCCESS)
    {
        DPRINT1("HPSA: reset of LUN %u failed (status %u)\n", Lun, Reset->ErrorInfo->CommandStatus);
        if (Reset->Srb)
            HpsaCompleteSrb(Adapter, Reset->Srb, SRB_STATUS_ERROR);
        Adapter->ControllerResetNeeded = TRUE;
        return;
    }

    DPRINT1("HPSA: LUN %u reset\n", Lun);
    if (Lun < HPSA_MAX_VOLUMES)
        Adapter->Volumes[Lun].ResetPending = FALSE;

    /*
     * After a LUN reset the controller no longer works on that LUN's commands.
     * Firmware that does not report them back aborted would leave them
     * hanging: give their SRBs back for a retry, and keep the slots until
     * a completion (or a controller reset) shows up for them.
     */
    for (Index = 0; Index < Adapter->CommandCount; Index++)
    {
        PHPSA_COMMAND Command = &Adapter->Commands[Index];

        if (Command->State == HpsaCommandActive && Command->Kind == HpsaKindScsi &&
            Command->Lun == Lun && Command->TimedOut)
        {
            HpsaCompleteSrb(Adapter, Command->Srb, SRB_STATUS_BUS_RESET);
            Command->Srb = NULL;
            Command->Kind = HpsaKindOrphan;
        }
    }

    if (Reset->Srb)
        HpsaCompleteSrb(Adapter, Reset->Srb, SRB_STATUS_SUCCESS);
}


/**
 * @brief Takes in the result of an asynchronous REPORT LOGICAL LUNS.
 *
 * Volumes keep their LUN; a new one takes the first free LUN.
 */
static
VOID
HpsaRescanFinished(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ ULONG Tag)
{
    PCISS_REPORT_LUNS_HEADER Header = (PCISS_REPORT_LUNS_HEADER)Adapter->Scratch;
    BOOLEAN Seen[HPSA_MAX_VOLUMES] = { 0 };
    BOOLEAN Changed = FALSE;
    ULONG Count, Index, Slot;

    Adapter->RescanActive = FALSE;
    if ((Tag & CISS_TAG_ERROR) && Command->ErrorInfo->CommandStatus != CISS_CMD_DATA_UNDERRUN)
    {
        DPRINT1("HPSA: volume rescan failed (status %u)\n", Command->ErrorInfo->CommandStatus);
        return;
    }

    Count = ((ULONG)Header->ListLength[0] << 24 | (ULONG)Header->ListLength[1] << 16 |
             (ULONG)Header->ListLength[2] << 8 | Header->ListLength[3]) / 8;
    Count = min(Count, HPSA_MAX_VOLUMES);

    for (Index = 0; Index < Count; Index++)
    {
        PUCHAR Entry = Adapter->Scratch + sizeof(*Header) + Index * 8;

        if (!CISS_LUN_IS_LOGICAL(Entry))
            continue;
        for (Slot = 0; Slot < HPSA_MAX_VOLUMES; Slot++)
        {
            if (Adapter->Volumes[Slot].Present &&
                RtlEqualMemory(Adapter->Volumes[Slot].Address, Entry, 8))
            {
                Seen[Slot] = TRUE;
                break;
            }
        }
        if (Slot < HPSA_MAX_VOLUMES)
            continue;
        for (Slot = 0; Slot < HPSA_MAX_VOLUMES; Slot++)
        {
            if (!Adapter->Volumes[Slot].Present)
            {
                RtlZeroMemory(&Adapter->Volumes[Slot], sizeof(HPSA_VOLUME));
                RtlCopyMemory(Adapter->Volumes[Slot].Address, Entry, 8);
                Adapter->Volumes[Slot].Present = TRUE;
                Seen[Slot] = TRUE;
                Changed = TRUE;
                DPRINT1("HPSA: new logical volume at LUN %lu\n", Slot);
                break;
            }
        }
    }

    for (Slot = 0; Slot < HPSA_MAX_VOLUMES; Slot++)
    {
        if (Adapter->Volumes[Slot].Present && !Seen[Slot])
        {
            Adapter->Volumes[Slot].Present = FALSE;
            Changed = TRUE;
            DPRINT1("HPSA: logical volume at LUN %lu is gone\n", Slot);
        }
    }

    Adapter->VolumeCount = 0;
    for (Slot = 0; Slot < HPSA_MAX_VOLUMES; Slot++)
    {
        if (Adapter->Volumes[Slot].Present)
            Adapter->VolumeCount = Slot + 1;
    }

    if (Changed)
        StorPortNotification(BusChangeDetected, Adapter, 0);
}


static
VOID
HpsaProcessTag(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ ULONG Tag)
{
    ULONG Index = (Tag >> 4) & 0xFFF;
    PHPSA_COMMAND Command;

    if (Index >= Adapter->CommandCount)
    {
        DPRINT1("HPSA: completion with bad tag %08lX\n", Tag);
        return;
    }

    Command = &Adapter->Commands[Index];
    if (Command->State != HpsaCommandActive || Command->Sequence != (USHORT)(Tag >> 16))
    {
        DPRINT1("HPSA: stale completion, tag %08lX (slot state %u)\n", Tag, Command->State);
        return;
    }

    Adapter->Outstanding--;

    switch (Command->Kind)
    {
        case HpsaKindPolled:
            Command->CompletedTag = Tag;
            Command->State = HpsaCommandDone;
            return;

        case HpsaKindScsi:
            HpsaCompleteScsi(Adapter, Command, Tag);
            break;

        case HpsaKindFlush:
            if ((Tag & CISS_TAG_ERROR) && Command->ErrorInfo->CommandStatus != CISS_CMD_SUCCESS)
            {
                DPRINT1("HPSA: cache flush failed (status %u)\n", Command->ErrorInfo->CommandStatus);
                HpsaCompleteSrb(Adapter, Command->Srb, SRB_STATUS_ERROR);
            }
            else
            {
                HpsaCompleteSrb(Adapter, Command->Srb, SRB_STATUS_SUCCESS);
            }
            break;

        case HpsaKindReset:
            HpsaResetFinished(Adapter, Command, Tag);
            break;

        case HpsaKindRescan:
            HpsaRescanFinished(Adapter, Command, Tag);
            break;

        case HpsaKindOrphan:
            break;
    }

    HpsaFreeCommand(Adapter, Command);
}


ULONG
HpsaDrainCompletions(
    _In_ PHPSA_ADAPTER Adapter)
{
    ULONG Count = 0;

    if (Adapter->Registers == NULL || Adapter->State == HpsaAdapterResetting)
        return 0;

    if (Adapter->Performant)
    {
        /* Clear the doorbell first: a reply posted after this sets it again */
        HpsaWrite(Adapter, CISS_REG_OUTDB_CLEAR, CISS_OUTDB_PERF_BIT);
        (VOID)HpsaRead(Adapter, CISS_REG_OUTDB_STATUS);

        for (;;)
        {
            ULONGLONG Entry = *(volatile ULONGLONG *)&Adapter->ReplyRing[Adapter->ReplyIndex];

            if ((ULONG)(Entry & CISS_TAG_CYCLE) != Adapter->ReplyCycle)
                break;
            KeMemoryBarrier();
            if (++Adapter->ReplyIndex == Adapter->CommandCount)
            {
                Adapter->ReplyIndex = 0;
                Adapter->ReplyCycle ^= 1;
            }
            HpsaProcessTag(Adapter, (ULONG)Entry);
            Count++;
        }
    }
    else
    {
        for (;;)
        {
            ULONG Tag = HpsaRead(Adapter, CISS_REG_REPLY_PORT);

            if (Tag == CISS_FIFO_EMPTY)
                break;
            HpsaProcessTag(Adapter, Tag);
            Count++;
        }
    }

    return Count;
}


/**
 * @brief Fills the command's SG entries from the SRB, chaining past the embedded ones.
 */
static
BOOLEAN
HpsaBuildSg(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ PVOID Srb)
{
    ULONG Length = SrbGetDataTransferLength(Srb);
    PSTOR_SCATTER_GATHER_LIST List;
    PCISS_COMMAND Block = Command->Block;
    PCISS_SG_DESCRIPTOR Desc = NULL;
    ULONG Count, Index;
    BOOLEAN Chained;
    PUCHAR Va = NULL;

    if (Length == 0)
        return TRUE;

    List = StorPortGetScatterGatherList(Adapter, Srb);
    if (List != NULL)
    {
        Count = List->NumberOfElements;
    }
    else
    {
        /* No list (a request the port built from a nonpaged buffer): walk the buffer */
        Va = SrbGetDataBuffer(Srb);
        if (Va == NULL)
            return FALSE;
        Count = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Va, Length);
    }

    if (Count == 0 || Count > Adapter->MaxSg)
    {
        DPRINT1("HPSA: %lu SG elements for %lu bytes, %lu allowed\n", Count, Length, Adapter->MaxSg);
        return FALSE;
    }

    Chained = Count > CISS_SG_EMBEDDED;
    for (Index = 0; Index < Count; Index++)
    {
        ULONGLONG Address;
        ULONG Size;

        if (List != NULL)
        {
            Address = List->List[Index].PhysicalAddress.QuadPart;
            Size = List->List[Index].Length;
        }
        else
        {
            STOR_PHYSICAL_ADDRESS Pa = StorPortGetPhysicalAddress(Adapter, Srb, Va, &Size);
            Address = Pa.QuadPart;
            Size = min(Size, Length);
            Va += Size;
            Length -= Size;
        }

        Desc = (Chained && Index >= CISS_SG_EMBEDDED - 1) ?
               &Command->Chain[Index - (CISS_SG_EMBEDDED - 1)] : &Block->Sg[Index];
        Desc->Address = Address;
        Desc->Length = Size;
        Desc->Extension = 0;
    }
    Desc->Extension = CISS_SG_LAST;

    if (Chained)
    {
        PCISS_SG_DESCRIPTOR Link = &Block->Sg[CISS_SG_EMBEDDED - 1];

        Link->Address = Command->ChainPhysical;
        Link->Length = (Count - (CISS_SG_EMBEDDED - 1)) * sizeof(CISS_SG_DESCRIPTOR);
        Link->Extension = CISS_SG_CHAIN;
        Block->SgEmbedded = CISS_SG_EMBEDDED;
        Block->SgTotal = (USHORT)(Count + 1);
    }
    else
    {
        Block->SgEmbedded = (UCHAR)Count;
        Block->SgTotal = (USHORT)Count;
    }

    return TRUE;
}


/**
 * @brief Sends a BMIC cache flush to the controller; the SRB completes with it.
 */
static
BOOLEAN
HpsaStartFlush(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PVOID Srb)
{
    PHPSA_COMMAND Command = HpsaAllocateCommand(Adapter, TRUE);
    PCISS_COMMAND Block;

    if (Command == NULL)
    {
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_BUSY);
        return TRUE;
    }

    HpsaInitCommand(Adapter, Command, HpsaKindFlush, HpsaControllerLun);
    Block = Command->Block;
    Block->CdbLength = 12;
    Block->TypeAttrDir = CISS_TYPE_ATTR_DIR(CISS_TYPE_COMMAND, CISS_ATTR_SIMPLE, CISS_XFER_WRITE);
    Block->Cdb[0] = BMIC_WRITE;
    Block->Cdb[6] = BMIC_CACHE_FLUSH;
    Block->Cdb[8] = 4;
    /* The flush carries 4 zero bytes; the error info block has room for them */
    Command->ErrorInfo->SenseInfo[0] = 0;
    Block->SgEmbedded = 1;
    Block->SgTotal = 1;
    Block->Sg[0].Address = Command->ErrorInfoPhysical + FIELD_OFFSET(CISS_ERROR_INFO, SenseInfo);
    Block->Sg[0].Length = 4;
    Block->Sg[0].Extension = CISS_SG_LAST;
    Command->Srb = Srb;
    Command->Lun = 0xFF;
    HpsaSubmit(Adapter, Command, HPSA_DEFAULT_SRB_TIMEOUT_S);
    return TRUE;
}


/**
 * @brief Sends a reset message for one volume; Srb (if any) completes with it.
 */
BOOLEAN
HpsaStartLunReset(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ UCHAR Lun,
    _In_opt_ PVOID Srb)
{
    PHPSA_COMMAND Command;
    PCISS_COMMAND Block;

    if (Lun >= HPSA_MAX_VOLUMES || !Adapter->Volumes[Lun].Present)
        return FALSE;

    Command = HpsaAllocateCommand(Adapter, TRUE);
    if (Command == NULL)
        return FALSE;

    DPRINT1("HPSA: resetting LUN %u\n", Lun);
    HpsaInitCommand(Adapter, Command, HpsaKindReset, Adapter->Volumes[Lun].Address);
    Block = Command->Block;
    Block->CdbLength = 16;
    Block->TypeAttrDir = CISS_TYPE_ATTR_DIR(CISS_TYPE_MESSAGE, CISS_ATTR_SIMPLE, CISS_XFER_NONE);
    Block->Cdb[0] = CISS_MSG_RESET;
    Block->Cdb[1] = CISS_RESET_LUN;
    Command->Srb = Srb;
    Command->Lun = Lun;
    Adapter->Volumes[Lun].ResetPending = TRUE;
    HpsaSubmit(Adapter, Command, HPSA_RESET_MESSAGE_TIMEOUT_S);
    return TRUE;
}


static
VOID
HpsaReportLuns(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PVOID Srb)
{
    PUCHAR Buffer = SrbGetDataBuffer(Srb);
    ULONG Allocation = SrbGetDataTransferLength(Srb);
    UCHAR Data[8 + HPSA_MAX_VOLUMES * 8];
    ULONG Length = 8, Lun;

    RtlZeroMemory(Data, sizeof(Data));
    for (Lun = 0; Lun < HPSA_MAX_VOLUMES; Lun++)
    {
        if (!Adapter->Volumes[Lun].Present)
            continue;
        Data[Length + 1] = (UCHAR)Lun;      /* peripheral device addressing */
        Length += 8;
    }
    Data[2] = (UCHAR)((Length - 8) >> 8);
    Data[3] = (UCHAR)(Length - 8);

    if (Buffer == NULL)
    {
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_INVALID_REQUEST);
        return;
    }
    Length = min(Length, Allocation);
    RtlCopyMemory(Buffer, Data, Length);
    SrbSetDataTransferLength(Srb, Length);
    HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_SUCCESS);
}


static
BOOLEAN
HpsaStartScsi(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PVOID Srb)
{
    UCHAR PathId, TargetId, Lun;
    PCDB Cdb = SrbGetCdb(Srb);
    ULONG CdbLength = SrbGetCdbLength(Srb);
    ULONG Flags = SrbGetSrbFlags(Srb);
    ULONG Timeout;
    PHPSA_COMMAND Command;
    PCISS_COMMAND Block;
    UCHAR Direction;

    SrbGetPathTargetLun(Srb, &PathId, &TargetId, &Lun);
    if (PathId != 0 || TargetId != 0 || Lun >= HPSA_MAX_VOLUMES ||
        !Adapter->Volumes[Lun].Present)
    {
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_NO_DEVICE);
        return TRUE;
    }

    if (Cdb == NULL || CdbLength == 0 || CdbLength > 16)
    {
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_INVALID_REQUEST);
        return TRUE;
    }

    switch (Cdb->AsByte[0])
    {
        case SCSIOP_REPORT_LUNS:
            /* Volumes are LUNs of this driver's making: the controller knows other numbers */
            HpsaReportLuns(Adapter, Srb);
            return TRUE;

        case SCSIOP_SYNCHRONIZE_CACHE:
        case SCSIOP_SYNCHRONIZE_CACHE16:
            /* The cache that matters is the controller's */
            return HpsaStartFlush(Adapter, Srb);
    }

    Command = HpsaAllocateCommand(Adapter, FALSE);
    if (Command == NULL)
    {
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_BUSY);
        return TRUE;
    }

    HpsaInitCommand(Adapter, Command, HpsaKindScsi, Adapter->Volumes[Lun].Address);
    Block = Command->Block;

    if ((Flags & SRB_FLAGS_UNSPECIFIED_DIRECTION) == SRB_FLAGS_DATA_IN)
        Direction = CISS_XFER_READ;
    else if ((Flags & SRB_FLAGS_UNSPECIFIED_DIRECTION) == SRB_FLAGS_DATA_OUT)
        Direction = CISS_XFER_WRITE;
    else if (SrbGetDataTransferLength(Srb) != 0)
        Direction = CISS_XFER_READ;
    else
        Direction = CISS_XFER_NONE;

    if (Direction == CISS_XFER_NONE)
        SrbSetDataTransferLength(Srb, 0);

    Block->CdbLength = (UCHAR)CdbLength;
    Block->TypeAttrDir = CISS_TYPE_ATTR_DIR(CISS_TYPE_COMMAND, CISS_ATTR_SIMPLE, Direction);
    RtlCopyMemory(Block->Cdb, Cdb, CdbLength);

    if (!HpsaBuildSg(Adapter, Command, Srb))
    {
        HpsaFreeCommand(Adapter, Command);
        HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_INVALID_REQUEST);
        return TRUE;
    }

    Timeout = SrbGetTimeOutValue(Srb);
    if (Timeout == 0)
        Timeout = HPSA_DEFAULT_SRB_TIMEOUT_S;

    Command->Srb = Srb;
    Command->Lun = Lun;
    HpsaSubmit(Adapter, Command, Timeout);
    return TRUE;
}


BOOLEAN
HpsaStartSrb(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PSCSI_REQUEST_BLOCK Srb)
{
    ULONG Function = SrbGetSrbFunction(Srb);
    UCHAR PathId, TargetId, Lun;
    PSRBEX_DATA_PNP Pnp;
    PSRBEX_DATA_POWER Power;

    if (Adapter->State != HpsaAdapterRunning)
    {
        HpsaCompleteSrb(Adapter, Srb,
                        Adapter->State == HpsaAdapterResetting ? SRB_STATUS_BUSY : SRB_STATUS_ERROR);
        return TRUE;
    }

    switch (Function)
    {
        case SRB_FUNCTION_EXECUTE_SCSI:
            return HpsaStartScsi(Adapter, Srb);

        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
            if (Function == SRB_FUNCTION_SHUTDOWN)
                DPRINT1("HPSA: shutdown, flushing the controller cache\n");
            return HpsaStartFlush(Adapter, Srb);

        case SRB_FUNCTION_RESET_LOGICAL_UNIT:
        case SRB_FUNCTION_RESET_DEVICE:
            SrbGetPathTargetLun(Srb, &PathId, &TargetId, &Lun);
            if (!HpsaStartLunReset(Adapter, Lun, Srb))
                HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_NO_DEVICE);
            return TRUE;

        case SRB_FUNCTION_RESET_BUS:
            for (Lun = 0; Lun < HPSA_MAX_VOLUMES; Lun++)
            {
                if (Adapter->Volumes[Lun].Present && !Adapter->Volumes[Lun].ResetPending)
                    HpsaStartLunReset(Adapter, Lun, NULL);
            }
            HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_SUCCESS);
            return TRUE;

        case SRB_FUNCTION_POWER:
            Power = (PSRBEX_DATA_POWER)SrbGetSrbExDataByType((PSTORAGE_REQUEST_BLOCK)Srb,
                                                             SrbExDataTypePower);
            if (Power != NULL && (Power->SrbPowerFlags & SRB_POWER_FLAGS_ADAPTER_REQUEST) &&
                Power->DevicePowerState > StorPowerDeviceD0)
            {
                /* Going to sleep: what the cache holds must reach the disks */
                return HpsaStartFlush(Adapter, Srb);
            }
            HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_SUCCESS);
            return TRUE;

        case SRB_FUNCTION_PNP:
            Pnp = (PSRBEX_DATA_PNP)SrbGetSrbExDataByType((PSTORAGE_REQUEST_BLOCK)Srb,
                                                         SrbExDataTypePnP);
            if (Pnp != NULL && (Pnp->SrbPnPFlags & SRB_PNP_FLAGS_ADAPTER_REQUEST) &&
                (Pnp->PnPAction == StorRemoveDevice || Pnp->PnPAction == StorStopDevice ||
                 Pnp->PnPAction == StorSurpriseRemoval))
            {
                HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_SUCCESS);
            }
            else
            {
                HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_INVALID_REQUEST);
            }
            return TRUE;

        case SRB_FUNCTION_ABORT_COMMAND:
            /* No per-command abort: a timed out command gets its LUN reset */
            HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_ABORT_FAILED);
            return TRUE;

        default:
            HpsaCompleteSrb(Adapter, Srb, SRB_STATUS_INVALID_REQUEST);
            return TRUE;
    }
}


/**
 * @brief Completes every SRB the controller holds and returns all slots.
 *
 * Only once the controller can no longer DMA for them: after a reset or stop.
 */
VOID
HpsaFailOutstanding(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ UCHAR SrbStatus)
{
    ULONG Index;

    InitializeListHead(&Adapter->FreeList);
    Adapter->FreeCount = 0;
    for (Index = 0; Index < Adapter->CommandCount; Index++)
    {
        PHPSA_COMMAND Command = &Adapter->Commands[Index];

        if (Command->State == HpsaCommandActive)
        {
            if (Command->Kind == HpsaKindPolled)
            {
                Command->CompletedTag = CISS_TAG_ERROR;
                Command->ErrorInfo->CommandStatus = CISS_CMD_ABORTED;
                Command->State = HpsaCommandDone;
                continue;
            }
            if (Command->Srb != NULL)
                HpsaCompleteSrb(Adapter, Command->Srb, SrbStatus);
        }
        if (Command->State == HpsaCommandDone)
            continue;   /* its poller frees it */
        Command->Srb = NULL;
        Command->State = HpsaCommandFree;
        InsertTailList(&Adapter->FreeList, &Command->Link);
        Adapter->FreeCount++;
    }
    Adapter->Outstanding = 0;
    Adapter->RescanActive = FALSE;
    for (Index = 0; Index < HPSA_MAX_VOLUMES; Index++)
        Adapter->Volumes[Index].ResetPending = FALSE;
}


static
VOID
HpsaStartControllerReset(
    _In_ PHPSA_ADAPTER Adapter)
{
    Adapter->ControllerResetNeeded = FALSE;

    if (!(Adapter->MiscFirmwareSupport & CISS_FW_DOORBELL_RESET2))
    {
        DPRINT1("HPSA: controller does not answer and cannot be reset; failing its I/O\n");
        HpsaSetInterruptMask(Adapter, FALSE);
        Adapter->State = HpsaAdapterFailed;
        HpsaFailOutstanding(Adapter, SRB_STATUS_ERROR);
        return;
    }

    DPRINT1("HPSA: resetting the controller (%lu outstanding)\n", Adapter->Outstanding);
    Adapter->ControllerResets++;
    HpsaSetInterruptMask(Adapter, FALSE);
    HpsaWrite(Adapter, CISS_REG_INBOUND_DOORBELL, CISS_DB_RESET2);
    Adapter->State = HpsaAdapterResetting;
    Adapter->ResetStep = HpsaResetSettle;
    /* The board must be left alone for a while after the doorbell */
    Adapter->ResetDeadline = HpsaNow() + HPSA_SECONDS(10);
}


static
VOID
HpsaContinueControllerReset(
    _In_ PHPSA_ADAPTER Adapter)
{
    ULONGLONG Now = HpsaNow();

    if (Adapter->ResetStep == HpsaResetSettle)
    {
        if (Now < Adapter->ResetDeadline)
            return;
        Adapter->ResetStep = HpsaResetWaitReady;
        Adapter->ResetDeadline = Now + HPSA_SECONDS(HPSA_READY_TIMEOUT_MS / 1000);
    }

    if (HpsaRead(Adapter, CISS_REG_SCRATCHPAD) != CISS_FIRMWARE_READY)
    {
        if (Now >= Adapter->ResetDeadline)
        {
            DPRINT1("HPSA: controller did not come back from reset\n");
            Adapter->State = HpsaAdapterFailed;
            Adapter->ResetStep = HpsaResetIdle;
            HpsaFailOutstanding(Adapter, SRB_STATUS_ERROR);
        }
        return;
    }

    /* The controller dropped everything: give the SRBs back for a retry */
    Adapter->ResetStep = HpsaResetIdle;
    HpsaFailOutstanding(Adapter, SRB_STATUS_BUS_RESET);
    if (!HpsaEnterTransport(Adapter))
    {
        DPRINT1("HPSA: controller came back but refused the transport\n");
        Adapter->State = HpsaAdapterFailed;
        return;
    }
    Adapter->State = HpsaAdapterRunning;
    Adapter->RescanNeeded = TRUE;
    HpsaSetInterruptMask(Adapter, TRUE);
    DPRINT1("HPSA: controller reset complete\n");
}


static
VOID
HpsaStartRescan(
    _In_ PHPSA_ADAPTER Adapter)
{
    PHPSA_COMMAND Command = HpsaAllocateCommand(Adapter, TRUE);
    PCISS_COMMAND Block;
    ULONG Length = sizeof(CISS_REPORT_LUNS_HEADER) + HPSA_MAX_VOLUMES * 8;

    if (Command == NULL)
        return;

    Adapter->RescanNeeded = FALSE;
    Adapter->RescanActive = TRUE;
    HpsaInitCommand(Adapter, Command, HpsaKindRescan, HpsaControllerLun);
    Block = Command->Block;
    Block->CdbLength = 12;
    Block->TypeAttrDir = CISS_TYPE_ATTR_DIR(CISS_TYPE_COMMAND, CISS_ATTR_SIMPLE, CISS_XFER_READ);
    Block->Cdb[0] = CISS_REPORT_LOGICAL;
    Block->Cdb[8] = (UCHAR)(Length >> 8);
    Block->Cdb[9] = (UCHAR)Length;
    Block->SgEmbedded = 1;
    Block->SgTotal = 1;
    Block->Sg[0].Address = Adapter->ScratchPhysical;
    Block->Sg[0].Length = Length;
    Block->Sg[0].Extension = CISS_SG_LAST;
    RtlZeroMemory(Adapter->Scratch, Length);
    HpsaSubmit(Adapter, Command, HPSA_DEFAULT_SRB_TIMEOUT_S);
}


/**
 * @brief Timer work: command timeouts, reset escalation, heartbeat, rescans.
 */
VOID
HpsaCheckTimeouts(
    _In_ PHPSA_ADAPTER Adapter)
{
    ULONGLONG Now = HpsaNow();
    ULONG Index, Heartbeat;

    if (Adapter->State == HpsaAdapterResetting)
    {
        HpsaContinueControllerReset(Adapter);
        return;
    }
    if (Adapter->State != HpsaAdapterRunning)
        return;

    for (Index = 0; Index < Adapter->CommandCount; Index++)
    {
        PHPSA_COMMAND Command = &Adapter->Commands[Index];

        if (Command->State != HpsaCommandActive || Command->Kind == HpsaKindPolled ||
            Command->Kind == HpsaKindOrphan || Now < Command->Deadline || Command->TimedOut)
        {
            continue;
        }

        Command->TimedOut = TRUE;
        Adapter->Timeouts++;
        DPRINT1("HPSA: command %02X (kind %u) to LUN %u timed out\n",
                Command->Block->Cdb[0], Command->Kind, Command->Lun);

        if (Command->Kind == HpsaKindScsi && Command->Lun < HPSA_MAX_VOLUMES)
        {
            if (Adapter->Volumes[Command->Lun].ResetPending)
                continue;
            if (HpsaStartLunReset(Adapter, Command->Lun, NULL))
                continue;
        }

        /* A reset message, a flush or a rescan that does not come back: the controller is stuck */
        Adapter->ControllerResetNeeded = TRUE;
    }

    /* Firmware that stopped counting its heartbeat for a minute has locked up */
    Heartbeat = HpsaReadConfig(Adapter, &Adapter->Config->Heartbeat);
    if (Heartbeat != Adapter->LastHeartbeat || Adapter->Outstanding == 0)
    {
        Adapter->LastHeartbeat = Heartbeat;
        Adapter->HeartbeatChanged = Now;
    }
    else if (Now - Adapter->HeartbeatChanged > HPSA_SECONDS(60))
    {
        DPRINT1("HPSA: controller heartbeat stopped at %lu\n", Heartbeat);
        Adapter->HeartbeatChanged = Now;
        Adapter->ControllerResetNeeded = TRUE;
    }

    if (Adapter->ControllerResetNeeded)
    {
        HpsaStartControllerReset(Adapter);
        return;
    }

    if (Adapter->RescanNeeded && !Adapter->RescanActive)
        HpsaStartRescan(Adapter);
}
