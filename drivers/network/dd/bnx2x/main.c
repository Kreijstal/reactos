/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     NDIS 6.20 miniport: initialization, interrupt, the slow path
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * One thread manages the chip: it loads and unloads it, sends ramrods and
 * waits for them, handles the default status block (attentions, the event
 * queue) and the link, and keeps the bootcode's pulse. NDIS's Pause handler
 * unloads the chip under the same mutex. The DPC only handles the queue.
 */

#include "nic.h"
#include <stdio.h>

#define NDEBUG
#include <debug.h>

static NDIS_HANDLE Bnx2xDriverHandle;

/* LINUX COMPATIBILITY ********************************************************/

VOID
Bnx2xLog(
    _In_ BOOLEAN Error,
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Buffer[256];
    va_list Arguments;

    va_start(Arguments, Format);
    _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Arguments);
    va_end(Arguments);
    Buffer[sizeof(Buffer) - 1] = ANSI_NULL;
    UNREFERENCED_PARAMETER(Error);
    DbgPrint("%s", Buffer);
}

int
scnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list Arguments;
    int Length;

    if (size == 0)
        return 0;
    va_start(Arguments, fmt);
    Length = _vsnprintf(buf, size, fmt, Arguments);
    va_end(Arguments);
    if (Length < 0 || (size_t)Length >= size)
    {
        buf[size - 1] = ANSI_NULL;
        Length = (int)size - 1;
    }
    return Length;
}

VOID
Bnx2xSleep(
    _In_ ULONG Milliseconds)
{
    if (KeGetCurrentIrql() > PASSIVE_LEVEL)
        KeStallExecutionProcessor(Milliseconds * 1000);
    else
        NdisMSleep(Milliseconds * 1000);
}

u64
ktime_get_ns(void)
{
    return KeQueryInterruptTime() * 100;
}

u32
Bnx2xReadConfig(
    _In_ struct bnx2x *bp,
    _In_ u32 offset,
    _In_ u32 size)
{
    PBNX2X_ADAPTER Adapter = Bnx2xFromBp(bp);
    u32 Value = 0;

    NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG, offset, &Value, size);
    return Value;
}

void
Bnx2xWriteConfig(
    _In_ struct bnx2x *bp,
    _In_ u32 offset,
    _In_ u32 size,
    _In_ u32 value)
{
    PBNX2X_ADAPTER Adapter = Bnx2xFromBp(bp);

    NdisMSetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG, offset, &value, size);
}

static VOID
Bnx2xLockHardware(
    _In_ PBNX2X_ADAPTER Adapter)
{
    KeWaitForSingleObject(&Adapter->HwMutex, Executive, KernelMode, FALSE, NULL);
}

static VOID
Bnx2xUnlockHardware(
    _In_ PBNX2X_ADAPTER Adapter)
{
    KeSetEvent(&Adapter->HwMutex, IO_NO_INCREMENT, FALSE);
}

VOID
Bnx2xWakeThread(
    _In_ PBNX2X_ADAPTER Adapter)
{
    KeSetEvent(&Adapter->ThreadEvent, IO_NO_INCREMENT, FALSE);
}

/* INTERRUPT ******************************************************************/

static BOOLEAN NTAPI
Bnx2xInterrupt(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    PBNX2X_ADAPTER Adapter = MiniportInterruptContext;
    ULONG Status;

    *QueueDefaultInterruptDpc = FALSE;
    *TargetProcessors = 0;

    if (!Adapter->Bp.int_enabled)
        return Adapter->MessageInterrupts;

    /* Which status blocks interrupt. Reading it masks them. */
    Status = bnx2x_read_isr(&Adapter->Bp);
    if (Status == 0 || Status == 0xFFFFFFFF)
        return Adapter->MessageInterrupts;

    InterlockedOr(&Adapter->PendingStatus, Status);
    InterlockedIncrement(&Adapter->Interrupts);
    *QueueDefaultInterruptDpc = TRUE;
    return TRUE;
}

static VOID NTAPI
Bnx2xInterruptDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    PBNX2X_ADAPTER Adapter = MiniportInterruptContext;
    ULONG Status = InterlockedExchange(&Adapter->PendingStatus, 0);

    UNREFERENCED_PARAMETER(MiniportDpcContext);
    UNREFERENCED_PARAMETER(ReceiveThrottleParameters);
    UNREFERENCED_PARAMETER(NdisReserved2);

    /* The default status block: attentions and the event queue take long */
    if (Status & 1)
    {
        InterlockedExchange(&Adapter->SlowPathPending, TRUE);
        Bnx2xWakeThread(Adapter);
    }

    /* The queue's status block */
    if (Status & 2)
    {
        Bnx2xProcessQueues(Adapter);
        if (Adapter->Bp.int_enabled)
            bnx2x_ack_fp(&Adapter->Bp, true);
    }
}

