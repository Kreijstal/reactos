/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite test for scatter/gather lists of
 *              transfers that are described by more than one MDL
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>

#define PIECES          4
#define BUFFER_PAGES    3

/* A packet is like this: some headers, and data that lies anywhere */
static const struct
{
    ULONG Offset;
    ULONG Length;
} Pieces[PIECES] =
{
    { 0x0F2, 54 },
    { 0xE00, 0x700 },                       /* crosses a page */
    { 0x003, 1 },
    { 0x800, 2 * PAGE_SIZE + 0x123 }
};

/* The transfer starts and ends inside of a piece */
#define SKIP_BYTES      14
#define CUT_BYTES       0x23

typedef struct _SG_CHAIN_CONTEXT
{
    PSCATTER_GATHER_LIST List;
    ULONG Calls;
} SG_CHAIN_CONTEXT, *PSG_CHAIN_CONTEXT;

static
VOID
NTAPI
ListControlChain(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PSCATTER_GATHER_LIST ScatterGather,
    _In_ PVOID Context)
{
    PSG_CHAIN_CONTEXT SgContext = Context;

    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);

    SgContext->List = ScatterGather;
    SgContext->Calls++;
}

/* The memory that the device sees, one byte after the other */
static
BOOLEAN
CopyDeviceMemory(
    _In_ PSCATTER_GATHER_LIST List,
    _Inout_updates_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ BOOLEAN Write)
{
    ULONG Element, Done = 0, Size;
    PUCHAR Va;

    for (Element = 0; Element < List->NumberOfElements && Done < Length; Element++)
    {
        Size = min(List->Elements[Element].Length, Length - Done);
        Va = MmMapIoSpace(List->Elements[Element].Address, Size, MmCached);
        if (!Va)
            return FALSE;
        if (Write)
            RtlCopyMemory(Va, Data + Done, Size);
        else
            RtlCopyMemory(Data + Done, Va, Size);
        MmUnmapIoSpace(Va, Size);
        Done += Size;
    }
    return Done == Length;
}

static
VOID
TestChain(
    _In_ PCSTR Name,
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PMDL Mdl,
    _In_ PUCHAR *Buffers,
    _In_ BOOLEAN Dma64,
    _In_ BOOLEAN ScatterGather,
    _In_ BOOLEAN WriteToDevice)
{
    DEVICE_DESCRIPTION Description;
    PDMA_ADAPTER Adapter;
    SG_CHAIN_CONTEXT SgContext;
    ULONG MapRegisters = 0, ListSize = 0, ListRegisters = 0;
    ULONG Total = 0, Pages = 0, i, j, Start, End, Position, Wait, Bad = 0;
    PUCHAR Device, Expected, Va;
    LARGE_INTEGER Delay;
    NTSTATUS Status;
    KIRQL OldIrql;

    RtlZeroMemory(&Description, sizeof(Description));
    Description.Version = DEVICE_DESCRIPTION_VERSION;
    Description.Master = TRUE;
    Description.ScatterGather = ScatterGather;
    /* Without these the device reaches 16 MB, and gets copies of the pages */
    Description.Dma32BitAddresses = Dma64;
    Description.Dma64BitAddresses = Dma64;
    Description.InterfaceType = PCIBus;
    Description.MaximumLength = 0x10000;
    Adapter = IoGetDmaAdapter(NULL, &Description, &MapRegisters);
    ok(Adapter != NULL, "%s: IoGetDmaAdapter failed\n", Name);
    if (!Adapter)
        return;

    for (i = 0; i < PIECES; i++)
    {
        Total += Pieces[i].Length;
        for (j = 0; j < BUFFER_PAGES * PAGE_SIZE; j++)
            Buffers[i][j] = (UCHAR)(j * 7 + (j >> 8) + i * 50 + 1);
    }
    Total -= SKIP_BYTES + CUT_BYTES;
    for (i = 0; i < PIECES; i++)
    {
        Start = Pieces[i].Offset + (i == 0 ? SKIP_BYTES : 0);
        End = Pieces[i].Offset + Pieces[i].Length - (i == PIECES - 1 ? CUT_BYTES : 0);
        Pages += ADDRESS_AND_SIZE_TO_SPAN_PAGES(Start, End - Start);
    }
    Va = (PUCHAR)MmGetMdlVirtualAddress(Mdl) + SKIP_BYTES;

    Device = ExAllocatePoolWithTag(NonPagedPool, Total * 2, 'CSmK');
    if (skip(Device != NULL, "No memory\n"))
        goto Cleanup;
    Expected = Device + Total;
    RtlZeroMemory(Device, Total);

    Status = Adapter->DmaOperations->CalculateScatterGatherList(Adapter, Mdl, Va, Total,
                                                                &ListSize, &ListRegisters);
    ok(Status == STATUS_SUCCESS, "%s: CalculateScatterGatherList returned 0x%lx\n", Name, Status);
    ok(ListRegisters == Pages, "%s: %lu map registers, expected %lu\n", Name, ListRegisters, Pages);

    RtlZeroMemory(&SgContext, sizeof(SgContext));
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    Status = Adapter->DmaOperations->GetScatterGatherList(Adapter, DeviceObject, Mdl, Va, Total,
                                                          ListControlChain, &SgContext, WriteToDevice);
    KeLowerIrql(OldIrql);
    ok(Status == STATUS_SUCCESS, "%s: GetScatterGatherList returned 0x%lx\n", Name, Status);
    Delay.QuadPart = -10 * 10000;
    for (Wait = 0; NT_SUCCESS(Status) && Wait < 300 && !*(volatile ULONG *)&SgContext.Calls; Wait++)
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok(SgContext.Calls == 1, "%s: list control called %lu times\n", Name, SgContext.Calls);
    if (!SgContext.List)
        goto Cleanup;

    /* What the device reads, or what it writes */
    Position = 0;
    for (i = 0; i < PIECES; i++)
    {
        Start = Pieces[i].Offset + (i == 0 ? SKIP_BYTES : 0);
        End = Pieces[i].Offset + Pieces[i].Length - (i == PIECES - 1 ? CUT_BYTES : 0);
        RtlCopyMemory(Expected + Position, Buffers[i] + Start, End - Start);
        Position += End - Start;
    }
    if (WriteToDevice)
    {
        ok(CopyDeviceMemory(SgContext.List, Device, Total, FALSE), "%s: the list is too short\n", Name);
        for (i = 0; i < Total && Device[i] == Expected[i]; i++)
            NOTHING;
        ok(i == Total, "%s: the device reads wrong data at %lu of %lu\n", Name, i, Total);
    }
    else
    {
        for (i = 0; i < Total; i++)
            Expected[i] ^= 0xA5;
        /* A wrong list has somebody else's memory in it, which must not be changed */
        if (CopyDeviceMemory(SgContext.List, Device, Total, FALSE) && (!Dma64 || Device[Total - 1] == (Expected[Total - 1] ^ 0xA5)))
            ok(CopyDeviceMemory(SgContext.List, Expected, Total, TRUE), "%s: the list is too short\n", Name);
        else
            ok(FALSE, "%s: the list isn't the buffer\n", Name);
    }

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    Adapter->DmaOperations->PutScatterGatherList(Adapter, SgContext.List, WriteToDevice);
    KeLowerIrql(OldIrql);

    /* The data of the device is in the pieces now, and nothing else has changed */
    Position = 0;
    for (i = 0; i < PIECES; i++)
    {
        Start = Pieces[i].Offset + (i == 0 ? SKIP_BYTES : 0);
        End = Pieces[i].Offset + Pieces[i].Length - (i == PIECES - 1 ? CUT_BYTES : 0);
        for (j = 0; j < BUFFER_PAGES * PAGE_SIZE; j++)
        {
            UCHAR Byte = (UCHAR)(j * 7 + (j >> 8) + i * 50 + 1);

            if (j >= Start && j < End)
                Byte = Expected[Position++];
            if (Buffers[i][j] != Byte && Bad++ < 3)
                trace("%s: piece %lu has 0x%x at 0x%lx, expected 0x%x\n", Name, i, Buffers[i][j], j, Byte);
        }
    }
    ok(Bad == 0, "%s: %lu bytes are wrong afterwards\n", Name, Bad);

Cleanup:
    if (Device)
        ExFreePoolWithTag(Device, 'CSmK');
    Adapter->DmaOperations->PutDmaAdapter(Adapter);
}

