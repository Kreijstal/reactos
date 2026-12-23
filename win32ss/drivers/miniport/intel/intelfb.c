/*
 * PROJECT:     ReactOS Intel HD Graphics miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Video port interface
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "intel.h"
#include "intel_drm.h"
#include "drm/idrm_proto.h"
#include "../../displays/framebuf/cursor.h"
#include "../../displays/framebuf/upload.h"
#include "../../displays/framebuf/opengl.h"

#define INTELFB_MAX_MODES   16
#define INTELFB_TAG         'bftI'

typedef struct
{
    INTEL_GPU Gpu;
    PHYSICAL_ADDRESS Aperture;
    ULONG ApertureLength;
    PULONG Cursor;                      /* the cursor image, through the aperture */
    volatile ULONG *Posting;            /* the first pixel, to flush write combining */
    VIDEO_MODE_INFORMATION Modes[INTELFB_MAX_MODES];
    ULONG ModeCount;
    ULONG CurrentMode;
    BOOLEAN ModeSet;
    BOOLEAN DisableBlt;                 /* registry: DisableAcceleration */
    BOOLEAN FirmwareScreen;             /* generation 12: the mode stays as it is */
    VIDEO_POWER_STATE PowerState;
    WCHAR OpenGLDriver[FB_OPENGL_NAME_CHARS];

    FAST_MUTEX Lock;                    /* display and blitter state */

    /* 3D, started by the first program that asks for it */
    KMUTEX DrmLock;
    INTEL_DRM_SETUP DrmSetup;
    INTEL_DRM *Drm;
    BOOLEAN DrmTried;
    KEVENT StopHotplug;
    PVOID HotplugThread;
} INTELFB_EXTENSION, *PINTELFB_EXTENSION;

/* HARDWARE ACCESS ***********************************************************/

ULONG
IntelRead(PINTEL_GPU Gpu, ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Gpu->Regs + Offset));
}

VOID
IntelWrite(PINTEL_GPU Gpu, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Gpu->Regs + Offset), Value);
}

VOID
IntelStallUs(ULONG Microseconds)
{
    VideoPortStallExecution(Microseconds);
}