/* MSI or MSI-X: one message, and the IGU says which status blocks */
static BOOLEAN NTAPI
Bnx2xMessageInterrupt(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ ULONG MessageId,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    UNREFERENCED_PARAMETER(MessageId);
    return Bnx2xInterrupt(MiniportInterruptContext, QueueDefaultInterruptDpc, TargetProcessors);
}

static VOID NTAPI
Bnx2xMessageInterruptDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ ULONG MessageId,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    UNREFERENCED_PARAMETER(MessageId);
    Bnx2xInterruptDpc(MiniportInterruptContext, MiniportDpcContext,
                      ReceiveThrottleParameters, NdisReserved2);
}

static BOOLEAN
Bnx2xIsMsiXEnabled(
    _In_ PBNX2X_ADAPTER Adapter)
{
    USHORT Header, Control = 0;
    UCHAR Offset = 0;
    ULONG i;

    NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
                    FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.CapabilitiesPtr),
                    &Offset, sizeof(Offset));
    for (i = 0; i < 48 && (Offset & ~3) >= PCI_COMMON_HDR_LENGTH; i++)
    {
        Offset &= ~3;
        Header = 0;
        NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
                        Offset, &Header, sizeof(Header));
        if ((UCHAR)Header == PCI_CAPABILITY_ID_MSIX)
        {
            NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
                            Offset + 2, &Control, sizeof(Control));
            return (Control & 0x8000) != 0;
        }
        Offset = (UCHAR)(Header >> 8);
    }
    return FALSE;
}

static NDIS_STATUS
Bnx2xRegisterInterrupt(
    _In_ PBNX2X_ADAPTER Adapter)
{
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS Characteristics;
    NDIS_STATUS Status;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    Characteristics.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    Characteristics.Header.Size = sizeof(Characteristics);
    Characteristics.InterruptHandler = Bnx2xInterrupt;
    Characteristics.InterruptDpcHandler = Bnx2xInterruptDpc;
    Characteristics.MessageInterruptHandler = Bnx2xMessageInterrupt;
    Characteristics.MessageInterruptDpcHandler = Bnx2xMessageInterruptDpc;
    Characteristics.MsiSupported = TRUE;
    Characteristics.MsiSyncWithAllMessages = TRUE;

    Status = NdisMRegisterInterruptEx(Adapter->MiniportHandle,
                                      Adapter,
                                      &Characteristics,
                                      &Adapter->InterruptHandle);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    Adapter->MessageInterrupts = Characteristics.InterruptType == NDIS_CONNECT_MESSAGE_BASED;
    Adapter->MsiX = Adapter->MessageInterrupts && Bnx2xIsMsiXEnabled(Adapter);
    DPRINT1("bnx2x: interrupts by %s\n",
            Adapter->MsiX ? "MSI-X" : Adapter->MessageInterrupts ? "MSI" : "line");
    return NDIS_STATUS_SUCCESS;
}

/* LINK ***********************************************************************/

static VOID
Bnx2xIndicateLink(
    _In_ PBNX2X_ADAPTER Adapter)
{
    struct link_vars *vars = &Adapter->Bp.link_vars;
    NDIS_STATUS_INDICATION Indication;
    NDIS_LINK_STATE State;
    BOOLEAN Up = Adapter->Loaded && vars->link_up;
    ULONG Speed = Up ? vars->line_speed : 0;

    if (Adapter->IndicatedOnce && Up == Adapter->IndicatedLinkUp && Speed == Adapter->IndicatedSpeed)
        return;
    Adapter->IndicatedOnce = TRUE;
    Adapter->IndicatedLinkUp = Up;
    Adapter->IndicatedSpeed = Speed;
    Adapter->LinkUp = Up;

    RtlZeroMemory(&State, sizeof(State));
    State.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    State.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    State.Header.Size = sizeof(State);
    if (Up)
    {
        DbgPrint("bnx2x: NIC Link is Up, %lu Mbps %s duplex\n",
                 Speed, vars->duplex == DUPLEX_FULL ? "full" : "half");
        State.MediaConnectState = MediaConnectStateConnected;
        State.MediaDuplexState = vars->duplex == DUPLEX_FULL ?
                                 MediaDuplexStateFull : MediaDuplexStateHalf;
        State.XmitLinkSpeed = Speed * 1000000ULL;
    }
    else
    {
        DbgPrint("bnx2x: NIC Link is Down\n");
        State.MediaConnectState = MediaConnectStateDisconnected;
        State.MediaDuplexState = MediaDuplexStateUnknown;
        State.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    }
    State.RcvLinkSpeed = State.XmitLinkSpeed;
    State.PauseFunctions = NdisPauseFunctionsSendAndReceive;

    RtlZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(Indication);
    Indication.SourceHandle = Adapter->MiniportHandle;
    Indication.StatusCode = NDIS_STATUS_LINK_STATE;
    Indication.StatusBuffer = &State;
    Indication.StatusBufferSize = sizeof(State);
    NdisMIndicateStatusEx(Adapter->MiniportHandle, &Indication);
}

