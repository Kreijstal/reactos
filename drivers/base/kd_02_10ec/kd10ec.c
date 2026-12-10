/*
 * PROJECT:     ReactOS Realtek KDNET Extension
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     KDNET extensibility module for the RTL8168/8111 family
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * The chip support is drivers/network/dd/rtl8168, built with RTL8168_EARLY:
 * the same reset, PHY and ring code the NDIS miniport uses, minus NDIS.  This
 * file only adapts it to the KDNET extensibility interface.
 *
 * The module runs with every other processor frozen and interrupts disabled,
 * so it takes no locks and never waits unboundedly.  It has exactly one export
 * and no imports: everything it calls comes from the import table.
 */

#include "nic.h"
#include <kdnetrosctl.h>

PKDNET_EXTENSIBILITY_IMPORTS KdNetExtensibilityImports;

#define KD10EC_DMA_ALIGNMENT    256
#define KD10EC_LINK_WAIT_MS     6000
#define KD10EC_TX_TIMEOUT_US    100000
#define KD10EC_POLL_US          10

typedef struct _KD10EC_ADAPTER
{
    RTL_ADAPTER Rtl;
    PKDNET_SHARED_DATA Shared;

    /* R_IS is write-1-to-clear and nothing else in a polled transport ever
     * consumes it.  Latch is everything ever seen (acknowledging destroys
     * it), RxOverflows the receive-overflow recoveries, RxReenables the subset
     * that also had to put RXENB back. */
    ULONG IntrLatch;
    ULONG RxOverflows;
    ULONG RxReenables;
} KD10EC_ADAPTER, *PKD10EC_ADAPTER;

static
ULONG
Kd10ecAlign(_In_ ULONG Value)
{
    return (Value + KD10EC_DMA_ALIGNMENT - 1) & ~(KD10EC_DMA_ALIGNMENT - 1);
}

static
BOOLEAN
Kd10ecIsSupported(_In_ PDEBUG_DEVICE_DESCRIPTOR Device)
{
    /* The devices drivers/network/dd/rtl8168/netr8168.inf claims. */
    return Device->VendorID == 0x10ec &&
           (Device->DeviceID == 0x8168 ||
            Device->DeviceID == 0x8161 ||
            Device->DeviceID == 0x8162);
}

ULONG
NTAPI
Kd10ecGetHardwareContextSize(_In_ PDEBUG_DEVICE_DESCRIPTOR Device)
{
    ULONG Size;

    UNREFERENCED_PARAMETER(Device);

    Size = Kd10ecAlign(sizeof(KD10EC_ADAPTER));
    Size += Kd10ecAlign(TX_DESC_COUNT * sizeof(RTL_DESC));
    Size += Kd10ecAlign(RX_DESC_COUNT * sizeof(RTL_DESC));
    Size += Kd10ecAlign(TX_DESC_COUNT * RX_BUF_SIZE);
    Size += Kd10ecAlign(RX_DESC_COUNT * RX_BUF_SIZE);
    return Size;
}

static
VOID
Kd10ecZero(_Out_writes_bytes_(Length) PVOID Buffer, _In_ ULONG Length)
{
    volatile UCHAR *Bytes = Buffer;

    while (Length--)
        *Bytes++ = 0;
}

static
PDEBUG_DEVICE_ADDRESS
Kd10ecFindRegisters(_In_ PDEBUG_DEVICE_DESCRIPTOR Device, _Out_ PBOOLEAN IsMmio)
{
    ULONG Index;

    /* Prefer the memory BAR; the I/O BAR decodes the same registers. */
    for (Index = 0; Index < MAXIMUM_DEBUG_BARS; ++Index)
    {
        if (Device->BaseAddress[Index].Valid &&
            Device->BaseAddress[Index].Type == CmResourceTypeMemory &&
            Device->BaseAddress[Index].Length >= 0x100)
        {
            *IsMmio = TRUE;
            return &Device->BaseAddress[Index];
        }
    }
    for (Index = 0; Index < MAXIMUM_DEBUG_BARS; ++Index)
    {
        if (Device->BaseAddress[Index].Valid &&
            Device->BaseAddress[Index].Type == CmResourceTypePort &&
            Device->BaseAddress[Index].Length >= 0x100)
        {
            *IsMmio = FALSE;
            return &Device->BaseAddress[Index];
        }
    }
    return NULL;
}