VOID
IntelSleepMs(ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
    {
        /* Only on the way to a blue screen */
        while (Milliseconds--)
            VideoPortStallExecution(1000);
        return;
    }
    Interval.QuadPart = Milliseconds * -10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

ULONGLONG
IntelTimeMs(VOID)
{
    return KeQueryInterruptTime() / 10000;
}

/* INITIALIZATION ************************************************************/

/* All Broadwell-U and -Y GPUs, and the H and desktop ones: the same Gen8 display */
static const USHORT IntelfbDevices[] =
{
    0x1602, 0x1606, 0x160a, 0x160b, 0x160d, 0x160e,
    0x1612, 0x1616, 0x161a, 0x161b, 0x161d, 0x161e,
    0x1622, 0x1626, 0x162a, 0x162b, 0x162d, 0x162e,
};

/* Raptor Lake-P: 3D, and the screen as the firmware set it up */
static const USHORT IntelfbDevices12[] = {0xa7a0};

static BOOLEAN
IntelfbIsOneOf(const USHORT *List, ULONG Count, USHORT Device)
{
    while (Count--)
        if (List[Count] == Device)
            return TRUE;
    return FALSE;
}

static VP_STATUS
NTAPI
IntelfbReadString(PVOID Extension, PVOID Context, PWSTR Name, PVOID Data, ULONG Length)
{
    if (!Data || Length < sizeof(WCHAR) || Length > FB_OPENGL_NAME_CHARS * sizeof(WCHAR))
        return ERROR_INVALID_PARAMETER;
    RtlCopyMemory(Context, Data, Length);
    ((PWCHAR)Context)[Length / sizeof(WCHAR) - 1] = 0;
    return NO_ERROR;
}

static VP_STATUS
NTAPI
IntelfbReadDword(PVOID Extension, PVOID Context, PWSTR Name, PVOID Data, ULONG Length)
{
    if (!Data || Length < sizeof(ULONG))
        return ERROR_INVALID_PARAMETER;
    *(PBOOLEAN)Context = *(PULONG)Data != 0;
    return NO_ERROR;
}

static VOID
IntelfbReadVbt(PINTELFB_EXTENSION Ext, ULONG OpRegion)
{
    PHYSICAL_ADDRESS Address;
    PUCHAR Mapped, Copy;
    ULONG i;

    if (!OpRegion || (OpRegion & 0xfff))
        return;
    Address.QuadPart = OpRegion;
    Mapped = VideoPortGetDeviceBase(Ext, Address, 0x2000, VIDEO_MEMORY_SPACE_MEMORY);
    if (!Mapped)
        return;
    Copy = ExAllocatePoolWithTag(PagedPool, 0x2000, INTELFB_TAG);
    if (Copy)
    {
        for (i = 0; i < 0x2000; i += 4)
            *(PULONG)(Copy + i) = READ_REGISTER_ULONG((PULONG)(Mapped + i));
        /* Mailbox 4, 6 KB from 1 KB on */
        if (RtlCompareMemory(Copy, "IntelGraphicsMem", 16) == 16)
            IntelParseVbt(&Ext->Gpu.Vbt, Copy + 0x400, 0x1800);
        ExFreePoolWithTag(Copy, INTELFB_TAG);
    }
    VideoPortFreeDeviceBase(Ext, Mapped);
}

static VOID
IntelfbAddMode(PINTELFB_EXTENSION Ext, ULONG Width, ULONG Height, const INTEL_TIMING *Timing)
{
    PVIDEO_MODE_INFORMATION Mode = &Ext->Modes[Ext->ModeCount];
    ULONG Stride = (Width * 4 + 63) & ~63, i;

    if (Ext->ModeCount == INTELFB_MAX_MODES || Width > Timing->HDisplay || Height > Timing->VDisplay ||
        Stride > Ext->Gpu.ScreenLength / Height)
        return;
    for (i = 0; i < Ext->ModeCount; ++i)
        if (Ext->Modes[i].VisScreenWidth == Width && Ext->Modes[i].VisScreenHeight == Height)
            return;

    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Length = sizeof(*Mode);
    Mode->ModeIndex = Ext->ModeCount++;
    Mode->VisScreenWidth = Width;
    Mode->VisScreenHeight = Height;
    Mode->ScreenStride = Stride;
    Mode->NumberOfPlanes = 1;
    Mode->BitsPerPlane = 32;
    Mode->Frequency = max(1, (Timing->Clock * 1000 / Timing->HTotal + Timing->VTotal / 2) / Timing->VTotal);
    Mode->XMillimeter = 320;
    Mode->YMillimeter = 240;
    Mode->NumberRedBits = Mode->NumberGreenBits = Mode->NumberBlueBits = 8;
    Mode->RedMask = 0xff0000;
    Mode->GreenMask = 0xff00;
    Mode->BlueMask = 0xff;
    Mode->AttributeFlags = VIDEO_MODE_COLOR | VIDEO_MODE_GRAPHICS;
    Mode->VideoMemoryBitmapWidth = Stride / 4;
    Mode->VideoMemoryBitmapHeight = Height;
    /* The private tag makes framebuf ask for the pointer and the blitter */
    Mode->DriverSpecificAttributeFlags = FRAMEBUF_UPLOAD_CURSOR;
}

/* Every mode uses the monitor's own timing; the panel fitter scales */
static VOID
IntelfbBuildModes(PINTELFB_EXTENSION Ext)
{
    static const USHORT Sizes[][2] =
    {
        {1920, 1200}, {1920, 1080}, {1680, 1050}, {1600, 900}, {1440, 900}, {1366, 768}, {1360, 768},
        {1280, 1024}, {1280, 800}, {1280, 768}, {1280, 720}, {1024, 768}, {800, 600}, {640, 480},
    };
    const INTEL_TIMING *Timing = &Ext->Gpu.Outputs[Ext->Gpu.Primary].Timing;
    ULONG i;

    Ext->ModeCount = 0;
    IntelfbAddMode(Ext, Timing->HDisplay, Timing->VDisplay, Timing);
    for (i = 0; i < RTL_NUMBER_OF(Sizes); ++i)
        IntelfbAddMode(Ext, Sizes[i][0], Sizes[i][1], Timing);
}

/* Finds the picture that the firmware shows: an uncompressed one, in the aperture */
static BOOLEAN
IntelfbFirmwareScreen(PINTELFB_EXTENSION Ext)
{
    PINTEL_GPU Gpu = &Ext->Gpu;
    INTEL_TIMING *Timing = &Gpu->Outputs[0].Timing;
    ULONG Pipe, Control, Size, Stride, Surface;

    for (Pipe = 0; Pipe < 4; ++Pipe)
    {
        if (!(IntelRead(Gpu, PWR_WELL_DRIVER) & PIPE_WELL_ON(Pipe)))
            continue;
        Control = IntelRead(Gpu, PLANE_CTL(Pipe));
        if (!(Control & PLANE_ENABLE))
            continue;
        Size = IntelRead(Gpu, PLANE_SIZE(Pipe));
        Stride = (IntelRead(Gpu, PLANE_STRIDE(Pipe)) & 0xfff) * 64;
        Surface = IntelRead(Gpu, PLANE_SURF(Pipe)) & 0xfffff000;
        Gpu->Width = (Size & 0xffff) + 1;
        Gpu->Height = (Size >> 16) + 1;
        if ((Control & (PLANE_FORMAT_MASK | PLANE_ORDER_RGB | PLANE_NOT_LINEAR)) != PLANE_FORMAT_XRGB ||
            IntelRead(Gpu, PLANE_OFFSET(Pipe)) || Stride < Gpu->Width * 4 || Surface >= Ext->ApertureLength ||
            Gpu->Height > (Ext->ApertureLength - Surface) / Stride)
        {
            VP_PRINT("pipe %c: cannot use the firmware's %lux%lu picture (control 0x%lx, stride %lu, at 0x%lx)\n",
                     'A' + (CHAR)Pipe, Gpu->Width, Gpu->Height, Control, Stride, Surface);
            continue;
        }
        Gpu->Stride = Stride;
        Gpu->ScreenLength = Stride * Gpu->Height;
        Ext->Aperture.QuadPart += Surface;

        /* The refresh rate is not known: 60 Hz */
        Timing->HDisplay = Timing->HTotal = (USHORT)Gpu->Width;
        Timing->VDisplay = Timing->VTotal = (USHORT)Gpu->Height;
        Timing->Clock = Gpu->Width * Gpu->Height * 60 / 1000;
        Gpu->Outputs[0].Type = OutputDp;
        Gpu->Outputs[0].Connected = TRUE;
        Ext->FirmwareScreen = TRUE;
        IntelfbAddMode(Ext, Gpu->Width, Gpu->Height, Timing);
        if (!Ext->ModeCount)
            return FALSE;
        Ext->Modes[0].ScreenStride = Stride;
        Ext->Modes[0].VideoMemoryBitmapWidth = Stride / 4;
        return TRUE;
    }
    return FALSE;
}

static VOID
IntelfbUnmap(PINTELFB_EXTENSION Ext)
{
    if (Ext->Gpu.Blt.Memory)
        MmFreeContiguousMemorySpecifyCache(Ext->Gpu.Blt.Memory, BLT_MEMORY_BYTES, MmCached);
    if (Ext->Cursor)
        VideoPortFreeDeviceBase(Ext, Ext->Cursor);
    if (Ext->Posting)
        VideoPortFreeDeviceBase(Ext, (PVOID)Ext->Posting);
    if (Ext->Gpu.Regs)
        VideoPortFreeDeviceBase(Ext, Ext->Gpu.Regs);
    RtlZeroMemory(&Ext->Gpu, sizeof(Ext->Gpu));
    Ext->Cursor = NULL;
    Ext->Posting = NULL;
}

static VP_STATUS
NTAPI
IntelfbFindAdapter(PVOID Extension, PVOID HwContext, PWSTR ArgumentString,
                   PVIDEO_PORT_CONFIG_INFO ConfigInfo, PUCHAR Again)
{
    PINTELFB_EXTENSION Ext = Extension;
    PINTEL_GPU Gpu = &Ext->Gpu;
    VIDEO_ACCESS_RANGE Ranges[6];
    PHYSICAL_ADDRESS Address, Low, High, Boundary;
    UCHAR Config[256];
    USHORT Vendor = 0x8086;
    ULONG Slot = 0, i, Ggc, Reserved, Limit;
    PVIDEO_ACCESS_RANGE Registers = NULL, Aperture = NULL;
    BOOLEAN Gen12;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;
    RtlZeroMemory(Ext, sizeof(*Ext));
    ExInitializeFastMutex(&Ext->Lock);
    KeInitializeMutex(&Ext->DrmLock, 0);
    KeInitializeEvent(&Ext->StopHotplug, NotificationEvent, FALSE);
    Ext->PowerState = VideoPowerOn;
    if (ConfigInfo->Length < sizeof(VIDEO_PORT_CONFIG_INFO))
        return ERROR_INVALID_PARAMETER;

    RtlZeroMemory(Ranges, sizeof(Ranges));
    if (VideoPortGetAccessRanges(Ext, 0, NULL, RTL_NUMBER_OF(Ranges), Ranges, &Vendor, NULL, &Slot) != NO_ERROR ||
        VideoPortGetBusData(Ext, PCIConfiguration, Slot, Config, 0, sizeof(Config)) != sizeof(Config) ||
        *(PUSHORT)Config != 0x8086)
        return ERROR_DEV_NOT_EXIST;
    Gen12 = IntelfbIsOneOf(IntelfbDevices12, RTL_NUMBER_OF(IntelfbDevices12), *(PUSHORT)(Config + 2));
    if (!Gen12 && !IntelfbIsOneOf(IntelfbDevices, RTL_NUMBER_OF(IntelfbDevices), *(PUSHORT)(Config + 2)))
        return ERROR_DEV_NOT_EXIST;

    /* BAR 0: 8 MB of registers and the GTT, BAR 2: the aperture */
    for (i = 0; i < RTL_NUMBER_OF(Ranges); ++i)
    {
        if (!Ranges[i].RangeLength || Ranges[i].RangeInIoSpace)
            continue;
        /* Both are 64-bit ones, and may have the same lower half */
        if ((ULONGLONG)Ranges[i].RangeStart.QuadPart == (*(UNALIGNED ULONGLONG *)(Config + 0x10) & ~0xfULL))
            Registers = &Ranges[i];
        else if ((ULONGLONG)Ranges[i].RangeStart.QuadPart == (*(UNALIGNED ULONGLONG *)(Config + 0x18) & ~0xfULL))
            Aperture = &Ranges[i];
    }
    Ggc = *(PUSHORT)(Config + PCI_GGC);
    Gpu->StolenBase = *(PULONG)(Config + PCI_BDSM) & 0xfff00000;
    i = (Ggc >> 8) & 0xff;
    Gpu->StolenSize = i < 0xf0 ? i << 25 : (i - 0xef) << 22;
    Gpu->GttBytes = ((Ggc >> 6) & 3) ? 0x100000 << ((Ggc >> 6) & 3) : 0;
    if (!Registers || Registers->RangeLength < 0x1000000 || !Aperture || Aperture->RangeLength < 0x2000000 ||
        (!Gen12 && (!Gpu->StolenBase || Gpu->StolenSize < 0x1000000)) || Gpu->GttBytes < 0x400000)
    {
        VP_PRINT("unusable: registers 0x%lx, aperture 0x%lx, GGC 0x%lx, stolen memory at 0x%lx\n",
                 Registers ? Registers->RangeLength : 0, Aperture ? Aperture->RangeLength : 0, Ggc,
                 Gpu->StolenBase);
        return ERROR_DEV_NOT_EXIST;
    }
    Ext->Aperture = Aperture->RangeStart;
    Ext->ApertureLength = Aperture->RangeLength;

    /* Memory decoding and bus mastering */
    i = *(PUSHORT)(Config + 4) | 6;
    VideoPortSetBusData(Ext, PCIConfiguration, Slot, &i, 4, sizeof(USHORT));

    Gpu->Regs = VideoPortGetDeviceBase(Ext, Registers->RangeStart, 0x1000000, VIDEO_MEMORY_SPACE_MEMORY);
    if (!Gpu->Regs)
        return ERROR_DEV_NOT_EXIST;
    /* We poll. The interrupt line is shared, so the GPU has to keep quiet. */
    IntelWrite(Gpu, MASTER_IRQ, 0);
    if (Gen12)
        IntelWrite(Gpu, GEN11_MASTER_IRQ, 0);
    IntelRead(Gpu, MASTER_IRQ);
    if (Gen12)
    {
        if (!IntelfbFirmwareScreen(Ext))
        {
            VP_PRINT("the firmware shows no picture to take over\n");
            IntelfbUnmap(Ext);
            return ERROR_DEV_NOT_EXIST;
        }
        goto Common;
    }

    IntelfbReadVbt(Ext, *(PULONG)(Config + PCI_ASLS));
    if (!Gpu->Vbt.Valid)
        VP_PRINT("no Video BIOS Table, using the port straps\n");

    /* The firmware may keep the end of stolen memory for itself */
    Limit = min(Gpu->StolenSize, 0x4000000);
    Reserved = IntelRead(Gpu, STOLEN_RESERVED);
    if ((Reserved & 1) && (Reserved & 0xfff00000) > Gpu->StolenBase &&
        (Reserved & 0xfff00000) - Gpu->StolenBase < Limit)
        Limit = (Reserved & 0xfff00000) - Gpu->StolenBase;
    Limit = min(Limit, Ext->ApertureLength / 2);
    Gpu->ScreenLength = Limit - INTEL_CURSOR_BYTES;
    Gpu->CursorOffset = Gpu->ScreenLength;

    if (!IntelDisplayInit(Gpu))
    {
        VP_PRINT("no display to drive\n");
        IntelfbUnmap(Ext);
        return ERROR_DEV_NOT_EXIST;
    }
    IntelMapStolen(Gpu, Limit);
    IntelfbBuildModes(Ext);

    Address = Ext->Aperture;
    Ext->Posting = VideoPortGetDeviceBase(Ext, Address, 0x1000, VIDEO_MEMORY_SPACE_MEMORY);
    Address.QuadPart += Gpu->CursorOffset;
    Ext->Cursor = VideoPortGetDeviceBase(Ext, Address, INTEL_CURSOR_BYTES, VIDEO_MEMORY_SPACE_MEMORY);

    Low.QuadPart = 0;
    High.QuadPart = 0x7fffffffffULL;
    Boundary.QuadPart = 0;
    Gpu->Blt.MemoryLength = BLT_MEMORY_BYTES;
    Gpu->Blt.Memory = MmAllocateContiguousMemorySpecifyCache(BLT_MEMORY_BYTES, Low, High, Boundary, MmCached);
    if (Gpu->Blt.Memory)
        Gpu->Blt.MemoryPhysical = MmGetPhysicalAddress(Gpu->Blt.Memory).QuadPart;

Common:
    if (VideoPortGetRegistryParameters(Ext, L"OpenGLDriver", FALSE, IntelfbReadString, Ext->OpenGLDriver) != NO_ERROR)
        Ext->OpenGLDriver[0] = 0;
    VideoPortGetRegistryParameters(Ext, L"DisableAcceleration", FALSE, IntelfbReadDword, &Ext->DisableBlt);

    Ext->DrmSetup.Gpu = Gpu;
    Ext->DrmSetup.Generation = Gen12 ? 12 : 8;
    Ext->DrmSetup.DeviceId = *(PUSHORT)(Config + 2);
    Ext->DrmSetup.Revision = Config[8];
    Ext->DrmSetup.Gt3 = !Gen12 && (Ext->DrmSetup.DeviceId & 0xf0) == 0x20;
    Ext->DrmSetup.ApertureBytes = Ext->ApertureLength;

    VP_PRINT("8086:%04x, stolen memory 0x%lx + %lu MB, %lu modes, up to %lux%lu\n",
             *(PUSHORT)(Config + 2), Gpu->StolenBase, Gpu->StolenSize >> 20, Ext->ModeCount,
             Ext->Modes[0].VisScreenWidth, Ext->Modes[0].VisScreenHeight);

    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->EmulatorAccessEntriesContext = 0;
    ConfigInfo->HardwareStateSize = 0;
    ConfigInfo->VdmPhysicalVideoMemoryAddress.QuadPart = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;
    return NO_ERROR;
}

/* Looks at the hotplug pins once a second: interrupts stay off */
static VOID
NTAPI
IntelfbHotplugThread(PVOID Context)
{
    PINTELFB_EXTENSION Ext = Context;
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10000000LL;
    while (KeWaitForSingleObject(&Ext->StopHotplug, Executive, KernelMode, FALSE, &Interval) == STATUS_TIMEOUT)
    {
        ExAcquireFastMutex(&Ext->Lock);
        if (Ext->ModeSet && Ext->PowerState == VideoPowerOn)
            IntelHotplug(&Ext->Gpu);
        ExReleaseFastMutex(&Ext->Lock);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static BOOLEAN
NTAPI
IntelfbInitialize(PVOID Extension)
{
    PINTELFB_EXTENSION Ext = Extension;
    HANDLE Thread;
    ULONG i;

    /* The mode is set by the first IOCTL_VIDEO_SET_CURRENT_MODE */
    for (i = 1; i < INTEL_MAX_OUTPUTS; ++i)
        if (Ext->Gpu.Outputs[i].Type != OutputNone)
            break;
    if (i < INTEL_MAX_OUTPUTS && !Ext->HotplugThread &&
        NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                        IntelfbHotplugThread, Ext)))
    {
        ObReferenceObjectByHandle(Thread, SYNCHRONIZE, NULL, KernelMode, &Ext->HotplugThread, NULL);
        ZwClose(Thread);
    }
    return TRUE;
}

/* REQUESTS ******************************************************************/

static VP_STATUS
IntelfbSetMode(PINTELFB_EXTENSION Ext, ULONG Index)
{
    PVIDEO_MODE_INFORMATION Mode;

    if (Index >= Ext->ModeCount)
        return ERROR_INVALID_PARAMETER;
    Mode = &Ext->Modes[Index];
    if (!Ext->FirmwareScreen &&
        !IntelSetMode(&Ext->Gpu, Mode->VisScreenWidth, Mode->VisScreenHeight, Mode->ScreenStride))
    {
        VP_PRINT("mode %lux%lu failed\n", Mode->VisScreenWidth, Mode->VisScreenHeight);
        return ERROR_INVALID_PARAMETER;
    }
    Ext->CurrentMode = Index;
    Ext->ModeSet = TRUE;
    Ext->PowerState = VideoPowerOn;
    return NO_ERROR;
}

static VP_STATUS
IntelfbBlit(PINTELFB_EXTENSION Ext, const FB_BLIT *Blit, ULONG Length)
{
    BOOLEAN Ok;

    C_ASSERT(sizeof(FB_RECT) == sizeof(LONG[4]));
    if (!Ext->ModeSet || !Ext->Gpu.Blt.Ready)
        return ERROR_DEV_NOT_EXIST;
    if (Length < FIELD_OFFSET(FB_BLIT, Rects) || !Blit->Count || Blit->Count > FB_MAX_RECTS ||
        Length != FIELD_OFFSET(FB_BLIT, Rects) + Blit->Count * sizeof(FB_RECT))
        return ERROR_INVALID_PARAMETER;

    /* What the CPU drew has to be in memory before the GPU reads it */
    KeMemoryBarrier();
    if (Ext->Posting)
        READ_REGISTER_ULONG((PULONG)Ext->Posting);
    if (Blit->Op == FB_BLIT_COPY)
        Ok = IntelBltCopy(&Ext->Gpu, Blit->Dx, Blit->Dy, (const LONG (*)[4])Blit->Rects, Blit->Count);
    else if (Blit->Op == FB_BLIT_FILL)
        Ok = IntelBltFill(&Ext->Gpu, Blit->Color, (const LONG (*)[4])Blit->Rects, Blit->Count);
    else
        Ok = FALSE;
    return Ok ? NO_ERROR : Ext->Gpu.Blt.Ready ? ERROR_INVALID_PARAMETER : ERROR_DEV_NOT_EXIST;
}

static VP_STATUS
IntelfbPointer(PINTELFB_EXTENSION Ext, PVIDEO_REQUEST_PACKET Packet)
{
    PINTEL_GPU Gpu = &Ext->Gpu;

    if (!Ext->Cursor || !Ext->ModeSet)
        return ERROR_INVALID_FUNCTION;
    if (Packet->IoControlCode == IOCTL_VIDEO_DISABLE_POINTER)
        Gpu->CursorOn = FALSE;
    else if (Packet->IoControlCode == IOCTL_VIDEO_SET_POINTER_POSITION)
    {
        PVIDEO_POINTER_POSITION Position = Packet->InputBuffer;

        if (Packet->InputBufferLength < sizeof(*Position))
            return ERROR_INSUFFICIENT_BUFFER;
        Gpu->CursorX = Position->Column;
        Gpu->CursorY = Position->Row;
        Gpu->CursorOn = TRUE;
    }
    else
    {
        PVIDEO_POINTER_ATTRIBUTES Shape = Packet->InputBuffer;

        if (Packet->InputBufferLength < FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels) + INTEL_CURSOR_BYTES ||
            !(Shape->Flags & VIDEO_MODE_COLOR_POINTER) || Shape->Width != INTEL_CURSOR_SIDE ||
            Shape->Height != INTEL_CURSOR_SIDE || Shape->WidthInBytes != INTEL_CURSOR_SIDE * 4)
            return ERROR_INVALID_PARAMETER;
        /* Off while the image changes, or a frame shows half of it */
        Gpu->CursorOn = FALSE;
        IntelCursorUpdate(Gpu);
        WRITE_REGISTER_BUFFER_ULONG(Ext->Cursor, (PULONG)Shape->Pixels, INTEL_CURSOR_BYTES / 4);
        READ_REGISTER_ULONG(Ext->Cursor);
        Gpu->CursorX = Shape->Column;
        Gpu->CursorY = Shape->Row;
        Gpu->CursorOn = Shape->Enable != 0;
    }
    IntelCursorUpdate(Gpu);
    return NO_ERROR;
}