/* THE CHIP *******************************************************************/

/* Applies what the protocols want to receive. Called with HwMutex held. */
static VOID
Bnx2xApplyFilter(
    _In_ PBNX2X_ADAPTER Adapter)
{
    ULONG Filter = Adapter->PacketFilter;
    int rc;

    rc = bnx2x_set_rx_mode(&Adapter->Bp,
                           (Filter & NDIS_PACKET_TYPE_PROMISCUOUS) != 0,
                           (Filter & (NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_MULTICAST)) != 0,
                           (Filter & NDIS_PACKET_TYPE_BROADCAST) != 0,
                           (Filter & NDIS_PACKET_TYPE_DIRECTED) != 0);
    if (rc)
        DPRINT1("bnx2x: setting the receive filter 0x%lx failed, %d\n", Filter, rc);
}

/* Loads the chip and starts the queue. Called with HwMutex held. */
static VOID
Bnx2xLoad(
    _In_ PBNX2X_ADAPTER Adapter)
{
    LONG Before = Adapter->Interrupts;
    int rc;

    Bnx2xPrepareRings(Adapter);
    rc = bnx2x_nic_load(&Adapter->Bp, Adapter->MessageInterrupts, Adapter->MsiX);
    if (rc)
    {
        DbgPrint("bnx2x: loading the chip failed, %d\n", rc);
        Adapter->LoadFailed = TRUE;
        return;
    }

    Adapter->Loaded = TRUE;
    /* Loading completes ramrods, which interrupt */
    Adapter->Polling = (Adapter->Interrupts == Before);
    if (Adapter->Polling)
        DbgPrint("bnx2x: no interrupt while loading, polling the device\n");
    Adapter->InterruptsSeen = Adapter->Interrupts;
    Adapter->Quiet = 0;
    Bnx2xStartDataPath(Adapter);
    InterlockedExchange(&Adapter->FilterChanged, FALSE);
    Bnx2xApplyFilter(Adapter);
    bnx2x_ack_fp(&Adapter->Bp, true);
    DbgPrint("bnx2x: the chip is loaded, queue client %u, status block %u\n",
             Adapter->Bp.fp.cl_id, Adapter->Bp.fp.igu_sb_id);
}

/* Stops the queue and unloads the chip. Called with HwMutex held. */
static VOID
Bnx2xUnload(
    _In_ PBNX2X_ADAPTER Adapter)
{
    if (!Adapter->Loaded)
        return;

    Bnx2xStopDataPath(Adapter);
    bnx2x_nic_unload(&Adapter->Bp);
    Adapter->Loaded = FALSE;
    Bnx2xFlushTransmits(Adapter, NDIS_STATUS_PAUSED);
    Bnx2xIndicateLink(Adapter);
}

/* What the thread does when woken, and at least once a second. Called with
 * HwMutex held, while the adapter runs. */
static VOID
Bnx2xWatch(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ BOOLEAN Polling)
{
    struct bnx2x *bp = &Adapter->Bp;
    ULONG64 Now;
    KIRQL OldIrql;

    if (!Adapter->Loaded)
    {
        if (!Adapter->LoadFailed)
            Bnx2xLoad(Adapter);
        if (!Adapter->Loaded)
            return;
    }

    if (InterlockedExchange(&Adapter->SlowPathPending, FALSE) || Polling)
        bnx2x_slowpath_work(bp);

    if (InterlockedExchange(&Adapter->FilterChanged, FALSE))
        Bnx2xApplyFilter(Adapter);

    Now = KeQueryInterruptTime();
    if (Now - Adapter->LastPulse >= 10000000ULL)
    {
        Adapter->LastPulse = Now;
        /* An attention or event with no interrupt for it: handling it
         * acknowledges the default status block, which arms it again */
        if (!Polling && bnx2x_dsb_pending(bp))
        {
            if (Adapter->MissedSlowPath++ == 0)
                DbgPrint("bnx2x: default status block moved without an interrupt\n");
            bnx2x_slowpath_work(bp);
        }
        bnx2x_periodic(bp);
        if (Polling)
            bnx2x_poll_link(bp);
    }

    if (Polling)
    {
        /* As the DPC would */
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Bnx2xProcessQueues(Adapter);
        KeLowerIrql(OldIrql);
    }
}