/*
 * Acknowledge the adapter's interrupt status, and recover the receive unit if
 * it reported an overflow.  The NDIS driver does this in its ISR; a polled
 * transport does it on the idle receive path, which is also exactly where a
 * wedged receiver sits.  One MMIO read while nothing arrives.
 */
static
VOID
Kd10ecAckInterrupts(_Inout_ PKD10EC_ADAPTER Adapter)
{
    USHORT Status = RtlReadReg16(&Adapter->Rtl, R_IS);
    UCHAR Command;

    if (Status == 0)
        return;

    Adapter->IntrLatch |= Status;
    RtlWriteReg16(&Adapter->Rtl, R_IS, Status);

    if ((Status & (R_I_RXOVRFLW | R_I_RXFIFOOVR)) == 0)
        return;

    /* A FIFO overflow can drop RXENB; put it back.  Deliberately NOT
     * rewriting the ring base: that would reset the chip's ring pointer to
     * descriptor 0 while RxConsumer sits elsewhere. */
    ++Adapter->RxOverflows;
    Command = RtlReadReg8(&Adapter->Rtl, R_CMD);
    if ((Command & B_CMD_RXENB) == 0)
    {
        RtlWriteReg8(&Adapter->Rtl, R_CMD, Command | B_CMD_RXENB);
        ++Adapter->RxReenables;
    }
}

