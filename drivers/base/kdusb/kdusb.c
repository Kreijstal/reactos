/*
 * PROJECT:     ReactOS KD USB Transport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel debugger transport over the xHCI Debug Capability
 *
 * The xHCI Debug Capability (DbC, xHCI 1.1 section 7.6) turns one USB 3
 * root port of a host controller into a USB device with a bulk IN and a
 * bulk OUT endpoint, independent of the host controller and its driver. A
 * debug host on the other end of a USB 3 debug cable (A-to-A, without
 * VBUS) enumerates it and exchanges a byte stream with us.
 *
 * Over that byte stream we speak the KD serial protocol: the packet layer
 * is kdcom's (kddll.c, kdserial.c); this file only provides its byte
 * primitives. Everything is polled, as KD runs with interrupts disabled.
 *
 * Boot options: /DEBUG /DEBUGPORT=USB [/BUSPARAMS=b.d.f] [/KDUSBTRACE]
 * /BUSPARAMS selects the xHCI controller, by default the first one.
 * /KDUSBTRACE writes a trace of the transport to COM1.
 */

#include "../kdcom/kddll.h"
#include <arc/arc.h>
#include <stdio.h>
#include <stdlib.h>
#include <ndk/halfuncs.h>
#include <cportlib/cportlib.h>
#include <reactos/kdnetshare.h>

/* xHCI capability registers */
#define XHCI_HCCPARAMS1         0x10
#define XHCI_XECP_ID_DBC        10

/* Debug Capability registers (xHCI 7.6.8) */
#define DCID                    0x00
#define DCDB                    0x04
#define DCERSTSZ                0x08
#define DCERSTBA                0x10
#define DCERDP                  0x18
#define DCCTRL                  0x20
#define DCST                    0x24
#define DCPORTSC                0x28
#define DCCP                    0x30
#define DCDDI1                  0x38
#define DCDDI2                  0x3C

#define DCCTRL_DCR              0x00000001  /* DbC Run */
#define DCCTRL_LSE              0x00000002  /* Link Status Event Enable */
#define DCCTRL_DRC              0x00000010  /* DbC Run Change (RW1C) */
#define DCCTRL_MAX_BURST(x)     (((x) >> 16) & 0xFF)
#define DCCTRL_DCE              0x80000000  /* DbC Enable */
#define DCPORTSC_CCS            0x00000001
#define DCPORTSC_CHANGES        0x00E20000  /* CSC, PRC, PLC, CEC (RW1C) */
#define DCDB_OUT                (0 << 8)
#define DCDB_IN                 (1 << 8)

/* TRBs */
#define TRB_C                   0x00000001
#define TRB_TC                  0x00000002
#define TRB_ISP                 0x00000004
#define TRB_IOC                 0x00000020
#define TRB_TYPE(t)             ((ULONG)(t) << 10)
#define TRB_GET_TYPE(c)         (((c) >> 10) & 0x3F)
#define TRB_NORMAL              1
#define TRB_LINK                6
#define TRB_TRANSFER_EVENT      32
#define TRB_PORT_STATUS_EVENT   34
#define EVENT_CC(s)             ((s) >> 24)
#define EVENT_RESIDUAL(s)       ((s) & 0xFFFFFF)
#define EVENT_EPID(c)           (((c) >> 16) & 0x1F)
#define CC_SUCCESS              1
#define CC_SHORT_PACKET         13
#define EPID_OUT                2
#define EPID_IN                 3

#define EP_TYPE_BULK_OUT        2
#define EP_TYPE_BULK_IN         6

/* The DbC identifies itself to the debug host as the Linux one does, so
 * that a Linux debug host binds its usb_debug driver to us (/dev/ttyUSBn). */
#define KDUSB_VENDOR_ID         0x1D6B
#define KDUSB_PRODUCT_ID        0x0010
#define KDUSB_DEVICE_REVISION   0x0010
#define KDUSB_PROTOCOL          0       /* vendor defined */

#define KDUSB_MAX_PACKET        1024
#define KDUSB_RING_TRBS         256     /* one page per ring */
#define KDUSB_IN_TRBS           8       /* IN transfers kept queued */
#define KDUSB_TIMEOUT_US        1000000 /* receive / send timeout */
#define KDUSB_STALL_US          10