static VOID NTAPI
Bnx2xThread(
    _In_ PVOID Context)
{
    PBNX2X_ADAPTER Adapter = Context;
    struct bnx2x_fastpath *fp = &Adapter->Bp.fp;
    LARGE_INTEGER Interval;

    for (;;)
    {
        Interval.QuadPart = Adapter->Polling ? -20 * 10000LL : -1000 * 10000LL;
        KeWaitForSingleObject(&Adapter->ThreadEvent, Executive, KernelMode, FALSE, &Interval);
        if (Adapter->ThreadStop)
            break;

        Bnx2xLockHardware(Adapter);
        if (Adapter->Running)
        {
            /* Frames that were sent long ago and no interrupt: poll, as a fallback */
            if (Adapter->Interrupts != Adapter->InterruptsSeen)
            {
                Adapter->InterruptsSeen = Adapter->Interrupts;
                Adapter->Quiet = 0;
            }
            else if (!Adapter->Polling && Adapter->Loaded && fp->tx_pkt_cons != fp->tx_pkt_prod &&
                     ++Adapter->Quiet >= 3)
            {
                DbgPrint("bnx2x: no interrupts, polling the device\n");
                Adapter->Polling = TRUE;
            }
            Bnx2xWatch(Adapter, Adapter->Polling);
            Bnx2xIndicateLink(Adapter);
        }
        Bnx2xUnlockHardware(Adapter);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NDIS_STATUS
Bnx2xStartThread(
    _In_ PBNX2X_ADAPTER Adapter)
{
    HANDLE Handle;
    NTSTATUS Status;

    Status = PsCreateSystemThread(&Handle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  Bnx2xThread, Adapter);
    if (!NT_SUCCESS(Status))
        return NDIS_STATUS_RESOURCES;

    Status = ObReferenceObjectByHandle(Handle, THREAD_ALL_ACCESS, NULL, KernelMode,
                                       (PVOID *)&Adapter->Thread, NULL);
    ASSERT(NT_SUCCESS(Status));
    ZwClose(Handle);
    return NDIS_STATUS_SUCCESS;
}

/* MINIPORT *******************************************************************/

/* The firmware of the storm processors and the init tables, a file of Linux */
static NDIS_STATUS
Bnx2xReadFirmware(
    _In_ PBNX2X_ADAPTER Adapter)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\drivers\\" BNX2X_FIRMWARE_NAME);
    OBJECT_ATTRIBUTES Attributes;
    FILE_STANDARD_INFORMATION Information;
    IO_STATUS_BLOCK IoStatus;
    HANDLE File;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&File, GENERIC_READ | SYNCHRONIZE, &Attributes, &IoStatus, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("bnx2x: cannot open %wZ, 0x%lx\n", &Name, Status);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }

    Status = ZwQueryInformationFile(File, &IoStatus, &Information, sizeof(Information),
                                    FileStandardInformation);
    if (NT_SUCCESS(Status) &&
        (Information.EndOfFile.QuadPart == 0 || Information.EndOfFile.QuadPart > 4 * 1024 * 1024))
    {
        Status = STATUS_INVALID_IMAGE_FORMAT;
    }
    if (NT_SUCCESS(Status))
    {
        Adapter->FirmwareLength = Information.EndOfFile.LowPart;
        Adapter->Firmware = ExAllocatePoolWithTag(NonPagedPool, Adapter->FirmwareLength, BNX2X_TAG);
        if (Adapter->Firmware == NULL)
            Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (NT_SUCCESS(Status))
    {
        Status = ZwReadFile(File, NULL, NULL, NULL, &IoStatus, Adapter->Firmware,
                            Adapter->FirmwareLength, NULL, NULL);
        if (NT_SUCCESS(Status) && IoStatus.Information != Adapter->FirmwareLength)
            Status = STATUS_END_OF_FILE;
    }
    ZwClose(File);

    if (!NT_SUCCESS(Status))
    {
        DbgPrint("bnx2x: cannot read %wZ, 0x%lx\n", &Name, Status);
        return NDIS_STATUS_FILE_NOT_FOUND;
    }

    if (bnx2x_load_firmware(&Adapter->Bp, Adapter->Firmware, Adapter->FirmwareLength))
        return NDIS_STATUS_INVALID_DATA;
    return NDIS_STATUS_SUCCESS;
}

/* BAR 0 has the registers, BAR 2 the doorbells. BAR 4, the MSI-X table, is
 * left to the bus driver. */
static NDIS_STATUS
Bnx2xMapRegisters(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_opt_ PNDIS_RESOURCE_LIST Resources)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource;
    ULONG i, Memory = 0;

    for (i = 0; Resources != NULL && i < Resources->Count; i++)
    {
        Resource = &Resources->PartialDescriptors[i];
        if (Resource->Type != CmResourceTypeMemory)
            continue;

        if (Memory == 0)
        {
            Adapter->Registers = MmMapIoSpace(Resource->u.Memory.Start,
                                              Resource->u.Memory.Length,
                                              MmNonCached);
            Adapter->RegisterLength = Resource->u.Memory.Length;
            if (Adapter->Registers == NULL)
                return NDIS_STATUS_RESOURCES;
        }
        else if (Memory == 1)
        {
            Adapter->Doorbells = MmMapIoSpace(Resource->u.Memory.Start,
                                              Resource->u.Memory.Length,
                                              MmNonCached);
            Adapter->DoorbellLength = Resource->u.Memory.Length;
            if (Adapter->Doorbells == NULL)
                return NDIS_STATUS_RESOURCES;
        }
        Memory++;
    }

    if (Adapter->Registers == NULL || Adapter->Doorbells == NULL)
        return NDIS_STATUS_RESOURCE_CONFLICT;

    Adapter->Bp.regview = Adapter->Registers;
    Adapter->Bp.doorbells = Adapter->Doorbells;
    DPRINT1("bnx2x: registers %lu KB, doorbells %lu KB\n",
            Adapter->RegisterLength / 1024, Adapter->DoorbellLength / 1024);
    return NDIS_STATUS_SUCCESS;
}