NTSTATUS
NTAPI
Kd10ecInitializeController(_In_ PKDNET_SHARED_DATA KdNet)
{
    PKD10EC_ADAPTER Adapter;
    PRTL_ADAPTER Rtl;
    PDEBUG_DEVICE_DESCRIPTOR Device;
    PDEBUG_DEVICE_ADDRESS Registers;
    BOOLEAN IsMmio;
    PUCHAR Va;
    ULONGLONG Pa;
    ULONG Offset, Index;
    NDIS_STATUS Status;

    if (KdNet == NULL || KdNet->Hardware == NULL || KdNet->Device == NULL)
        return STATUS_INVALID_PARAMETER;
    Device = KdNet->Device;
    if (!Kd10ecIsSupported(Device))
        return STATUS_NOT_SUPPORTED;
    if (Device->Memory.Length < Kd10ecGetHardwareContextSize(Device))
        return STATUS_BUFFER_TOO_SMALL;

    Registers = Kd10ecFindRegisters(Device, &IsMmio);
    if (Registers == NULL)
    {
        KdNetDbgPrintf("RTL8168 missing usable register BAR\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* The context is page aligned and physically contiguous: the adapter
     * first, then both rings and both buffer areas, each 256-byte aligned. */
    Adapter = KdNet->Hardware;
    Kd10ecZero(Adapter, sizeof(*Adapter));
    Adapter->Shared = KdNet;
    Rtl = &Adapter->Rtl;
    Rtl->IoBase = Registers->TranslatedAddress;
    Rtl->IoBaseIsMmio = IsMmio;

    Va = KdNet->Hardware;
    Pa = Device->Memory.Start.QuadPart;
    Offset = Kd10ecAlign(sizeof(KD10EC_ADAPTER));
    Rtl->TxRing = (PRTL_DESC)(Va + Offset);
    Rtl->TxRingPa.QuadPart = Pa + Offset;
    Offset += Kd10ecAlign(TX_DESC_COUNT * sizeof(RTL_DESC));
    Rtl->RxRing = (PRTL_DESC)(Va + Offset);
    Rtl->RxRingPa.QuadPart = Pa + Offset;
    Offset += Kd10ecAlign(RX_DESC_COUNT * sizeof(RTL_DESC));
    Rtl->TxBuffers = Va + Offset;
    Rtl->TxBuffersPa.QuadPart = Pa + Offset;
    Offset += Kd10ecAlign(TX_DESC_COUNT * RX_BUF_SIZE);
    Rtl->RxBuffers = Va + Offset;
    Rtl->RxBuffersPa.QuadPart = Pa + Offset;

    Status = NICDetectChipVersion(Rtl);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        KdNetDbgPrintf("RTL8168 chip detection failed: 0x%08lx\n", Status);
        return Status;
    }
    KdNetDbgPrintf("RTL8168 chip detected: MAC version %u, TxConfig 0x%08lx\n",
                   Rtl->MacVersion, Rtl->TxConfigRaw);

    NICInitializeHw(Rtl);
    Status = NICSoftReset(Rtl);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        KdNetDbgPrintf("RTL8168 soft reset failed: 0x%08lx\n", Status);
        return Status;
    }

    RtlPllPowerUp(Rtl);
    Status = NICGetPermanentMacAddress(Rtl, Rtl->PermanentMacAddress);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        KdNetDbgPrintf("RTL8168 MAC read failed: 0x%08lx\n", Status);
        return Status;
    }
    for (Index = 0; Index < IEEE_802_ADDR_LENGTH; ++Index)
    {
        Rtl->CurrentMacAddress[Index] = Rtl->PermanentMacAddress[Index];
        if (KdNet->TargetMacAddress != NULL)
            KdNet->TargetMacAddress[Index] = Rtl->PermanentMacAddress[Index];
    }

    /* A warm restart from another OS does not reset the PHY, so record what
     * its driver left there before starting it from scratch. */
    KdNetDbgPrintf("RTL8168 PHY as found: pmch=%02x bmcr=%04x bmsr=%04x adv=%04x ctrl1000=%04x\n",
                   Rtl->PhyFound.Pmch,
                   Rtl->PhyFound.Bmcr,
                   Rtl->PhyFound.Bmsr,
                   Rtl->PhyFound.Advertise,
                   Rtl->PhyFound.Ctrl1000);
    RtlHwPhyConfig(Rtl);
    if (!RtlPhyStart(Rtl))
        KdNetDbgPrintf("RTL8168 PHY reset did not complete\n");

    Rtl->PacketFilter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST;
    Status = NICProgramRings(Rtl);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        KdNetDbgPrintf("RTL8168 ring programming failed: 0x%08lx\n", Status);
        return Status;
    }
    NICDisableInterrupts(Rtl);
    NICAcknowledgeInterrupts(Rtl, 0xffff);
    Status = NICEnableTxRx(Rtl);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        KdNetDbgPrintf("RTL8168 TX/RX enable failed: 0x%08lx\n", Status);
        return Status;
    }

    /* Auto-negotiation was restarted above and takes a few seconds.  Wait for
     * it, bounded: without a cable the transport must still start. */
    for (Index = 0; Index < KD10EC_LINK_WAIT_MS; Index += 10)
    {
        NICUpdateLinkStatus(Rtl);
        if (Rtl->MediaState == NdisMediaStateConnected)
            break;
        KeStallExecutionProcessor(10000);
    }
    KdNetDbgPrintf("RTL8168 link: %s after %lu ms, speed %lu Mbps, PHY status 0x%02x\n",
                   Rtl->MediaState == NdisMediaStateConnected ? "up" : "down",
                   Index,
                   Rtl->LinkSpeedMbps,
                   Rtl->LastPhyStatus);

    KdNet->LinkSpeed = Rtl->LinkSpeedMbps;
    KdNet->LinkDuplex = (Rtl->LastPhyStatus & PHYSTS_FULL_DUPLEX) ? 1 : 0;
    if (KdNet->LinkState != NULL)
        *KdNet->LinkState = (Rtl->MediaState == NdisMediaStateConnected);
    return STATUS_SUCCESS;
}

VOID
NTAPI
Kd10ecShutdownController(_In_ PVOID Hardware)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    ULONG Index, Waited;

    /* Let everything already queued reach the wire before transmit stops. */
    for (Index = 0; Index < TX_DESC_COUNT; ++Index)
    {
        for (Waited = 0; Waited < KD10EC_TX_TIMEOUT_US; Waited += KD10EC_POLL_US)
        {
            if ((*(volatile ULONG *)&Adapter->Rtl.TxRing[Index].opts1 & DESC_OWN) == 0)
                break;
            KeStallExecutionProcessor(KD10EC_POLL_US);
        }
    }
    NICDisableInterrupts(&Adapter->Rtl);
    RtlWriteReg8(&Adapter->Rtl, R_CMD, 0);
}