/* Layout of our DMA memory */
#define MEM_ERST                0x0000
#define MEM_CONTEXT             0x0040  /* info, OUT and IN contexts, 64 bytes each */
#define MEM_STRINGS             0x0200  /* four string descriptors, 0x80 each */
#define MEM_EVENTS              0x1000
#define MEM_OUT_RING            0x2000
#define MEM_IN_RING             0x3000
#define MEM_OUT_BUFFER          0x4000
#define MEM_OUT_BUFFER_SIZE     0x1000
#define MEM_IN_BUFFERS          0x5000  /* KDUSB_IN_TRBS x KDUSB_MAX_PACKET */
#define MEM_SIZE                (MEM_IN_BUFFERS + KDUSB_IN_TRBS * KDUSB_MAX_PACKET)

#define KDUSB_RX_FIFO_SIZE      0x10000

typedef struct _XHCI_TRB
{
    ULONG64 Parameter;
    ULONG Status;
    ULONG Control;
} XHCI_TRB, *PXHCI_TRB;

typedef struct _KDUSB_RING
{
    volatile XHCI_TRB *Trbs;
    ULONG64 Physical;
    ULONG Index;
    BOOLEAN Cycle;
} KDUSB_RING, *PKDUSB_RING;

static struct
{
    DEBUG_DEVICE_DESCRIPTOR Device;
    PUCHAR Dbc;                 /* DbC registers */
    PUCHAR Memory;
    ULONG64 MemoryPhysical;
    KDUSB_RING Events, Out, In;
    BOOLEAN Ready;              /* DbC enabled */
    BOOLEAN Configured;         /* the debug host has configured us */
    BOOLEAN OutBusy;            /* an OUT transfer is pending */
    BOOLEAN Trace;
    ULONG TxLength;             /* bytes in the OUT buffer */
    UCHAR RxFifo[KDUSB_RX_FIFO_SIZE];
    ULONG RxHead, RxTail;
} KdUsb;

CPPORT KdDebugComPort;

/* TRACE **********************************************************************/

ULONG
KdpDbgPrint(const char *Format, ...)
{
    va_list ap;
    int Length;
    char *Ptr;
    CHAR Buffer[256];

    if (!KdUsb.Trace)
        return 0;
    va_start(ap, Format);
    Length = _vsnprintf(Buffer, sizeof(Buffer), Format, ap);
    va_end(ap);
    if (Length < 0 || Length > (int)sizeof(Buffer))
        Length = sizeof(Buffer);
    for (Ptr = Buffer; Length--; Ptr++)
    {
        if (*Ptr == '\n')
            CpPutByte(&KdDebugComPort, '\r');
        CpPutByte(&KdDebugComPort, *Ptr);
    }
    return 0;
}

#define TRACE(...) KdpDbgPrint("KDUSB: " __VA_ARGS__)

/* REGISTERS AND RINGS ********************************************************/

static ULONG
DbcRead(_In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(KdUsb.Dbc + Offset));
}

static VOID
DbcWrite(_In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(KdUsb.Dbc + Offset), Value);
}

static VOID
DbcWrite64(_In_ ULONG Offset, _In_ ULONG64 Value)
{
    DbcWrite(Offset, (ULONG)Value);
    DbcWrite(Offset + 4, (ULONG)(Value >> 32));
}

static ULONG64
MemPhysical(_In_ ULONG Offset)
{
    return KdUsb.MemoryPhysical + Offset;
}

static VOID
RingInitialize(_Out_ PKDUSB_RING Ring, _In_ ULONG Offset, _In_ BOOLEAN Link)
{
    Ring->Trbs = (volatile XHCI_TRB *)(KdUsb.Memory + Offset);
    Ring->Physical = MemPhysical(Offset);
    Ring->Index = 0;
    Ring->Cycle = TRUE;
    RtlZeroMemory((PVOID)Ring->Trbs, KDUSB_RING_TRBS * sizeof(XHCI_TRB));
    if (Link)
    {
        /* The last TRB links back to the first one and toggles the cycle */
        Ring->Trbs[KDUSB_RING_TRBS - 1].Parameter = Ring->Physical;
        Ring->Trbs[KDUSB_RING_TRBS - 1].Control = TRB_TYPE(TRB_LINK) | TRB_TC;
    }
}