START_TEST(HalScatterGatherChain)
{
    PDEVICE_OBJECT DeviceObject;
    PUCHAR Buffers[PIECES] = { NULL };
    PMDL Mdls[PIECES] = { NULL };
    BOOLEAN Ready = TRUE;
    NTSTATUS Status;
    ULONG i;

    Status = IoCreateDevice(KmtDriverObject, 0, NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &DeviceObject);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No device object\n"))
        return;

    for (i = 0; i < PIECES; i++)
    {
        Buffers[i] = ExAllocatePoolWithTag(NonPagedPool, BUFFER_PAGES * PAGE_SIZE, 'CSmK');
        if (Buffers[i])
            Mdls[i] = IoAllocateMdl(Buffers[i] + Pieces[i].Offset, Pieces[i].Length, FALSE, FALSE, NULL);
        if (!Mdls[i])
        {
            Ready = FALSE;
            break;
        }
        MmBuildMdlForNonPagedPool(Mdls[i]);
        if (i > 0)
            Mdls[i - 1]->Next = Mdls[i];
    }

    if (!skip(Ready, "No buffers\n"))
    {
        TestChain("Direct write", DeviceObject, Mdls[0], Buffers, TRUE, TRUE, TRUE);
        TestChain("Direct read", DeviceObject, Mdls[0], Buffers, TRUE, TRUE, FALSE);
        TestChain("Copied write", DeviceObject, Mdls[0], Buffers, FALSE, TRUE, TRUE);
        TestChain("Copied read", DeviceObject, Mdls[0], Buffers, FALSE, TRUE, FALSE);
        TestChain("Software write", DeviceObject, Mdls[0], Buffers, FALSE, FALSE, TRUE);
        TestChain("Software read", DeviceObject, Mdls[0], Buffers, FALSE, FALSE, FALSE);
    }

    for (i = 0; i < PIECES; i++)
    {
        if (Mdls[i])
            IoFreeMdl(Mdls[i]);
        if (Buffers[i])
            ExFreePoolWithTag(Buffers[i], 'CSmK');
    }
    IoDeleteDevice(DeviceObject);
}