VOID
NTAPI
Kd10ecSetHibernateRange(VOID)
{
    /* Everything this module touches lives in the image and in the hardware
     * context KDNET reserves itself. */
}

NTSTATUS
NTAPI
Kd10ecGetRxPacket(_In_ PVOID Hardware,
                  _Out_ PULONG Handle,
                  _Out_ PVOID *Packet,
                  _Out_ PULONG Length)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    PRTL_ADAPTER Rtl = &Adapter->Rtl;
    ULONG Index, Options, FrameLength;

    for (;;)
    {
        Index = Rtl->RxConsumer;
        Options = *(volatile ULONG *)&Rtl->RxRing[Index].opts1;
        if (Options & DESC_OWN)
        {
            Kd10ecAckInterrupts(Adapter);
            return STATUS_IO_TIMEOUT;
        }
        KeMemoryBarrier();
        Rtl->RxConsumer = (Index + 1) % RX_DESC_COUNT;

        /* The length includes the frame check sequence, which is not part of
         * the packet KDNET asked for. */
        FrameLength = Options & RXD_LEN_MASK;
        if ((Options & (RXD_RES | DESC_FS | DESC_LS)) == (DESC_FS | DESC_LS) &&
            FrameLength >= sizeof(ETH_HEADER) + 4 && FrameLength <= RX_BUF_SIZE)
        {
            *Handle = Index;
            *Packet = Rtl->RxBuffers + Index * RX_BUF_SIZE;
            *Length = FrameLength - 4;
            return STATUS_SUCCESS;
        }

        /* A receive error: give the descriptor straight back. */
        NICRefillRxDescriptor(Rtl, Index);
    }
}

VOID
NTAPI
Kd10ecReleaseRxPacket(_In_ PVOID Hardware, _In_ ULONG Handle)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    ULONG Index = Handle & ~HANDLE_FLAGS;

    if (Index < RX_DESC_COUNT)
        NICRefillRxDescriptor(&Adapter->Rtl, Index);
}

NTSTATUS
NTAPI
Kd10ecGetTxPacket(_In_ PVOID Hardware, _Out_ PULONG Handle)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    PRTL_ADAPTER Rtl = &Adapter->Rtl;
    ULONG Index = Rtl->TxProducer;

    if (*(volatile ULONG *)&Rtl->TxRing[Index].opts1 & DESC_OWN)
        return STATUS_IO_TIMEOUT;

    Rtl->TxProducer = (Index + 1) % TX_DESC_COUNT;
    *Handle = Index | TRANSMIT_HANDLE;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
Kd10ecSendTxPacket(_In_ PVOID Hardware, _In_ ULONG Handle, _In_ ULONG Length)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    PRTL_ADAPTER Rtl = &Adapter->Rtl;
    ULONG Index = Handle & ~HANDLE_FLAGS;
    PHYSICAL_ADDRESS Address;
    PUCHAR Buffer;
    ULONG Waited;

    if (!(Handle & TRANSMIT_HANDLE) || Index >= TX_DESC_COUNT ||
        Length > RX_BUF_SIZE)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* The chip does not pad short frames itself. */
    Buffer = Rtl->TxBuffers + Index * RX_BUF_SIZE;
    for (; Length < MINIMUM_FRAME_SIZE; ++Length)
        Buffer[Length] = 0;

    Address.QuadPart = Rtl->TxBuffersPa.QuadPart + (ULONGLONG)Index * RX_BUF_SIZE;
    NICTransmitDescriptor(Rtl, Index, Address, Length);
    if (Handle & TRANSMIT_ASYNC)
        return STATUS_SUCCESS;

    for (Waited = 0; Waited < KD10EC_TX_TIMEOUT_US; Waited += KD10EC_POLL_US)
    {
        if ((*(volatile ULONG *)&Rtl->TxRing[Index].opts1 & DESC_OWN) == 0)
            return STATUS_SUCCESS;
        KeStallExecutionProcessor(KD10EC_POLL_US);
    }
    return STATUS_IO_TIMEOUT;
}