static VOID
RingEnqueue(_Inout_ PKDUSB_RING Ring, _In_ ULONG64 Parameter, _In_ ULONG Status, _In_ ULONG Control)
{
    volatile XHCI_TRB *Trb = &Ring->Trbs[Ring->Index];

    Trb->Parameter = Parameter;
    Trb->Status = Status;
    KeMemoryBarrier();
    /* The cycle bit hands the TRB over: it goes last */
    Trb->Control = Control | (Ring->Cycle ? TRB_C : 0);

    if (++Ring->Index == KDUSB_RING_TRBS - 1)
    {
        volatile XHCI_TRB *Link = &Ring->Trbs[KDUSB_RING_TRBS - 1];

        Link->Control = (Link->Control & ~TRB_C) | (Ring->Cycle ? TRB_C : 0);
        Ring->Index = 0;
        Ring->Cycle = !Ring->Cycle;
    }
}

/* DEBUG CAPABILITY ***********************************************************/

static ULONG
KdUsbStringDescriptor(_In_ ULONG Slot, _In_ PCSTR String)
{
    PUCHAR Descriptor = KdUsb.Memory + MEM_STRINGS + Slot * 0x80;
    ULONG Length = 0;

    if (String == NULL)
    {
        /* String descriptor 0: the language IDs, US English */
        Descriptor[0] = 4;
        Descriptor[1] = 3;
        Descriptor[2] = 0x09;
        Descriptor[3] = 0x04;
        return 4;
    }
    while (String[Length] != ANSI_NULL && Length < 60)
    {
        Descriptor[2 + Length * 2] = (UCHAR)String[Length];
        Descriptor[3 + Length * 2] = 0;
        Length++;
    }
    Descriptor[0] = (UCHAR)(2 + Length * 2);
    Descriptor[1] = 3;
    return Descriptor[0];
}

/* (Re)initialize the rings and the DbC context, as the DbC loads it when the
 * debug host configures us */
static VOID
KdUsbInitializeContext(VOID)
{
    PULONG Info = (PULONG)(KdUsb.Memory + MEM_CONTEXT);
    PULONG OutEp = (PULONG)(KdUsb.Memory + MEM_CONTEXT + 0x40);
    PULONG InEp = (PULONG)(KdUsb.Memory + MEM_CONTEXT + 0x80);
    ULONG MaxBurst = DCCTRL_MAX_BURST(DbcRead(DCCTRL));
    ULONG64 Address;
    ULONG Lengths;
    ULONG i;

    RingInitialize(&KdUsb.Out, MEM_OUT_RING, TRUE);
    RingInitialize(&KdUsb.In, MEM_IN_RING, TRUE);
    KdUsb.OutBusy = FALSE;
    KdUsb.TxLength = 0;

    RtlZeroMemory(Info, 0xC0);
    Lengths = KdUsbStringDescriptor(0, NULL);
    Lengths |= KdUsbStringDescriptor(1, "ReactOS") << 8;
    Lengths |= KdUsbStringDescriptor(2, "ReactOS USB Debug Target") << 16;
    Lengths |= KdUsbStringDescriptor(3, "0001") << 24;
    for (i = 0; i < 4; i++)
    {
        Address = MemPhysical(MEM_STRINGS + i * 0x80);
        Info[i * 2] = (ULONG)Address;
        Info[i * 2 + 1] = (ULONG)(Address >> 32);
    }
    Info[8] = Lengths;

    OutEp[1] = (EP_TYPE_BULK_OUT << 3) | (MaxBurst << 8) | (KDUSB_MAX_PACKET << 16);
    Address = KdUsb.Out.Physical | 1;   /* dequeue cycle state */
    OutEp[2] = (ULONG)Address;
    OutEp[3] = (ULONG)(Address >> 32);
    InEp[1] = (EP_TYPE_BULK_IN << 3) | (MaxBurst << 8) | (KDUSB_MAX_PACKET << 16);
    Address = KdUsb.In.Physical | 1;
    InEp[2] = (ULONG)Address;
    InEp[3] = (ULONG)(Address >> 32);
    KeMemoryBarrier();
}