static VP_STATUS
IntelfbMapMemory(PINTELFB_EXTENSION Ext, PVIDEO_REQUEST_PACKET Packet)
{
    PVIDEO_MEMORY Request = Packet->InputBuffer;
    PVIDEO_MEMORY_INFORMATION Info = Packet->OutputBuffer;
    ULONG Space = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;
    PVOID Base;
    VP_STATUS Status;

    if (Packet->InputBufferLength < sizeof(*Request) || Packet->OutputBufferLength < sizeof(*Info))
        return ERROR_INSUFFICIENT_BUFFER;
    Base = Request->RequestedVirtualAddress;
    Info->VideoRamBase = Base;
    Info->VideoRamLength = Ext->Gpu.ScreenLength & ~0xfff;
    Status = VideoPortMapMemory(Ext, Ext->Aperture, &Info->VideoRamLength, &Space, &Info->VideoRamBase);
    if (Status == NO_ERROR)
    {
        Info->FrameBufferBase = Info->VideoRamBase;
        Info->FrameBufferLength = Info->VideoRamLength;
        Packet->StatusBlock->Information = sizeof(*Info);
    }
    return Status;
}

static VP_STATUS
IntelfbReturn(PVIDEO_REQUEST_PACKET Packet, const VOID *Data, ULONG Length)
{
    if (!Packet->OutputBuffer || Packet->OutputBufferLength < Length)
        return ERROR_INSUFFICIENT_BUFFER;
    RtlCopyMemory(Packet->OutputBuffer, Data, Length);
    Packet->StatusBlock->Information = Length;
    return NO_ERROR;
}

