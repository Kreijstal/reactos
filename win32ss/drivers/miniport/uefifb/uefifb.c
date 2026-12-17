/*
 * PROJECT:     ReactOS UEFI GOP Framebuffer Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Videoport miniport that exposes the firmware-provided GOP
 *              linear framebuffer (preserved by ntoskrnl across the loader
 *              handoff) to the framebuf.dll display driver.
 * COPYRIGHT:   Copyright 2026 Ahmed Arif <arif193@gmail.com>
 *
 * This driver is intentionally non-PnP: the GOP framebuffer is a pre-boot
 * firmware resource, not a bus-enumerated device.
 */

#include "uefifb.h"
#include "../../displays/framebuf/opengl.h"
#include "../nouveau/nouveau_opengl.h"

/* The shared extension first (framebuffer.c expects it there), then the
 * OpenGL ICD that the device key names (uefifb.inf: RosMesa). */
typedef struct
{
    UEFIFB_DEVICE_EXTENSION Fb;
    WCHAR OpenGLDriver[FB_OPENGL_NAME_CHARS];
} UEFIFB_DRIVER_EXTENSION;

/* PUBLIC AND PRIVATE FUNCTIONS ***********************************************/

static VP_STATUS NTAPI
UefiFbReadOpenGl(PVOID Device, PVOID Context, PWSTR Name, PVOID Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Name);
    return NvOpenGlName(Context, Data, Length) ? NO_ERROR : ERROR_INVALID_PARAMETER;
}

static VP_STATUS NTAPI
UefiFbDriverFindAdapter(
    _In_ PVOID HwDeviceExtension,
    _In_ PVOID HwContext,
    _In_ PWSTR ArgumentString,
    _Inout_ PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    _Out_ PUCHAR Again)
{
    UEFIFB_DRIVER_EXTENSION *Dev = HwDeviceExtension;
    VP_STATUS Status;

    Status = UefiFbFindAdapter(&Dev->Fb, HwContext, ArgumentString, ConfigInfo, Again);
    Dev->OpenGLDriver[0] = 0;
    if (Status == NO_ERROR &&
        VideoPortGetRegistryParameters(Dev, L"OpenGLDriver", FALSE, UefiFbReadOpenGl,
                                       Dev->OpenGLDriver) != NO_ERROR)
        Dev->OpenGLDriver[0] = 0;
    return Status;
}

/* framebuf asks which ICD to name to opengl32 (displays/framebuf/opengl.h). */
static BOOLEAN NTAPI
UefiFbDriverStartIO(
    _In_ PVOID HwDeviceExtension,
    _In_ PVIDEO_REQUEST_PACKET RequestPacket)
{
    UEFIFB_DRIVER_EXTENSION *Dev = HwDeviceExtension;
    BOOLEAN Small;

    if (RequestPacket->IoControlCode != IOCTL_FB_QUERY_OPENGL)
        return UefiFbStartIO(&Dev->Fb, RequestPacket);
    RequestPacket->StatusBlock->Information =
        NvOpenGlQuery(Dev->OpenGLDriver, RequestPacket->OutputBuffer,
                      RequestPacket->OutputBufferLength, &Small);
    RequestPacket->StatusBlock->Status = Small ? ERROR_INSUFFICIENT_BUFFER : NO_ERROR;
    return TRUE;
}