PVOID
NTAPI
Kd10ecGetPacketAddress(_In_ PVOID Hardware, _In_ ULONG Handle)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    ULONG Index = Handle & ~HANDLE_FLAGS;

    if (Handle & TRANSMIT_HANDLE)
    {
        if (Index >= TX_DESC_COUNT)
            return NULL;
        return Adapter->Rtl.TxBuffers + Index * RX_BUF_SIZE;
    }
    if (Index >= RX_DESC_COUNT)
        return NULL;
    return Adapter->Rtl.RxBuffers + Index * RX_BUF_SIZE;
}

ULONG
NTAPI
Kd10ecGetPacketLength(_In_ PVOID Hardware, _In_ ULONG Handle)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    ULONG Index = Handle & ~HANDLE_FLAGS;

    if (Handle & TRANSMIT_HANDLE)
        return MAXIMUM_FRAME_SIZE;
    if (Index >= RX_DESC_COUNT)
        return 0;
    return (Adapter->Rtl.RxRing[Index].opts1 & RXD_LEN_MASK) - 4;
}

static
VOID
Kd10ecAddValue(_Inout_ PKDNET_ROS_DIAGNOSTICS Diagnostics,
               _In_ PCSTR Name,
               _In_ ULONG64 Value)
{
    PKDNET_ROS_DIAG_VALUE Entry;
    ULONG Index;

    if (Diagnostics->Count >= KDNET_ROS_DIAG_MAX_VALUES)
        return;
    Entry = &Diagnostics->Values[Diagnostics->Count++];
    for (Index = 0; Index < KDNET_ROS_DIAG_NAME_LENGTH - 1 && Name[Index]; ++Index)
        Entry->Name[Index] = Name[Index];
    Entry->Name[Index] = ANSI_NULL;
    Entry->Value = Value;
}

static
ULONG
Kd10ecCountOwned(_In_reads_(Count) PRTL_DESC Ring, _In_ ULONG Count)
{
    ULONG Index, Owned = 0;

    for (Index = 0; Index < Count; ++Index)
    {
        if (*(volatile ULONG *)&Ring[Index].opts1 & DESC_OWN)
            ++Owned;
    }
    return Owned;
}