/* Runs outside of the display lock: it may take long, and maps memory */
static VP_STATUS
IntelfbDrm(PINTELFB_EXTENSION Ext, PVIDEO_REQUEST_PACKET Packet)
{
    if (!Ext->DrmTried)
    {
        KeWaitForSingleObject(&Ext->DrmLock, Executive, KernelMode, FALSE, NULL);
        if (!Ext->DrmTried)
        {
            if (!Ext->DisableBlt)
                Ext->Drm = IntelDrmCreate(&Ext->DrmSetup);
            KeMemoryBarrier();
            Ext->DrmTried = TRUE;
        }
        KeReleaseMutex(&Ext->DrmLock, FALSE);
    }
    return IntelDrmRequest(Ext->Drm, Packet);
}

static BOOLEAN
NTAPI
IntelfbStartIO(PVOID Extension, PVIDEO_REQUEST_PACKET Packet)
{
    PINTELFB_EXTENSION Ext = Extension;
    VP_STATUS Status;
    ULONG Value;

    Packet->StatusBlock->Information = 0;
    if (Packet->IoControlCode == IOCTL_INTEL_DRM)
    {
        Packet->StatusBlock->Status = IntelfbDrm(Ext, Packet);
        return TRUE;
    }
    ExAcquireFastMutex(&Ext->Lock);
    switch (Packet->IoControlCode)
    {
        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
        {
            VIDEO_NUM_MODES Modes = {Ext->ModeCount, sizeof(VIDEO_MODE_INFORMATION)};

            Status = IntelfbReturn(Packet, &Modes, sizeof(Modes));
            break;
        }

        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
            Status = IntelfbReturn(Packet, Ext->Modes, Ext->ModeCount * sizeof(VIDEO_MODE_INFORMATION));
            break;

        case IOCTL_VIDEO_QUERY_CURRENT_MODE:
            Status = IntelfbReturn(Packet, &Ext->Modes[Ext->CurrentMode], sizeof(VIDEO_MODE_INFORMATION));
            break;

        case IOCTL_VIDEO_SET_CURRENT_MODE:
            if (Packet->InputBufferLength < sizeof(VIDEO_MODE))
                Status = ERROR_INSUFFICIENT_BUFFER;
            else
                Status = IntelfbSetMode(Ext, ((PVIDEO_MODE)Packet->InputBuffer)->RequestedMode &
                                             ~(VIDEO_MODE_NO_ZERO_MEMORY | VIDEO_MODE_MAP_MEM_LINEAR));
            break;

        case IOCTL_VIDEO_RESET_DEVICE:
            Ext->Gpu.CursorOn = FALSE;
            if (!Ext->FirmwareScreen)
                IntelCursorUpdate(&Ext->Gpu);
            Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
            Status = IntelfbMapMemory(Ext, Packet);
            break;

        case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
            if (Packet->InputBufferLength < sizeof(VIDEO_MEMORY))
                Status = ERROR_INSUFFICIENT_BUFFER;
            else
                Status = VideoPortUnmapMemory(Ext, ((PVIDEO_MEMORY)Packet->InputBuffer)->RequestedVirtualAddress,
                                              NULL);
            break;

        case IOCTL_VIDEO_SET_POINTER_ATTR:
        case IOCTL_VIDEO_SET_POINTER_POSITION:
        case IOCTL_VIDEO_DISABLE_POINTER:
            Status = IntelfbPointer(Ext, Packet);
            break;

        case IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES:
        {
            VIDEO_POINTER_CAPABILITIES Caps = {0};

            /* The plane shows ARGB images; GDI draws pointers that invert */
            if (Ext->Cursor)
            {
                Caps.Flags = VIDEO_MODE_COLOR_POINTER;
                Caps.MaxWidth = Caps.MaxHeight = INTEL_CURSOR_SIDE;
            }
            Status = IntelfbReturn(Packet, &Caps, sizeof(Caps));
            break;
        }

        case IOCTL_FB_QUERY_UPLOAD:
            Value = 0;                  /* blits, but no uploads */
            Status = IntelfbReturn(Packet, &Value, sizeof(Value));
            break;

        case IOCTL_FB_QUERY_BLIT:
            Value = Ext->ModeSet && !Ext->DisableBlt && !Ext->FirmwareScreen && IntelBltInit(&Ext->Gpu) ?
                    FB_BLIT_COPY | FB_BLIT_FILL : 0;
            Status = IntelfbReturn(Packet, &Value, sizeof(Value));
            break;

        case IOCTL_FB_BLIT:
            Status = IntelfbBlit(Ext, Packet->InputBuffer, Packet->InputBufferLength);
            break;

        case IOCTL_FB_QUERY_OPENGL:
            Status = Ext->OpenGLDriver[0] ?
                     IntelfbReturn(Packet, Ext->OpenGLDriver, sizeof(FB_OPENGL_DRIVER)) : ERROR_INVALID_FUNCTION;
            break;

        case IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS:
        {
            UCHAR Levels[21], i;

            if (Ext->Gpu.Outputs[0].Type != OutputEdp || !Ext->Gpu.Outputs[0].Connected)
            {
                Status = ERROR_INVALID_FUNCTION;
                break;
            }
            for (i = 0; i < sizeof(Levels); ++i)
                Levels[i] = i * 5;
            Status = IntelfbReturn(Packet, Levels, sizeof(Levels));
            break;
        }

        case IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS:
        {
            DISPLAY_BRIGHTNESS Now = {DISPLAYPOLICY_BOTH, Ext->Gpu.Brightness, Ext->Gpu.Brightness};

            Status = Ext->Gpu.Outputs[0].Connected && Ext->Gpu.Outputs[0].Type == OutputEdp ?
                     IntelfbReturn(Packet, &Now, sizeof(Now)) : ERROR_INVALID_FUNCTION;
            break;
        }

        case IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS:
        {
            PDISPLAY_BRIGHTNESS New = Packet->InputBuffer;

            if (Ext->Gpu.Outputs[0].Type != OutputEdp || !Ext->Gpu.Outputs[0].Connected)
                Status = ERROR_INVALID_FUNCTION;
            else if (Packet->InputBufferLength < sizeof(*New))
                Status = ERROR_INSUFFICIENT_BUFFER;
            else if (New->ucDisplayPolicy > DISPLAYPOLICY_BOTH || New->ucACBrightness > 100 ||
                     New->ucDCBrightness > 100)
                Status = ERROR_INVALID_PARAMETER;
            else
            {
                if (New->ucDisplayPolicy & DISPLAYPOLICY_AC)
                    IntelSetBrightness(&Ext->Gpu, New->ucACBrightness);
                else if (New->ucDisplayPolicy & DISPLAYPOLICY_DC)
                    IntelSetBrightness(&Ext->Gpu, New->ucDCBrightness);
                Status = NO_ERROR;
            }
            break;
        }

        default:
            Status = ERROR_INVALID_FUNCTION;
    }
    ExReleaseFastMutex(&Ext->Lock);
    Packet->StatusBlock->Status = Status;
    return TRUE;
}