ULONG
NTAPI
DriverEntry(
    _In_ PVOID Context1,
    _In_ PVOID Context2)
{
    VIDEO_HW_INITIALIZATION_DATA InitData;

    VideoPortZeroMemory(&InitData, sizeof(InitData));
    InitData.HwInitDataSize = sizeof(VIDEO_HW_INITIALIZATION_DATA);
    InitData.StartingDeviceNumber = 0;
    InitData.AdapterInterfaceType = Internal;
    InitData.HwFindAdapter = UefiFbDriverFindAdapter;
    InitData.HwInitialize = UefiFbInitialize;
    InitData.HwStartIO = UefiFbDriverStartIO;
    InitData.HwResetHw = UefiFbResetHw;
    InitData.HwGetPowerState = UefiFbGetPowerState;
    InitData.HwSetPowerState = UefiFbSetPowerState;
    /*
     * The firmware framebuffer is not bus-enumerated, so no child descriptor
     * callback is needed - videoport will not try to enumerate monitors.
     */
    InitData.HwGetVideoChildDescriptor = NULL;
    InitData.HwDeviceExtensionSize = sizeof(UEFIFB_DRIVER_EXTENSION);

    return VideoPortInitialize(Context1, Context2, &InitData, NULL);
}

/*
 * Headless fallback geometry. A modest, universally-supported mode keeps the
 * contiguous RAM allocation small (~3 MiB) while still giving the desktop a
 * usable surface. Nothing scans this buffer out, so the exact resolution is
 * cosmetic - bump it here if a larger off-screen desktop is wanted.
 */
#define UEFIFB_HEADLESS_WIDTH  1024
#define UEFIFB_HEADLESS_HEIGHT 768
#define UEFIFB_HEADLESS_BPP    32

/*
 * Synthesise an off-screen framebuffer backed by ordinary RAM. Used when the
 * firmware exposed no usable GOP framebuffer (e.g. no display was attached at
 * power-on, so the firmware never allocated one). Presenting a valid adapter -
 * rather than declining - mirrors how Windows always keeps a basic display
 * adapter present, and prevents win32k from bugchecking
 * VIDEO_DRIVER_INIT_FAILURE (0xB4) on a machine that would otherwise have zero
 * display devices.
 */