static ULONG
Bnx2xReadInteger(
    _In_ NDIS_HANDLE Configuration,
    _In_ PCWSTR Name,
    _In_ ULONG Default,
    _In_ ULONG Minimum,
    _In_ ULONG Maximum)
{
    PNDIS_CONFIGURATION_PARAMETER Parameter;
    NDIS_STRING Keyword;
    NDIS_STATUS Status;

    NdisInitUnicodeString(&Keyword, Name);
    NdisReadConfiguration(&Status, &Parameter, Configuration, &Keyword, NdisParameterInteger);
    if (Status != NDIS_STATUS_SUCCESS || Parameter->ParameterType != NdisParameterInteger ||
        Parameter->ParameterData.IntegerData < Minimum || Parameter->ParameterData.IntegerData > Maximum)
    {
        return Default;
    }
    return Parameter->ParameterData.IntegerData;
}

/* The standard keywords of the advanced properties */
static VOID
Bnx2xReadConfiguration(
    _In_ PBNX2X_ADAPTER Adapter)
{
    static const struct
    {
        PCWSTR Name;
        ULONG Transmit;
        ULONG Receive;
    } Checksums[] =
    {
        { L"*IPChecksumOffloadIPv4", BNX2X_TX_IP4, BNX2X_RX_IP4 },
        { L"*TCPChecksumOffloadIPv4", BNX2X_TX_TCP4, BNX2X_RX_TCP4 },
        { L"*UDPChecksumOffloadIPv4", BNX2X_TX_UDP4, BNX2X_RX_UDP4 },
        { L"*TCPChecksumOffloadIPv6", BNX2X_TX_TCP6, BNX2X_RX_TCP6 },
        { L"*UDPChecksumOffloadIPv6", BNX2X_TX_UDP6, BNX2X_RX_UDP6 },
    };
    static const struct
    {
        PCWSTR Name;
        ULONG Offload;
    } LargeSends[] =
    {
        { L"*LsoV1IPv4", BNX2X_LSO1 },
        { L"*LsoV2IPv4", BNX2X_LSO2_4 },
        { L"*LsoV2IPv6", BNX2X_LSO2_6 },
    };
    NDIS_CONFIGURATION_OBJECT Object;
    NDIS_HANDLE Configuration;
    ULONG Offloads = 0, Value, i;

    Adapter->Mtu = BNX2X_MTU;
    Adapter->PriorityVlan = BNX2X_PRIORITY | BNX2X_VLAN;
    Adapter->VlanId = 0;
    Adapter->Offloads = BNX2X_ALL_OFFLOADS;

    RtlZeroMemory(&Object, sizeof(Object));
    Object.Header.Type = NDIS_OBJECT_TYPE_CONFIGURATION_OBJECT;
    Object.Header.Revision = NDIS_CONFIGURATION_OBJECT_REVISION_1;
    Object.Header.Size = NDIS_SIZEOF_CONFIGURATION_OBJECT_REVISION_1;
    Object.NdisHandle = Adapter->MiniportHandle;
    if (NdisOpenConfigurationEx(&Object, &Configuration) != NDIS_STATUS_SUCCESS)
    {
        DbgPrint("bnx2x: no configuration, the defaults are used\n");
        return;
    }

    Adapter->Mtu = Bnx2xReadInteger(Configuration, L"*JumboPacket", BNX2X_MTU + ETH_HLEN,
                                    BNX2X_MTU + ETH_HLEN, BNX2X_MAX_MTU + ETH_HLEN) - ETH_HLEN;
    Adapter->PriorityVlan = Bnx2xReadInteger(Configuration, L"*PriorityVLANTag",
                                             BNX2X_PRIORITY | BNX2X_VLAN, 0, BNX2X_PRIORITY | BNX2X_VLAN);
    Adapter->VlanId = Bnx2xReadInteger(Configuration, L"VlanID", 0, 0, 4094);
    for (i = 0; i < RTL_NUMBER_OF(Checksums); i++)
    {
        /* 0 disabled, 1 transmit, 2 receive, 3 both */
        Value = Bnx2xReadInteger(Configuration, Checksums[i].Name, 3, 0, 3);
        if (Value & 1)
            Offloads |= Checksums[i].Transmit;
        if (Value & 2)
            Offloads |= Checksums[i].Receive;
    }
    for (i = 0; i < RTL_NUMBER_OF(LargeSends); i++)
    {
        if (Bnx2xReadInteger(Configuration, LargeSends[i].Name, 1, 0, 1))
            Offloads |= LargeSends[i].Offload;
    }
    Adapter->Offloads = Offloads;
    NdisCloseConfiguration(Configuration);
}