/* Called for a blue screen: the boot video driver draws on the firmware's framebuffer */
static BOOLEAN
NTAPI
IntelfbResetHw(PVOID Extension, ULONG Columns, ULONG Rows)
{
    PINTELFB_EXTENSION Ext = Extension;

    UNREFERENCED_PARAMETER(Columns);
    UNREFERENCED_PARAMETER(Rows);
    if (Ext->Gpu.Regs && Ext->ModeSet && !Ext->FirmwareScreen)
        IntelRestoreFirmware(&Ext->Gpu);
    return FALSE;
}

/* One monitor child for each output that is connected, with its EDID */
static VP_STATUS
NTAPI
IntelfbGetVideoChildDescriptor(PVOID Extension, PVIDEO_CHILD_ENUM_INFO Info, PVIDEO_CHILD_TYPE ChildType,
                               PUCHAR Descriptor, PULONG Uid, PULONG Unused)
{
    PINTELFB_EXTENSION Ext = Extension;
    const INTEL_OUTPUT *Output;

    if (!Info || Info->Size < sizeof(*Info) || !ChildType || !Uid || !Unused)
        return VIDEO_ENUM_INVALID_DEVICE;
    *Unused = 0;
    if (Info->ChildIndex == DISPLAY_ADAPTER_HW_ID)
    {
        *ChildType = VideoChip;
        *Uid = DISPLAY_ADAPTER_HW_ID;
        return VIDEO_ENUM_MORE_DEVICES;
    }
    if (!Info->ChildIndex)
        return VIDEO_ENUM_INVALID_DEVICE;       /* an ACPI device */
    if (Info->ChildIndex > INTEL_MAX_OUTPUTS)
        return VIDEO_ENUM_NO_MORE_DEVICES;

    Output = &Ext->Gpu.Outputs[Info->ChildIndex - 1];
    if (!Output->Connected)
        return VIDEO_ENUM_INVALID_DEVICE;
    if (Descriptor)
    {
        RtlZeroMemory(Descriptor, Info->ChildDescriptorSize);
        if (Output->HasEdid)
            RtlCopyMemory(Descriptor, Output->Edid, min(Info->ChildDescriptorSize, sizeof(Output->Edid)));
    }
    *ChildType = Monitor;
    *Uid = Info->ChildIndex;
    return VIDEO_ENUM_MORE_DEVICES;
}