static
VP_STATUS
UefiFbInitHeadlessFallback(
    _Inout_ PUEFIFB_DEVICE_EXTENSION DeviceExtension)
{
    const ULONG Width = UEFIFB_HEADLESS_WIDTH;
    const ULONG Height = UEFIFB_HEADLESS_HEIGHT;
    const ULONG BytesPerPixel = UEFIFB_HEADLESS_BPP / 8;
    const ULONG Pitch = Width * BytesPerPixel;
    const SIZE_T SizeInBytes = (SIZE_T)Pitch * Height;
    PHYSICAL_ADDRESS Low, High, Boundary;
    PVOID Buffer;

    Low.QuadPart = 0;
    High.QuadPart = (LONGLONG)-1;   /* any RAM; videoport maps it 64-bit safe */
    Boundary.QuadPart = 0;

    /*
     * Write-combined to match videoport's P6CACHE mapping of these same pages;
     * a cached alias here would be a mismatched-attribute alias on ARM64.
     */
    Buffer = MmAllocateContiguousMemorySpecifyCache(SizeInBytes,
                                                    Low,
                                                    High,
                                                    Boundary,
                                                    MmWriteCombined);
    if (Buffer == NULL)
    {
        VideoPortDebugPrint(Error,
            "UefiFb: headless framebuffer alloc (%lu bytes) failed\n",
            (ULONG)SizeInBytes);
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    VideoPortZeroMemory(Buffer, (ULONG)SizeInBytes);

    DeviceExtension->HeadlessBuffer = Buffer;
    DeviceExtension->FrameBufferPhysical = MmGetPhysicalAddress(Buffer);
    DeviceExtension->FrameBufferSize = (ULONG)SizeInBytes;
    DeviceExtension->ScreenWidth = Width;
    DeviceExtension->ScreenHeight = Height;
    DeviceExtension->PixelsPerScanLine = Width;
    DeviceExtension->BitsPerPixel = UEFIFB_HEADLESS_BPP;
    DeviceExtension->RedMask = 0x00FF0000;
    DeviceExtension->GreenMask = 0x0000FF00;
    DeviceExtension->BlueMask = 0x000000FF;
    DeviceExtension->ReservedMask = 0xFF000000;
    DeviceExtension->BytesPerScanLine = Pitch;
    DeviceExtension->MappedFrameBuffer = NULL;
    DeviceExtension->CurrentMode = 0;

    VideoPortDebugPrint(Info,
        "UefiFb: no firmware framebuffer; synthesised %lux%lu headless RAM "
        "surface at 0x%I64x\n",
        Width, Height, DeviceExtension->FrameBufferPhysical.QuadPart);

    return NO_ERROR;
}

VP_STATUS
NTAPI
UefiFbFindAdapter(
    _In_ PVOID HwDeviceExtension,
    _In_ PVOID HwContext,
    _In_ PWSTR ArgumentString,
    _Inout_ PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    _Out_ PUCHAR Again)
{
    PUEFIFB_DEVICE_EXTENSION DeviceExtension =
        (PUEFIFB_DEVICE_EXTENSION)HwDeviceExtension;
    LOADER_PARAMETER_FRAMEBUFFER FbInfo;
    ULONG BytesPerPixel;
    ULONGLONG VisibleFrameBufferSize;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;

    VideoPortZeroMemory(DeviceExtension, sizeof(*DeviceExtension));

    if (ConfigInfo->Length < sizeof(VIDEO_PORT_CONFIG_INFO))
        return ERROR_INVALID_PARAMETER;

    /*
     * Prefer the real firmware framebuffer when the loader handed one off.
     * When it did not - a headless boot where no display was attached at
     * power-on, so the firmware never allocated a GOP framebuffer - fall back
     * to an off-screen RAM surface so a display device still exists. Declining
     * here instead leaves the machine with zero display adapters, which
     * bugchecks win32k with VIDEO_DRIVER_INIT_FAILURE (0xB4).
     */
    if (!InbvGetGopFrameBufferInfo(&FbInfo) ||
        FbInfo.FrameBufferBase.QuadPart == 0 ||
        FbInfo.FrameBufferSize == 0 ||
        FbInfo.HorizontalResolution == 0 ||
        FbInfo.VerticalResolution == 0 ||
        FbInfo.PixelsPerScanLine == 0 ||
        FbInfo.PixelFormat == 0)
    {
        if (UefiFbInitHeadlessFallback(DeviceExtension) != NO_ERROR)
            return ERROR_DEV_NOT_EXIST;
        goto Configured;
    }

    BytesPerPixel = (FbInfo.PixelFormat + 7) / 8;
    VisibleFrameBufferSize =
        (ULONGLONG)FbInfo.VerticalResolution *
        FbInfo.PixelsPerScanLine *
        BytesPerPixel;
    if (VisibleFrameBufferSize == 0 ||
        VisibleFrameBufferSize > FbInfo.FrameBufferSize)
    {
        VideoPortDebugPrint(Error,
            "UefiFb: visible size 0x%I64x exceeds aperture 0x%lx, "
            "using headless surface\n",
            VisibleFrameBufferSize,
            FbInfo.FrameBufferSize);
        if (UefiFbInitHeadlessFallback(DeviceExtension) != NO_ERROR)
            return ERROR_DEV_NOT_EXIST;
        goto Configured;
    }

    UefiFbConfigure(DeviceExtension, &FbInfo, (ULONG)VisibleFrameBufferSize);

    VideoPortDebugPrint(Info,
        "UefiFb: %lux%lu@%lubpp at 0x%I64x (%lu bytes visible)\n",
        DeviceExtension->ScreenWidth,
        DeviceExtension->ScreenHeight,
        DeviceExtension->BitsPerPixel,
        DeviceExtension->FrameBufferPhysical.QuadPart,
        DeviceExtension->FrameBufferSize);

Configured:
    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntriesContext = 0;
    ConfigInfo->HardwareStateSize = 0;
    ConfigInfo->VdmPhysicalVideoMemoryAddress = DeviceExtension->FrameBufferPhysical;
    ConfigInfo->VdmPhysicalVideoMemoryLength = DeviceExtension->FrameBufferSize;

    return NO_ERROR;
}
