/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native videoport miniport for firmware-initialized GF114 and GP106.
 * Leave display ownership, clocks and the graphics engine untouched.
 */
#include "../uefifb/uefifb.h"
#include "scanout.h"
#include "submit.h"

typedef struct
{
    UEFIFB_DEVICE_EXTENSION Fb; /* Shared videoport callbacks expect this first. */
    ULONG Refresh, Chip;
    NV_QUEUE Queue; /* Unbound until PFIFO, GPU VM and copy objects are ready. */
} NV_EXTENSION;

static ULONG
NvRead(void *Base, ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)Base + Offset));
}

static VP_STATUS NTAPI
NvFind(PVOID Extension, PVOID Context, PWSTR Arguments,
       PVIDEO_PORT_CONFIG_INFO Config, PUCHAR Again)
{
    NV_EXTENSION *Dev = Extension;
    VIDEO_ACCESS_RANGE Ranges[16] = {0};
    PCI_COMMON_CONFIG Pci;
    LOADER_PARAMETER_FRAMEBUFFER Fb;
    ULONG Slot, Index, Chip, Size, Length = 0;
    ULONG *Bars = Pci.u.type0.BaseAddresses;
    PHYSICAL_ADDRESS Registers;
    ULONGLONG Aperture;
    PVOID Base;
    BOOLEAN FoundRegisters = FALSE;
    USHORT Vendor = 0x10de;

    *Again = FALSE;
    VideoPortZeroMemory(Dev, sizeof(*Dev));
    if (Config->Length < sizeof(*Config) || !InbvGetGopFrameBufferInfo(&Fb))
        return ERROR_DEV_NOT_EXIST;
    if (VideoPortGetAccessRanges(Dev, 0, NULL, RTL_NUMBER_OF(Ranges), Ranges,
                                 &Vendor, NULL, &Slot) != NO_ERROR ||
        VideoPortGetBusData(Dev, PCIConfiguration, Slot, &Pci, 0, sizeof(Pci)) <
            PCI_COMMON_HDR_LENGTH ||
        Pci.VendorID != Vendor || Pci.BaseClass != PCI_CLASS_DISPLAY_CTLR ||
        (Pci.DeviceID != 0x1200 && Pci.DeviceID != 0x1c03) ||
        !(Pci.Command & PCI_ENABLE_MEMORY_SPACE) ||
        (Bars[0] & (PCI_ADDRESS_IO_SPACE | PCI_ADDRESS_MEMORY_TYPE_MASK)) ||
        (Bars[1] & PCI_ADDRESS_IO_SPACE))
        return ERROR_DEV_NOT_EXIST;

    Registers.QuadPart = Bars[0] & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
    Aperture = Bars[1] & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
    if ((Bars[1] & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT)
        Aperture |= (ULONGLONG)Bars[2] << 32;
    if (!Registers.QuadPart || (ULONGLONG)Registers.QuadPart == Aperture)
        return ERROR_DEV_NOT_EXIST;

    /* Only use assigned memory resources. Never probe BAR sizes by writing. */
    for (Index = 0; Index < RTL_NUMBER_OF(Ranges); Index++)
    {
        VIDEO_ACCESS_RANGE *Range = &Ranges[Index];
        if (Range->RangeInIoSpace)
            continue;
        if ((ULONGLONG)Range->RangeStart.QuadPart == Aperture)
            Length = Range->RangeLength;
        if (Range->RangeStart.QuadPart == Registers.QuadPart &&
            Range->RangeLength >= NV_MMIO_SIZE)
            FoundRegisters = TRUE;
    }
    Size = NvSurfaceSize(Aperture, Length, Fb.FrameBufferBase.QuadPart,
                         Fb.FrameBufferSize, Fb.HorizontalResolution,
                         Fb.VerticalResolution, Fb.PixelsPerScanLine, Fb.PixelFormat);
    if (!FoundRegisters || !Size)
        return ERROR_DEV_NOT_EXIST;

    Base = VideoPortGetDeviceBase(Dev, Registers, NV_MMIO_SIZE, FALSE);
    if (!Base)
        return ERROR_NOT_ENOUGH_MEMORY;
    Chip = NvIdentify(Pci.DeviceID, NvRead(Base, 0));
    Dev->Chip = Chip;
    Dev->Refresh = NvRefresh(Base, NvRead, Chip, Fb.HorizontalResolution,
                             Fb.VerticalResolution);
    VideoPortFreeDeviceBase(Dev, Base);
    if (!Chip)
        return ERROR_DEV_NOT_EXIST;

    UefiFbConfigure(&Dev->Fb, &Fb, Size);
    Config->NumEmulatorAccessEntries = 0;
    Config->HardwareStateSize = 0;
    Config->VdmPhysicalVideoMemoryAddress = Fb.FrameBufferBase;
    Config->VdmPhysicalVideoMemoryLength = Size;
    VideoPortDebugPrint(Info,
        "nouveau: PCI 10de:%04x NV%03lx GOP %lux%lu pitch %lu refresh %lu Hz (0 unknown)\n",
        Pci.DeviceID, Chip, Fb.HorizontalResolution, Fb.VerticalResolution,
        Dev->Fb.BytesPerScanLine, Dev->Refresh);
    return NO_ERROR;
}

static BOOLEAN NTAPI
NvInitialize(PVOID Extension)
{
    NV_EXTENSION *Dev = Extension;
    if (!UefiFbInitialize(Dev))
        return FALSE;
    if (Dev->Refresh)
        Dev->Fb.ModeInfo.Frequency = Dev->Refresh;
    return TRUE;
}

static BOOLEAN NTAPI
NvStartIO(PVOID Extension, PVIDEO_REQUEST_PACKET Request)
{
    NV_EXTENSION *Dev = Extension;
    NV_QUEUE *Q = &Dev->Queue;
    NV_RESULT Result;
    BOOLEAN Ready;
    VP_STATUS Status;

    if (Request->IoControlCode != IOCTL_FB_QUERY_UPLOAD &&
        Request->IoControlCode != IOCTL_FB_UPLOAD)
        return UefiFbStartIO(Extension, Request);

    Request->StatusBlock->Information = 0;
    Ready = Q->Dma && !Q->Fault && Q->Chip == Dev->Chip &&
            Q->Width == Dev->Fb.ScreenWidth && Q->Height == Dev->Fb.ScreenHeight &&
            Q->Pitch == Dev->Fb.BytesPerScanLine && Q->SurfaceBytes == Dev->Fb.FrameBufferSize;
    if (Request->IoControlCode == IOCTL_FB_QUERY_UPLOAD)
    {
        if (!Request->OutputBuffer || Request->OutputBufferLength < sizeof(ULONG))
            Status = ERROR_INSUFFICIENT_BUFFER;
        else
        {
            *(PULONG)Request->OutputBuffer = Ready ? FB_MAX_PIXELS : 0;
            Request->StatusBlock->Information = sizeof(ULONG);
            Status = NO_ERROR;
        }
    }
    else if (!Ready)
        Status = ERROR_DEV_NOT_EXIST;
    else
    {
        Result = NvUploadSync(Q, Request->InputBuffer, Request->InputBufferLength);
        switch (Result)
        {
            case NvOk: Status = NO_ERROR; break;
            case NvBusy: Status = ERROR_BUSY; break;
            case NvInvalid: Status = ERROR_INVALID_PARAMETER; break;
            default: Status = ERROR_DEV_NOT_EXIST; break;
        }
    }
    Request->StatusBlock->Status = Status;
    return TRUE;
}

static VP_STATUS NTAPI
NvChild(PVOID Extension, PVIDEO_CHILD_ENUM_INFO Info, PVIDEO_CHILD_TYPE Type,
        PUCHAR Descriptor, PULONG Uid, PULONG Unused)
{
    if (!Info || Info->Size < sizeof(*Info) || !Type || !Uid || !Unused ||
        !Info->ChildIndex)
        return VIDEO_ENUM_INVALID_DEVICE;
    *Unused = 0;
    if (Info->ChildIndex == DISPLAY_ADAPTER_HW_ID)
        *Type = VideoChip;
    else if (Info->ChildIndex == 1)
    {
        if (Descriptor)
            VideoPortZeroMemory(Descriptor, Info->ChildDescriptorSize);
        *Type = Monitor;
    }
    else
        return VIDEO_ENUM_NO_MORE_DEVICES;
    *Uid = Info->ChildIndex;
    return VIDEO_ENUM_MORE_DEVICES;
}

ULONG NTAPI
DriverEntry(PVOID Context1, PVOID Context2)
{
    VIDEO_HW_INITIALIZATION_DATA Init = {0};
    Init.HwInitDataSize = sizeof(Init);
    Init.AdapterInterfaceType = PCIBus;
    Init.HwFindAdapter = NvFind;
    Init.HwInitialize = NvInitialize;
    Init.HwStartIO = NvStartIO;
    Init.HwResetHw = UefiFbResetHw;
    Init.HwGetPowerState = UefiFbGetPowerState;
    Init.HwSetPowerState = UefiFbSetPowerState;
    Init.HwGetVideoChildDescriptor = NvChild;
    Init.HwDeviceExtensionSize = sizeof(NV_EXTENSION);
    return VideoPortInitialize(Context1, Context2, &Init, NULL);
}