static VP_STATUS
NTAPI
IntelfbGetPowerState(PVOID Extension, ULONG HwId, PVIDEO_POWER_MANAGEMENT Power)
{
    UNREFERENCED_PARAMETER(HwId);
    Power->DPMSVersion = 0x100;
    if (Power->PowerState == VideoPowerUnspecified)
        Power->PowerState = ((PINTELFB_EXTENSION)Extension)->PowerState;
    return NO_ERROR;
}

static VP_STATUS
NTAPI
IntelfbSetPowerState(PVOID Extension, ULONG HwId, PVIDEO_POWER_MANAGEMENT Power)
{
    PINTELFB_EXTENSION Ext = Extension;
    VIDEO_POWER_STATE State = Power->PowerState;
    BOOLEAN On = State == VideoPowerOn;
    VP_STATUS Status = NO_ERROR;

    UNREFERENCED_PARAMETER(HwId);
    if (State < VideoPowerOn || State > VideoPowerShutdown)
        return NO_ERROR;                /* nothing to do for the others */
    /* The firmware needs a lit panel when the machine restarts from here */
    if (State == VideoPowerShutdown || Ext->FirmwareScreen)
        return NO_ERROR;

    ExAcquireFastMutex(&Ext->Lock);
    if (Ext->ModeSet && On != (Ext->PowerState == VideoPowerOn))
    {
        if (On)
        {
            PVIDEO_MODE_INFORMATION Mode = &Ext->Modes[Ext->CurrentMode];

            if (!IntelSetMode(&Ext->Gpu, Mode->VisScreenWidth, Mode->VisScreenHeight, Mode->ScreenStride))
                Status = ERROR_DEV_NOT_EXIST;
        }
        else
            IntelScreenOff(&Ext->Gpu);
    }
    if (Status == NO_ERROR)
        Ext->PowerState = State;
    ExReleaseFastMutex(&Ext->Lock);
    return Status;
}

ULONG
NTAPI
DriverEntry(PVOID Context1, PVOID Context2)
{
    VIDEO_HW_INITIALIZATION_DATA Init;

    RtlZeroMemory(&Init, sizeof(Init));
    Init.HwInitDataSize = sizeof(Init);
    Init.AdapterInterfaceType = PCIBus;
    Init.HwFindAdapter = IntelfbFindAdapter;
    Init.HwInitialize = IntelfbInitialize;
    Init.HwStartIO = IntelfbStartIO;
    Init.HwResetHw = IntelfbResetHw;
    Init.HwGetPowerState = IntelfbGetPowerState;
    Init.HwSetPowerState = IntelfbSetPowerState;
    Init.HwGetVideoChildDescriptor = IntelfbGetVideoChildDescriptor;
    Init.HwDeviceExtensionSize = sizeof(INTELFB_EXTENSION);
    return VideoPortInitialize(Context1, Context2, &Init, NULL);
}