static NDIS_STATUS
Bnx2xSetAttributes(
    _In_ PBNX2X_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES General;
    NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES Offload;
    NDIS_OFFLOAD DefaultOffloads, HardwareOffloads;
    NDIS_STATUS Status;

    RtlZeroMemory(&General, sizeof(General));
    General.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    General.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    General.Header.Size = sizeof(General);
    General.MediaType = NdisMedium802_3;
    General.PhysicalMediumType = NdisPhysicalMedium802_3;
    General.MtuSize = Adapter->Mtu;
    General.MaxXmitLinkSpeed = BNX2X_MAX_LINK_SPEED;
    General.MaxRcvLinkSpeed = BNX2X_MAX_LINK_SPEED;
    General.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    General.RcvLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    General.MediaConnectState = MediaConnectStateDisconnected;
    General.MediaDuplexState = MediaDuplexStateUnknown;
    General.LookaheadSize = Adapter->Mtu;
    General.MacOptions = Bnx2xMacOptions(Adapter);
    General.SupportedPacketFilters = BNX2X_SUPPORTED_FILTERS;
    General.MaxMulticastListSize = BNX2X_MAX_MULTICAST;
    General.MacAddressLength = ETH_ALEN;
    RtlCopyMemory(General.PermanentMacAddress, Adapter->PermanentAddress, ETH_ALEN);
    RtlCopyMemory(General.CurrentMacAddress, Adapter->CurrentAddress, ETH_ALEN);
    General.AccessType = NET_IF_ACCESS_BROADCAST;
    General.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    General.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    General.IfType = IF_TYPE_ETHERNET_CSMACD;
    General.IfConnectorPresent = TRUE;
    General.SupportedStatistics = NDIS_STATISTICS_XMIT_OK_SUPPORTED |
                                  NDIS_STATISTICS_RCV_OK_SUPPORTED |
                                  NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
                                  NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
                                  NDIS_STATISTICS_RCV_NO_BUFFER_SUPPORTED |
                                  NDIS_STATISTICS_GEN_STATISTICS_SUPPORTED;
    General.SupportedPauseFunctions = NdisPauseFunctionsSendAndReceive;
    General.SupportedOidList = (PNDIS_OID)Bnx2xSupportedOids;
    General.SupportedOidListLength = Bnx2xSupportedOidsLength;

    Status = NdisMSetMiniportAttributes(Adapter->MiniportHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&General);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    Bnx2xFillOffload(Adapter, &DefaultOffloads, Adapter->Offloads);
    Bnx2xFillOffload(Adapter, &HardwareOffloads, BNX2X_ALL_OFFLOADS);
    RtlZeroMemory(&Offload, sizeof(Offload));
    Offload.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES;
    Offload.Header.Revision = NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1;
    Offload.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1;
    Offload.DefaultOffloadConfiguration = &DefaultOffloads;
    Offload.HardwareOffloadCapabilities = &HardwareOffloads;
    return NdisMSetMiniportAttributes(Adapter->MiniportHandle,
                                      (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&Offload);
}

/* Undoes as much of Bnx2xInitializeEx as was done */
static VOID
Bnx2xDestroyAdapter(
    _In_ PBNX2X_ADAPTER Adapter)
{
    if (Adapter->Thread != NULL)
    {
        Adapter->ThreadStop = TRUE;
        Bnx2xWakeThread(Adapter);
        KeWaitForSingleObject(Adapter->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Adapter->Thread);
    }

    if (Adapter->Loaded)
    {
        Bnx2xLockHardware(Adapter);
        Bnx2xUnload(Adapter);
        Bnx2xUnlockHardware(Adapter);
    }
    if (Adapter->InterruptHandle != NULL)
        NdisMDeregisterInterruptEx(Adapter->InterruptHandle);
    bnx2x_free_firmware(&Adapter->Bp);
    if (Adapter->Firmware != NULL)
        ExFreePoolWithTag(Adapter->Firmware, BNX2X_TAG);
    Bnx2xFreeMemory(Adapter);
    if (Adapter->Doorbells != NULL)
        MmUnmapIoSpace(Adapter->Doorbells, Adapter->DoorbellLength);
    if (Adapter->Registers != NULL)
        MmUnmapIoSpace(Adapter->Registers, Adapter->RegisterLength);
    ExFreePoolWithTag(Adapter, BNX2X_TAG);
}

static NDIS_STATUS NTAPI
Bnx2xInitializeEx(
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES Registration;
    PBNX2X_ADAPTER Adapter;
    struct bnx2x *bp;
    NDIS_STATUS Status;
    int rc;

    UNREFERENCED_PARAMETER(MiniportDriverContext);

    Adapter = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Adapter), BNX2X_TAG);
    if (Adapter == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(Adapter, sizeof(*Adapter));

    Adapter->MiniportHandle = MiniportAdapterHandle;
    Adapter->Bp.context_os = Adapter;
    Adapter->Bp.ilt = &Adapter->Ilt;
    Adapter->Bp.ilt_lines = Adapter->IltLines;
    KeInitializeSpinLock(&Adapter->TxLock);
    KeInitializeSpinLock(&Adapter->RxLock);
    KeInitializeEvent(&Adapter->HwMutex, SynchronizationEvent, TRUE);
    KeInitializeEvent(&Adapter->ThreadEvent, SynchronizationEvent, FALSE);

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    Registration.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    Registration.Header.Size = sizeof(Registration);
    Registration.MiniportAdapterContext = Adapter;
    Registration.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                                  NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER |
                                  NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    Registration.InterfaceType = NdisInterfacePci;
    Status = NdisMSetMiniportAttributes(MiniportAdapterHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&Registration);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = Bnx2xMapRegisters(Adapter, MiniportInitParameters->AllocatedResources);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Bnx2xReadConfiguration(Adapter);
    Adapter->Lookahead = Adapter->Mtu;
    Adapter->Bp.mtu = (u16)Adapter->Mtu;
    Adapter->Bp.vlan_removal = Adapter->PriorityVlan != 0;
    Bnx2xSizeBuffers(Adapter);
    DbgPrint("bnx2x: MTU %lu, %lu byte buffers, 802.1p/Q %lu, VLAN ID %lu, offloads 0x%04lx\n",
             Adapter->Mtu, Adapter->BufferSize, Adapter->PriorityVlan, Adapter->VlanId, Adapter->Offloads);

    Status = Bnx2xAllocateMemory(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = Bnx2xReadFirmware(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    /* The bootcode, the chip and what a boot agent left running */
    rc = bnx2x_probe(&Adapter->Bp);
    if (rc)
    {
        DbgPrint("bnx2x: the device does not work, %d\n", rc);
        Status = NDIS_STATUS_HARD_ERRORS;
        goto Failure;
    }
    RtlCopyMemory(Adapter->PermanentAddress, Adapter->Bp.mac_addr, ETH_ALEN);
    RtlCopyMemory(Adapter->CurrentAddress, Adapter->Bp.mac_addr, ETH_ALEN);

    Status = Bnx2xSetAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    Status = Bnx2xRegisterInterrupt(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    /* The thread loads the chip once NDIS lets the adapter run */
    Status = Bnx2xStartThread(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failure;

    bp = &Adapter->Bp;
    DbgPrint("bnx2x: BCM%04x rev %c%u, %02x-%02x-%02x-%02x-%02x-%02x, bootcode %u.%u.%u\n",
             CHIP_NUM(bp),
             'A' + (int)((CHIP_REV(bp) >> 12) & 0xf),
             (unsigned)((bp->common.chip_id >> 4) & 0xff),
             Adapter->CurrentAddress[0], Adapter->CurrentAddress[1], Adapter->CurrentAddress[2],
             Adapter->CurrentAddress[3], Adapter->CurrentAddress[4], Adapter->CurrentAddress[5],
             (bp->common.bc_ver >> 16) & 0xff, (bp->common.bc_ver >> 8) & 0xff,
             bp->common.bc_ver & 0xff);
    return NDIS_STATUS_SUCCESS;

Failure:
    DbgPrint("bnx2x: initialization failed, 0x%08lx\n", Status);
    Bnx2xDestroyAdapter(Adapter);
    return Status;
}

static NDIS_STATUS NTAPI
Bnx2xPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PBNX2X_ADAPTER Adapter = MiniportAdapterContext;
    struct bnx2x_fastpath *fp = &Adapter->Bp.fp;
    ULONG i;

    UNREFERENCED_PARAMETER(PauseParameters);

    /* No new frames from now on */
    Bnx2xLockHardware(Adapter);
    Adapter->Running = FALSE;

    /* Let the device send what it has */
    for (i = 0; i < 50 && Adapter->Ready && Adapter->LinkUp &&
                (fp->tx_pkt_cons != fp->tx_pkt_prod || Adapter->TxPending.Head != NULL); i++)
    {
        Bnx2xSleep(10);
    }

    Bnx2xUnload(Adapter);
    Bnx2xFlushTransmits(Adapter, NDIS_STATUS_PAUSED);
    Adapter->LoadFailed = FALSE;
    Bnx2xUnlockHardware(Adapter);

    /* The protocols have to give all frames back */
    for (i = 1; *(volatile ULONG *)&Adapter->RxIndicated != 0; i++)
    {
        Bnx2xSleep(10);
        if (i % 500 == 0)
            DPRINT1("bnx2x: still waiting for %lu received frames\n", Adapter->RxIndicated);
    }
    return NDIS_STATUS_SUCCESS;
}

/* May be called at DISPATCH_LEVEL when the system wakes up */
static NDIS_STATUS NTAPI
Bnx2xRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    PBNX2X_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(RestartParameters);

    Adapter->Running = TRUE;
    Bnx2xWakeThread(Adapter);
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI
Bnx2xHaltEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PBNX2X_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(HaltAction);

    ASSERT(!Adapter->Running);
    Bnx2xDestroyAdapter(Adapter);
}

/* Called at any IRQL: the system goes down, or crashed */
static VOID NTAPI
Bnx2xShutdownEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    PBNX2X_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(ShutdownAction);

    Adapter->Running = FALSE;
    Adapter->Ready = FALSE;
    Adapter->Bp.int_enabled = false;
    if (Adapter->Loaded)
        bnx2x_quiesce(&Adapter->Bp);
}

static VOID NTAPI
Bnx2xDevicePnPEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(NetDevicePnPEvent);
}