NTSTATUS
NTAPI
Kd10ecDeviceControl(_In_ PVOID Hardware,
                    _In_ ULONG RequestCode,
                    _In_reads_bytes_(InputBufferLength) PVOID InputBuffer,
                    _In_ ULONG InputBufferLength,
                    _Out_writes_bytes_(OutputBufferLength) PVOID OutputBuffer,
                    _In_ ULONG OutputBufferLength)
{
    PKD10EC_ADAPTER Adapter = Hardware;
    PRTL_ADAPTER Rtl = &Adapter->Rtl;

    UNREFERENCED_PARAMETER(InputBuffer);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (RequestCode == KDNET_ROS_CTL_QUERY_DIAGNOSTICS)
    {
        PKDNET_ROS_DIAGNOSTICS Diagnostics = OutputBuffer;

        if (OutputBufferLength < sizeof(*Diagnostics))
            return STATUS_BUFFER_TOO_SMALL;
        Diagnostics->Count = 0;
        Kd10ecAddValue(Diagnostics, "macver", Rtl->MacVersion);
        Kd10ecAddValue(Diagnostics, "txconfig", Rtl->TxConfigRaw);
        Kd10ecAddValue(Diagnostics, "cmd", RtlReadReg8(Rtl, R_CMD));
        Kd10ecAddValue(Diagnostics, "im", RtlReadReg16(Rtl, R_IM));
        Kd10ecAddValue(Diagnostics, "is", RtlReadReg16(Rtl, R_IS));
        Kd10ecAddValue(Diagnostics, "tc", RtlReadReg32(Rtl, R_TC));
        Kd10ecAddValue(Diagnostics, "rc", RtlReadReg32(Rtl, R_RC));
        Kd10ecAddValue(Diagnostics, "cpcmd", RtlReadReg16(Rtl, R_CPLUSCMD));
        Kd10ecAddValue(Diagnostics, "physts", RtlReadReg8(Rtl, R_PHYSTS));
        Kd10ecAddValue(Diagnostics, "isr-latch", Adapter->IntrLatch);
        Kd10ecAddValue(Diagnostics, "rx-overflows", Adapter->RxOverflows);
        Kd10ecAddValue(Diagnostics, "rx-reenables", Adapter->RxReenables);
        Kd10ecAddValue(Diagnostics, "phy-pmch", Rtl->PhyFound.Pmch);
        Kd10ecAddValue(Diagnostics, "phy-bmcr", Rtl->PhyFound.Bmcr);
        Kd10ecAddValue(Diagnostics, "phy-bmsr", Rtl->PhyFound.Bmsr);
        Kd10ecAddValue(Diagnostics, "phy-adv", Rtl->PhyFound.Advertise);
        Kd10ecAddValue(Diagnostics, "phy-ctrl1000", Rtl->PhyFound.Ctrl1000);
        Kd10ecAddValue(Diagnostics, "tx-producer", Rtl->TxProducer);
        Kd10ecAddValue(Diagnostics, "rx-consumer", Rtl->RxConsumer);
        Kd10ecAddValue(Diagnostics, "tx-ring-pa", Rtl->TxRingPa.QuadPart);
        Kd10ecAddValue(Diagnostics, "rx-ring-pa", Rtl->RxRingPa.QuadPart);
        return STATUS_SUCCESS;
    }

    if (RequestCode == KDNET_ROS_CTL_QUERY_RING_STATE)
    {
        PKDNET_ROS_RING_STATE State = OutputBuffer;

        if (OutputBufferLength < sizeof(*State))
            return STATUS_BUFFER_TOO_SMALL;
        State->RxConsumer = Rtl->RxConsumer;
        State->RxDescCount = RX_DESC_COUNT;
        State->RxOwnedByNic = Kd10ecCountOwned(Rtl->RxRing, RX_DESC_COUNT);
        State->TxProducer = Rtl->TxProducer;
        State->TxDescCount = TX_DESC_COUNT;
        State->TxOwnedByNic = Kd10ecCountOwned(Rtl->TxRing, TX_DESC_COUNT);
        State->NicCommand = RtlReadReg8(Rtl, R_CMD);
        State->NicIntrStatus = RtlReadReg16(Rtl, R_IS);
        State->NicRxConfig = RtlReadReg32(Rtl, R_RC);
        State->NicIntrLatch = Adapter->IntrLatch;
        State->RxOverflows = Adapter->RxOverflows;
        State->RxReenables = Adapter->RxReenables;
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
KdInitializeLibrary(_In_ PKDNET_EXTENSIBILITY_IMPORTS ImportTable,
                    _In_opt_ PCHAR LoaderOptions,
                    _Inout_ PDEBUG_DEVICE_DESCRIPTOR Device)
{
    PKDNET_EXTENSIBILITY_EXPORTS Exports;

    UNREFERENCED_PARAMETER(LoaderOptions);

    if (ImportTable == NULL || ImportTable->FunctionCount != KDNET_EXT_IMPORTS)
        return STATUS_INVALID_PARAMETER;
    Exports = ImportTable->Exports;
    if (Exports == NULL || Exports->FunctionCount != KDNET_EXT_EXPORTS)
        return STATUS_INVALID_PARAMETER;
    KdNetExtensibilityImports = ImportTable;

    if (Device == NULL || !Kd10ecIsSupported(Device))
        return STATUS_NOT_SUPPORTED;

    Exports->KdInitializeController = Kd10ecInitializeController;
    Exports->KdShutdownController = Kd10ecShutdownController;
    Exports->KdSetHibernateRange = Kd10ecSetHibernateRange;
    Exports->KdGetRxPacket = Kd10ecGetRxPacket;
    Exports->KdReleaseRxPacket = Kd10ecReleaseRxPacket;
    Exports->KdGetTxPacket = Kd10ecGetTxPacket;
    Exports->KdSendTxPacket = Kd10ecSendTxPacket;
    Exports->KdGetPacketAddress = Kd10ecGetPacketAddress;
    Exports->KdGetPacketLength = Kd10ecGetPacketLength;
    Exports->KdGetHardwareContextSize = Kd10ecGetHardwareContextSize;
    Exports->KdDeviceControl = Kd10ecDeviceControl;

    Device->Memory.Length = Kd10ecGetHardwareContextSize(Device);
    return STATUS_SUCCESS;
}