/* Give the DbC our IN buffers */
static VOID
KdUsbQueueIn(_In_ ULONG Slot)
{
    RingEnqueue(&KdUsb.In,
                MemPhysical(MEM_IN_BUFFERS + Slot * KDUSB_MAX_PACKET),
                KDUSB_MAX_PACKET,
                TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
}

static VOID
KdUsbConfigured(VOID)
{
    ULONG Slot;

    TRACE("configured by the debug host, port %lu\n", DbcRead(DCST) >> 24);
    KdUsb.Configured = TRUE;
    KdUsb.RxHead = KdUsb.RxTail = 0;
    for (Slot = 0; Slot < KDUSB_IN_TRBS; Slot++)
        KdUsbQueueIn(Slot);
    DbcWrite(DCDB, DCDB_IN);
}

static VOID
KdUsbDeconfigured(VOID)
{
    TRACE("debug host gone\n");
    KdUsb.Configured = FALSE;
    /* A new configuration starts from fresh rings */
    KdUsbInitializeContext();
}

static VOID
KdUsbRxPut(_In_reads_(Length) PUCHAR Data, _In_ ULONG Length)
{
    while (Length--)
    {
        ULONG Next = (KdUsb.RxHead + 1) % KDUSB_RX_FIFO_SIZE;

        if (Next == KdUsb.RxTail)
        {
            TRACE("receive FIFO overflow\n");
            return;
        }
        KdUsb.RxFifo[KdUsb.RxHead] = *Data++;
        KdUsb.RxHead = Next;
    }
}

static VOID
KdUsbTransferEvent(_In_ volatile XHCI_TRB *Event)
{
    ULONG Status = Event->Status;
    ULONG64 TrbAddress = Event->Parameter;
    ULONG Cc = EVENT_CC(Status);

    if (Cc != CC_SUCCESS && Cc != CC_SHORT_PACKET)
        TRACE("transfer error %lu on endpoint %lu\n", Cc, EVENT_EPID(Event->Control));

    if (EVENT_EPID(Event->Control) == EPID_OUT)
    {
        KdUsb.OutBusy = FALSE;
        return;
    }

    if (EVENT_EPID(Event->Control) == EPID_IN &&
        TrbAddress >= KdUsb.In.Physical &&
        TrbAddress < KdUsb.In.Physical + KDUSB_RING_TRBS * sizeof(XHCI_TRB))
    {
        volatile XHCI_TRB *Trb = &KdUsb.In.Trbs[(TrbAddress - KdUsb.In.Physical) / sizeof(XHCI_TRB)];
        ULONG Offset = (ULONG)(Trb->Parameter - MemPhysical(MEM_IN_BUFFERS));
        ULONG Slot = Offset / KDUSB_MAX_PACKET;
        ULONG Length = KDUSB_MAX_PACKET;

        if (Cc == CC_SHORT_PACKET)
            Length = KDUSB_MAX_PACKET - min(EVENT_RESIDUAL(Status), KDUSB_MAX_PACKET);
        if (Slot < KDUSB_IN_TRBS)
        {
            if (Cc == CC_SUCCESS || Cc == CC_SHORT_PACKET)
                KdUsbRxPut(KdUsb.Memory + MEM_IN_BUFFERS + Offset, Length);
            KdUsbQueueIn(Slot);
            DbcWrite(DCDB, DCDB_IN);
        }
    }
}

/* Consume the DbC events and follow its state */
static VOID
KdUsbPoll(VOID)
{
    BOOLEAN Consumed = FALSE, PortChanged = FALSE;
    ULONG Control;

    if (!KdUsb.Ready)
        return;

    for (;;)
    {
        volatile XHCI_TRB *Event = &KdUsb.Events.Trbs[KdUsb.Events.Index];

        Control = Event->Control;
        if (!!(Control & TRB_C) != KdUsb.Events.Cycle)
            break;
        KeMemoryBarrier();

        switch (TRB_GET_TYPE(Control))
        {
            case TRB_TRANSFER_EVENT:
                KdUsbTransferEvent(Event);
                break;
            case TRB_PORT_STATUS_EVENT:
                PortChanged = TRUE;
                break;
            default:
                TRACE("event type %lu ignored\n", TRB_GET_TYPE(Control));
                break;
        }

        Consumed = TRUE;
        if (++KdUsb.Events.Index == KDUSB_RING_TRBS)
        {
            KdUsb.Events.Index = 0;
            KdUsb.Events.Cycle = !KdUsb.Events.Cycle;
        }
    }
    if (Consumed)
        DbcWrite64(DCERDP, KdUsb.Events.Physical + KdUsb.Events.Index * sizeof(XHCI_TRB));

    /* The run state only changes along with a port change; until we are
     * configured, watch it directly */
    if (PortChanged || !KdUsb.Configured)
    {
        ULONG PortSc = DbcRead(DCPORTSC);

        if (PortSc & DCPORTSC_CHANGES)
            DbcWrite(DCPORTSC, PortSc);
        Control = DbcRead(DCCTRL);
        if (Control & DCCTRL_DRC)
            DbcWrite(DCCTRL, DCCTRL_DCE | DCCTRL_LSE | DCCTRL_DRC);

        if (!KdUsb.Configured && (Control & DCCTRL_DCR))
            KdUsbConfigured();
        else if (KdUsb.Configured && !(Control & DCCTRL_DCR))
            KdUsbDeconfigured();
    }
}

static VOID
KdUsbWaitOut(VOID)
{
    ULONG Waited;

    for (Waited = 0; KdUsb.OutBusy && Waited < KDUSB_TIMEOUT_US; Waited += KDUSB_STALL_US)
    {
        KdUsbPoll();
        if (!KdUsb.OutBusy)
            break;
        KeStallExecutionProcessor(KDUSB_STALL_US);
    }
}

/* Send what has been buffered as one OUT transfer */
static VOID
KdUsbFlush(VOID)
{
    if (KdUsb.TxLength == 0)
        return;
    KdUsbPoll();
    if (!KdUsb.Configured)
    {
        /* Nobody listens */
        KdUsb.TxLength = 0;
        return;
    }
    RingEnqueue(&KdUsb.Out, MemPhysical(MEM_OUT_BUFFER), KdUsb.TxLength,
                TRB_TYPE(TRB_NORMAL) | TRB_IOC);
    KdUsb.OutBusy = TRUE;
    KdUsb.TxLength = 0;
    DbcWrite(DCDB, DCDB_OUT);
    KdUsbWaitOut();
}

static BOOLEAN
KdUsbParseBusParams(_In_ PCSTR Options, _Out_ PULONG Bus, _Out_ PULONG Slot)
{
    PCSTR Value = strstr(Options, "BUSPARAMS=");
    PCI_SLOT_NUMBER PciSlot;
    PCHAR End;

    if (Value == NULL)
        return FALSE;
    Value += sizeof("BUSPARAMS=") - 1;
    *Bus = strtoul(Value, &End, 0);
    if (*End != '.')
        return FALSE;
    PciSlot.u.AsULONG = 0;
    PciSlot.u.bits.DeviceNumber = strtoul(End + 1, &End, 0);
    if (*End != '.')
        return FALSE;
    PciSlot.u.bits.FunctionNumber = strtoul(End + 1, &End, 0);
    *Slot = PciSlot.u.AsULONG;
    return TRUE;
}

/* KD TRANSPORT ***************************************************************/

NTSTATUS
NTAPI
KdD0Transition(VOID)
{
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdD3Transition(VOID)
{
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdSave(IN BOOLEAN SleepTransition)
{
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdRestore(IN BOOLEAN SleepTransition)
{
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdDebuggerInitialize0(IN PLOADER_PARAMETER_BLOCK LoaderBlock OPTIONAL)
{
    PDEBUG_DEVICE_DESCRIPTOR Device = &KdUsb.Device;
    PUCHAR Registers = NULL;
    ULONG Offset, Capability, Waited, i;
    NTSTATUS Status;

    if (LoaderBlock == NULL || LoaderBlock->LoadOptions == NULL)
        return STATUS_INVALID_PARAMETER;
    _strupr(LoaderBlock->LoadOptions);

    if (strstr(LoaderBlock->LoadOptions, "KDUSBTRACE"))
    {
        KdUsb.Trace = NT_SUCCESS(CpInitialize(&KdDebugComPort, UlongToPtr(0x3F8), 115200));
    }

    /* The first xHCI controller, or the one /BUSPARAMS names */
    RtlZeroMemory(Device, sizeof(*Device));
    Device->VendorID = 0xFFFF;
    Device->DeviceID = 0xFFFF;
    Device->Bus = MAXULONG;
    Device->Slot = MAXULONG;
    KdUsbParseBusParams(LoaderBlock->LoadOptions, &Device->Bus, &Device->Slot);
    Device->BaseClass = PCI_CLASS_SERIAL_BUS_CTLR;
    Device->SubClass = PCI_SUBCLASS_SB_USB;
    Device->ProgIf = 0x30;
    Device->Memory.Length = MEM_SIZE;
    Device->Memory.MaxEnd.QuadPart = MAXULONG;
    Device->Memory.Aligned = TRUE;
    Status = KdSetupPciDeviceForDebugging(LoaderBlock, Device);
    if (!NT_SUCCESS(Status))
    {
        TRACE("no xHCI controller (0x%lx)\n", Status);
        return Status;
    }
    TRACE("xHCI %04x:%04x at %lu.%lu.%lu\n", Device->VendorID, Device->DeviceID, Device->Bus,
          ((PCI_SLOT_NUMBER *)&Device->Slot)->u.bits.DeviceNumber,
          ((PCI_SLOT_NUMBER *)&Device->Slot)->u.bits.FunctionNumber);

    for (i = 0; i < MAXIMUM_DEBUG_BARS; i++)
    {
        if (Device->BaseAddress[i].Valid &&
            Device->BaseAddress[i].Type == CmResourceTypeMemory)
        {
            Registers = Device->BaseAddress[i].TranslatedAddress;
            break;
        }
    }
    if (Registers == NULL || Device->Memory.VirtualAddress == NULL)
    {
        TRACE("no registers or no memory\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Find the Debug Capability in the extended capabilities */
    Offset = (READ_REGISTER_ULONG((PULONG)(Registers + XHCI_HCCPARAMS1)) >> 16) * 4;
    for (i = 0; Offset != 0 && i < 64; i++)
    {
        Capability = READ_REGISTER_ULONG((PULONG)(Registers + Offset));
        if ((Capability & 0xFF) == XHCI_XECP_ID_DBC)
            break;
        Offset = ((Capability >> 8) & 0xFF) ? Offset + ((Capability >> 8) & 0xFF) * 4 : 0;
    }
    if (Offset == 0 || i == 64)
    {
        TRACE("the controller has no Debug Capability\n");
        return STATUS_NOT_SUPPORTED;
    }
    KdUsb.Dbc = Registers + Offset;
    KdUsb.Memory = Device->Memory.VirtualAddress;
    KdUsb.MemoryPhysical = Device->Memory.Start.QuadPart;
    TRACE("DbC at +0x%lx, memory at 0x%I64x\n", Offset, KdUsb.MemoryPhysical);

    /* Start from a disabled DbC */
    if (DbcRead(DCCTRL) & DCCTRL_DCE)
    {
        DbcWrite(DCCTRL, 0);
        for (Waited = 0; (DbcRead(DCCTRL) & DCCTRL_DCE) && Waited < KDUSB_TIMEOUT_US; Waited += 100)
            KeStallExecutionProcessor(100);
    }

    RtlZeroMemory(KdUsb.Memory, MEM_SIZE);
    RingInitialize(&KdUsb.Events, MEM_EVENTS, FALSE);
    *(PULONG64)(KdUsb.Memory + MEM_ERST) = KdUsb.Events.Physical;
    *(PULONG)(KdUsb.Memory + MEM_ERST + 8) = KDUSB_RING_TRBS;
    KdUsbInitializeContext();

    DbcWrite(DCERSTSZ, 1);
    DbcWrite64(DCERSTBA, MemPhysical(MEM_ERST));
    DbcWrite64(DCERDP, KdUsb.Events.Physical);
    DbcWrite64(DCCP, MemPhysical(MEM_CONTEXT));
    DbcWrite(DCDDI1, (KDUSB_VENDOR_ID << 16) | KDUSB_PROTOCOL);
    DbcWrite(DCDDI2, (KDUSB_DEVICE_REVISION << 16) | KDUSB_PRODUCT_ID);
    DbcWrite(DCCTRL, DCCTRL_DCE | DCCTRL_LSE);
    for (Waited = 0; !(DbcRead(DCCTRL) & DCCTRL_DCE); Waited += 100)
    {
        if (Waited >= KDUSB_TIMEOUT_US)
        {
            TRACE("the DbC does not enable\n");
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(100);
    }
    KdUsb.Ready = TRUE;
    TRACE("DbC enabled\n");

    /* Give an attached debug host a moment to configure us */
    for (Waited = 0; !KdUsb.Configured && Waited < KDUSB_TIMEOUT_US; Waited += 100)
    {
        KdUsbPoll();
        KeStallExecutionProcessor(100);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdDebuggerInitialize1(IN PLOADER_PARAMETER_BLOCK LoaderBlock OPTIONAL)
{
    return STATUS_SUCCESS;
}

VOID
NTAPI
KdpSendByte(IN UCHAR Byte)
{
    if (!KdUsb.Ready)
        return;
    if (KdUsb.OutBusy)
        KdUsbWaitOut();
    if (KdUsb.OutBusy)
        return;     /* the debug host does not take data: drop */
    KdUsb.Memory[MEM_OUT_BUFFER + KdUsb.TxLength++] = Byte;
    if (KdUsb.TxLength == MEM_OUT_BUFFER_SIZE)
        KdUsbFlush();
}

KDP_STATUS
NTAPI
KdpPollByte(OUT PUCHAR OutByte)
{
    KdUsbFlush();
    KdUsbPoll();
    if (KdUsb.RxHead == KdUsb.RxTail)
        return KDP_PACKET_TIMEOUT;
    *OutByte = KdUsb.RxFifo[KdUsb.RxTail];
    KdUsb.RxTail = (KdUsb.RxTail + 1) % KDUSB_RX_FIFO_SIZE;
    return KDP_PACKET_RECEIVED;
}

KDP_STATUS
NTAPI
KdpReceiveByte(OUT PUCHAR OutByte)
{
    ULONG Waited;

    for (Waited = 0; Waited < KDUSB_TIMEOUT_US; Waited += KDUSB_STALL_US)
    {
        if (KdpPollByte(OutByte) == KDP_PACKET_RECEIVED)
            return KDP_PACKET_RECEIVED;
        /* Without a debug host nothing can come: do not wait for it */
        if (!KdUsb.Configured)
            break;
        KeStallExecutionProcessor(KDUSB_STALL_US);
    }
    return KDP_PACKET_TIMEOUT;
}

KDP_STATUS
NTAPI
KdpPollBreakIn(VOID)
{
    UCHAR Byte;

    if (KdpPollByte(&Byte) == KDP_PACKET_RECEIVED && Byte == BREAKIN_PACKET_BYTE)
        return KDP_PACKET_RECEIVED;
    return KDP_PACKET_TIMEOUT;
}

/* ADAPTER SHARING ************************************************************/

/* Part of the transport contract (see kdcom.c); there is no network adapter
 * behind a DbC to share. */

NTSTATUS
NTAPI
KdNetShareRegister(_In_ PKDNET_SHARE_REGISTRATION Registration)
{
    UNREFERENCED_PARAMETER(Registration);
    return STATUS_NOT_SUPPORTED;
}

VOID
NTAPI
KdNetShareDeregister(VOID)
{
}

NTSTATUS
NTAPI
KdNetShareQuery(_Out_ PKDNET_SHARE_INFO Info)
{
    UNREFERENCED_PARAMETER(Info);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
KdNetShareTransmit(_In_reads_bytes_(Length) const UCHAR *Frame,
                   _In_ ULONG Length)
{
    UNREFERENCED_PARAMETER(Frame);
    UNREFERENCED_PARAMETER(Length);
    return STATUS_NOT_SUPPORTED;
}

ULONG
NTAPI
KdNetSharePoll(_In_ ULONG MaxFrames)
{
    UNREFERENCED_PARAMETER(MaxFrames);
    return 0;
}

NTSTATUS
NTAPI
KdNetShareRingStats(_Out_ PKDNET_SHARE_RING_STATS Stats)
{
    UNREFERENCED_PARAMETER(Stats);
    return STATUS_NOT_SUPPORTED;
}

/* EOF */