static VOID NTAPI
Bnx2xUnload_(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    NdisMDeregisterMiniportDriver(Bnx2xDriverHandle);
}

NTSTATUS NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Characteristics;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Characteristics.Header.Size = sizeof(Characteristics);
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MinorNdisVersion = 20;
    Characteristics.MajorDriverVersion = 1;
    Characteristics.MinorDriverVersion = 0;
    Characteristics.InitializeHandlerEx = Bnx2xInitializeEx;
    Characteristics.HaltHandlerEx = Bnx2xHaltEx;
    Characteristics.UnloadHandler = Bnx2xUnload_;
    Characteristics.PauseHandler = Bnx2xPause;
    Characteristics.RestartHandler = Bnx2xRestart;
    Characteristics.OidRequestHandler = Bnx2xOidRequest;
    Characteristics.CancelOidRequestHandler = Bnx2xCancelOidRequest;
    Characteristics.SendNetBufferListsHandler = Bnx2xSendNetBufferLists;
    Characteristics.ReturnNetBufferListsHandler = Bnx2xReturnNetBufferLists;
    Characteristics.CancelSendHandler = Bnx2xCancelSend;
    Characteristics.DevicePnPEventNotifyHandler = Bnx2xDevicePnPEventNotify;
    Characteristics.ShutdownHandlerEx = Bnx2xShutdownEx;

    return NdisMRegisterMiniportDriver(DriverObject,
                                       RegistryPath,
                                       NULL,
                                       &Characteristics,
                                       &Bnx2xDriverHandle);
}
