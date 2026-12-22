/*
 * PROJECT:     ReactOS AMD Radeon ATOM-BIOS Framebuffer Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Videoport miniport shell: PCI probing, BAR mapping, the
 *              framebuf.dll IOCTL surface, and the AtomBIOS bring-up
 *              orchestration.  Modelled on uefifb (IOCTL surface) and
 *              virtgpu (PCI plumbing); the hardware knowledge is ported
 *              from the Linux v6.6 radeon driver.
 * COPYRIGHT:   Copyright 2026 Kreijstal <elektrischrainbow@gmail.com>
 *
 * Safety contract: if anything in the bring-up path fails, HwFindAdapter
 * returns ERROR_DEV_NOT_EXIST so the VBE/VGA fallback still drives the box.
 * A Radeon owner must never end up with a black screen because of a bug in
 * this driver.
 */

#include "radeon.h"
#include "drm/rdrm_proto.h"
#include "../../displays/framebuf/cursor.h"
#include "../../displays/framebuf/opengl.h"

/* Service key + "\\Parameters", captured in DriverEntry. */
static WCHAR RadeonServiceKeyBuffer[256];
static UNICODE_STRING RadeonServiceKey;

/* Default modes (VESA DMT timings) offered when no panel is present.
 * The native panel mode replaces this list on laptop panels. */
static const RADEONFB_TIMING RadeonDefaultTimings[] =
{
    /* 1024x768@60: 65MHz */
    { 65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806,
      RADEONFB_MODE_FLAG_NHSYNC | RADEONFB_MODE_FLAG_NVSYNC },
    /* 1280x1024@60: 108MHz */
    { 108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, 0 },
    /* 1366x768@60: 85.5MHz */
    { 85500, 1366, 1436, 1579, 1792, 768, 771, 774, 798, 0 },
    /* 1920x1080@60: 148.5MHz */
    { 148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 0 },
};

/* Supported PCI device ids, transcribed from Linux v6.6
 * include/drm/drm_pciids.h (radeon_PCI_IDS).  Only families whose display
 * paths this driver actually ports (ARUBA DCE6.1, OLAND DCE6.4) plus the
 * display-less HAINAN parts that share the X550DP board. */
typedef struct _RADEONFB_PCI_ID
{
    USHORT DeviceId;
    USHORT Family;
    ULONG Flags;
} RADEONFB_PCI_ID;

static const RADEONFB_PCI_ID RadeonPciIds[] =
{
    /* Oland (DCE 6.4) */
    { 0x6600, CHIP_OLAND, 0 },
    { 0x6601, CHIP_OLAND, 0 },
    { 0x6602, CHIP_OLAND, 0 },
    { 0x6603, CHIP_OLAND, 0 },
    { 0x6604, CHIP_OLAND, 0 },
    { 0x6605, CHIP_OLAND, 0 },
    { 0x6606, CHIP_OLAND, 0 },
    { 0x6607, CHIP_OLAND, 0 },
    { 0x6608, CHIP_OLAND, 0 },
    { 0x6610, CHIP_OLAND, 0 },
    { 0x6611, CHIP_OLAND, 0 },
    { 0x6613, CHIP_OLAND, 0 },
    { 0x6617, CHIP_OLAND, 0 },
    { 0x6620, CHIP_OLAND, 0 },
    { 0x6621, CHIP_OLAND, 0 },
    { 0x6623, CHIP_OLAND, 0 },
    { 0x6631, CHIP_OLAND, 0 },
    /* Hainan (Mars/Sun; NO display block - claimed as an off-screen
     * surface so the render-only companion GPU of PX laptops gets a
     * driver instead of an error bang) */
    { 0x6660, CHIP_HAINAN, 0 },
    { 0x6663, CHIP_HAINAN, 0 },
    { 0x6664, CHIP_HAINAN, 0 },
    { 0x6665, CHIP_HAINAN, 0 },
    { 0x6667, CHIP_HAINAN, 0 },
    { 0x666F, CHIP_HAINAN, 0 },
    /* Aruba (Trinity/Richland APUs, DCE 6.1) */
    { 0x9900, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9901, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9903, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9904, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9905, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9906, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9907, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9908, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9909, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x990A, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x990B, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x990C, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x990D, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x990E, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x990F, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9910, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9913, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9917, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9918, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9919, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9990, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9991, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9992, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9993, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9994, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9995, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9996, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9997, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9998, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x9999, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x999A, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x999B, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x999C, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x999D, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x99A0, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x99A2, CHIP_ARUBA, RADEONFB_IS_IGP },
    { 0x99A4, CHIP_ARUBA, RADEONFB_IS_IGP },
};

/* REGISTER ACCESS ***********************************************************/

/* Port of r100_mm_rreg/wreg: direct for registers inside the mapped
 * aperture, MM_INDEX/MM_DATA indirection beyond it. */
ULONG
RadeonRegRead(
    _In_ PRADEONFB_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Reg)
{
    if (Reg < DeviceExtension->RmmioLength)
    {
        return VideoPortReadRegisterUlong(
            (PULONG)(DeviceExtension->Rmmio + Reg));
    }

    VideoPortWriteRegisterUlong(
        (PULONG)(DeviceExtension->Rmmio + RADEON_MM_INDEX), Reg);
    return VideoPortReadRegisterUlong(
        (PULONG)(DeviceExtension->Rmmio + RADEON_MM_DATA));
}

VOID
RadeonRegWrite(
    _In_ PRADEONFB_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Reg,
    _In_ ULONG Value)
{
    if (Reg < DeviceExtension->RmmioLength)
    {
        VideoPortWriteRegisterUlong(
            (PULONG)(DeviceExtension->Rmmio + Reg), Value);
        return;
    }

    VideoPortWriteRegisterUlong(
        (PULONG)(DeviceExtension->Rmmio + RADEON_MM_INDEX), Reg);
    VideoPortWriteRegisterUlong(
        (PULONG)(DeviceExtension->Rmmio + RADEON_MM_DATA), Value);
}

/* Linux radeon_device.c cail_reg_* callbacks. ATOM supplies DWORD
 * indices, while RadeonReg* and MM_INDEX take byte offsets. Without a
 * PCI I/O mapping the interpreter's IIO path uses the same callbacks. */
static uint32_t
RadeonCailRegRead(struct card_info *Card, uint32_t Reg)
{
    return RadeonRegRead((PRADEONFB_DEVICE_EXTENSION)Card->dev, Reg * 4);
}

static void
RadeonCailRegWrite(struct card_info *Card, uint32_t Reg, uint32_t Value)
{
    RadeonRegWrite((PRADEONFB_DEVICE_EXTENSION)Card->dev, Reg * 4, Value);
}

/* MC indirect access, port of rv515_mc_rreg/wreg (rv515.c) - the accessor
 * radeon_asic.c installs for every family >= RV515. */
static uint32_t
RadeonCailMcRead(struct card_info *Card, uint32_t Reg)
{
    PRADEONFB_DEVICE_EXTENSION DeviceExtension = Card->dev;
    uint32_t Value;

    RadeonRegWrite(DeviceExtension, MC_IND_INDEX, 0x7f0000 | (Reg & 0xffff));
    Value = RadeonRegRead(DeviceExtension, MC_IND_DATA);
    RadeonRegWrite(DeviceExtension, MC_IND_INDEX, 0);
    return Value;
}

static void
RadeonCailMcWrite(struct card_info *Card, uint32_t Reg, uint32_t Value)
{
    PRADEONFB_DEVICE_EXTENSION DeviceExtension = Card->dev;

    RadeonRegWrite(DeviceExtension, MC_IND_INDEX, 0xff0000 | (Reg & 0xffff));
    RadeonRegWrite(DeviceExtension, MC_IND_DATA, Value);
    RadeonRegWrite(DeviceExtension, MC_IND_INDEX, 0);
}

/* No PLL indirect accessor exists for r5xx+ families (radeon_asic.c leaves
 * radeon_invalid_rreg installed); DCE6 command tables do not use ATOM_ARG_PLL. */
static uint32_t
RadeonCailPllRead(struct card_info *Card, uint32_t Reg)
{
    UNREFERENCED_PARAMETER(Card);
    VideoPortDebugPrint(Error,
        "radeonfb: unexpected ATOM PLL read (reg 0x%x)\n", Reg);
    return 0;
}

static void
RadeonCailPllWrite(struct card_info *Card, uint32_t Reg, uint32_t Value)
{
    UNREFERENCED_PARAMETER(Card);
    VideoPortDebugPrint(Error,
        "radeonfb: unexpected ATOM PLL write (reg 0x%x val 0x%x)\n",
        Reg, Value);
}

/* DRIVER ENTRY **************************************************************/

/* VideoPortInitialize requires a child callback for PnP detection.
 * A legacy vendor-only probe can select the AMD host bridge first. */
static VP_STATUS
NTAPI
RadeonGetVideoChildDescriptor(
    _In_ PVOID HwDeviceExtension,
    _In_ PVIDEO_CHILD_ENUM_INFO Info,
    _Out_ PVIDEO_CHILD_TYPE ChildType,
    _Out_ PUCHAR Descriptor,
    _Out_ PULONG Uid,
    _Out_ PULONG Unused)
{
    PRADEONFB_DEVICE_EXTENSION DeviceExtension = HwDeviceExtension;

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
        return VIDEO_ENUM_INVALID_DEVICE;
    if (Info->ChildIndex != 1 || !DeviceExtension->HasOutput)
        return VIDEO_ENUM_NO_MORE_DEVICES;

    /* Expose the single selected output without inventing an EDID. */
    if (Descriptor)
        VideoPortZeroMemory(Descriptor, Info->ChildDescriptorSize);
    *ChildType = Monitor;
    *Uid = 1;
    return VIDEO_ENUM_MORE_DEVICES;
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
    InitData.AdapterInterfaceType = PCIBus;
    InitData.HwFindAdapter = RadeonFindAdapter;
    InitData.HwInitialize = RadeonInitialize;
    InitData.HwStartIO = RadeonStartIO;
    InitData.HwResetHw = RadeonResetHw;
    InitData.HwGetPowerState = RadeonGetPowerState;
    InitData.HwSetPowerState = RadeonSetPowerState;
    InitData.HwGetVideoChildDescriptor = RadeonGetVideoChildDescriptor;
    InitData.HwDeviceExtensionSize = sizeof(RADEONFB_DEVICE_EXTENSION);

    /* Context2 is the service key; keep it for Parameters (RadeonQueryParameters). */
    RadeonServiceKey.Buffer = RadeonServiceKeyBuffer;
    RadeonServiceKey.MaximumLength = sizeof(RadeonServiceKeyBuffer);
    if (!Context2 || !NT_SUCCESS(RtlAppendUnicodeStringToString(&RadeonServiceKey, Context2)) ||
        !NT_SUCCESS(RtlAppendUnicodeToString(&RadeonServiceKey, L"\\Parameters")))
        RadeonServiceKey.Length = 0;

    return VideoPortInitialize(Context1, Context2, &InitData, NULL);
}

/* ADAPTER PROBING ***********************************************************/

static const RADEONFB_PCI_ID *
RadeonLookupPciId(
    _In_ USHORT DeviceId)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(RadeonPciIds); i++)
    {
        if (RadeonPciIds[i].DeviceId == DeviceId)
            return &RadeonPciIds[i];
    }
    return NULL;
}

/*
 * Decode the six type-0 BARs from raw config space and pair them with the
 * lengths videoprt reported in the claimed access ranges (matched by base
 * address, like virtgpu does).
 */
static BOOLEAN
RadeonCaptureBars(
    _Inout_ PRADEONFB_DEVICE_EXTENSION DeviceExtension,
    _In_ PPCI_COMMON_CONFIG PciConfig,
    _In_reads_(RangeCount) PVIDEO_ACCESS_RANGE Ranges,
    _In_ ULONG RangeCount)
{
    PHYSICAL_ADDRESS BarBase[PCI_TYPE0_ADDRESSES];
    BOOLEAN BarIsMem[PCI_TYPE0_ADDRESSES];
    BOOLEAN BarValid[PCI_TYPE0_ADDRESSES];
    ULONG BarLength[PCI_TYPE0_ADDRESSES];
    ULONG Bar, i;

    VideoPortZeroMemory(BarBase, sizeof(BarBase));
    VideoPortZeroMemory(BarIsMem, sizeof(BarIsMem));
    VideoPortZeroMemory(BarValid, sizeof(BarValid));
    VideoPortZeroMemory(BarLength, sizeof(BarLength));

    for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
    {
        ULONG Raw = PciConfig->u.type0.BaseAddresses[Bar];

        if (Raw == 0)
            continue;

        if (Raw & PCI_ADDRESS_IO_SPACE)
        {
            BarValid[Bar] = TRUE;
            BarIsMem[Bar] = FALSE;
            BarBase[Bar].QuadPart = Raw & PCI_ADDRESS_IO_ADDRESS_MASK;
        }
        else
        {
            BarValid[Bar] = TRUE;
            BarIsMem[Bar] = TRUE;
            BarBase[Bar].LowPart = Raw & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
            if ((Raw & PCI_ADDRESS_MEMORY_TYPE_MASK) == PCI_TYPE_64BIT &&
                (Bar + 1) < PCI_TYPE0_ADDRESSES)
            {
                BarBase[Bar].HighPart =
                    PciConfig->u.type0.BaseAddresses[Bar + 1];
                /* The next slot is the high half, not a BAR */
                Bar++;
            }
        }
    }

    /* Pair each BAR with the videoprt-reported range length */
    for (Bar = 0; Bar < PCI_TYPE0_ADDRESSES; Bar++)
    {
        if (!BarValid[Bar] || BarBase[Bar].QuadPart == 0)
            continue;

        for (i = 0; i < RangeCount; i++)
        {
            if (Ranges[i].RangeLength != 0 &&
                Ranges[i].RangeStart.QuadPart == BarBase[Bar].QuadPart &&
                (Ranges[i].RangeInIoSpace != 0) == !BarIsMem[Bar])
            {
                BarLength[Bar] = Ranges[i].RangeLength;
                break;
            }
        }
    }

    /* Frame buffer aperture: BAR 0 (64-bit on these parts).
     * Register aperture: BAR slot 2 (family < CHIP_BONAIRE, see
     * radeon_device.c rmmio_base selection). */
    if (!BarValid[0] || !BarIsMem[0] || BarBase[0].QuadPart == 0)
        return FALSE;
    if (!BarValid[2] || !BarIsMem[2] || BarBase[2].QuadPart == 0)
        return FALSE;

    DeviceExtension->FbPhysical = BarBase[0];
    DeviceExtension->FbBarLength = BarLength[0];
    DeviceExtension->RmmioPhysical = BarBase[2];
    DeviceExtension->RmmioLength = BarLength[2];
    DeviceExtension->AssignedBars = BarLength[0] != 0 && BarLength[2] != 0;

    /* If videoprt didn't report a length (legacy path), fall back to the
     * architectural minimum register aperture so MM_INDEX indirection
     * covers the rest. */
    if (DeviceExtension->RmmioLength == 0)
        DeviceExtension->RmmioLength = 0x40000;
    if (DeviceExtension->FbBarLength == 0)
        DeviceExtension->FbBarLength = RADEONFB_MAX_FB_MAP;

    return TRUE;
}

static VOID
RadeonEnablePciDecodes(
    _Inout_ PRADEONFB_DEVICE_EXTENSION DeviceExtension,
    _In_ PPCI_COMMON_CONFIG PciConfig)
{
    USHORT Command;

    Command = PciConfig->Command |
              PCI_ENABLE_MEMORY_SPACE |
              PCI_ENABLE_IO_SPACE |
              PCI_ENABLE_BUS_MASTER;

    VideoPortSetBusData(DeviceExtension,
                        PCIConfiguration,
                        DeviceExtension->PciSlot,
                        &Command,
                        FIELD_OFFSET(PCI_COMMON_CONFIG, Command),
                        sizeof(Command));
}

static VOID
RadeonBuildModeInfo(
    _Inout_ PRADEONFB_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Index)
{
    PRADEONFB_TIMING Timing = &DeviceExtension->Timings[Index];
    PVIDEO_MODE_INFORMATION Mode = &DeviceExtension->Modes[Index];
    ULONG Stride;
    ULONG RefreshNum, RefreshDen;
    const ULONG Dpi = 96;

    /* DCE4+ scanout pitch: keep the stride 256-byte aligned (matches the
     * Linux radeon pitch alignment for linear scanout surfaces). */
    Stride = (Timing->HDisplay * 4 + 255) & ~255UL;

    VideoPortZeroMemory(Mode, sizeof(*Mode));
    Mode->Length = sizeof(*Mode);
    Mode->ModeIndex = Index;
    Mode->VisScreenWidth = Timing->HDisplay;
    Mode->VisScreenHeight = Timing->VDisplay;
    Mode->ScreenStride = Stride;
    Mode->NumberOfPlanes = 1;
    Mode->BitsPerPlane = 32;

    RefreshNum = Timing->ClockKHz * 1000;
    RefreshDen = Timing->HTotal * Timing->VTotal;
    if (RefreshDen != 0)
        Mode->Frequency = (RefreshNum + RefreshDen / 2) / RefreshDen;
    if (Mode->Frequency == 0)
        Mode->Frequency = 60;

    Mode->XMillimeter =
        ((ULONGLONG)Timing->HDisplay * 254 + (Dpi * 5)) / (Dpi * 10);
    Mode->YMillimeter =
        ((ULONGLONG)Timing->VDisplay * 254 + (Dpi * 5)) / (Dpi * 10);

    Mode->NumberRedBits = 8;
    Mode->NumberGreenBits = 8;
    Mode->NumberBlueBits = 8;
    Mode->RedMask = 0x00FF0000;
    Mode->GreenMask = 0x0000FF00;
    Mode->BlueMask = 0x000000FF;
    Mode->DriverSpecificAttributeFlags = 0;

    Mode->AttributeFlags = VIDEO_MODE_GRAPHICS |
                           VIDEO_MODE_COLOR |
                           VIDEO_MODE_NO_OFF_SCREEN;

    Mode->VideoMemoryBitmapWidth = Timing->HDisplay;
    Mode->VideoMemoryBitmapHeight = Timing->VDisplay;
}

static VOID
RadeonBuildModeList(
    _Inout_ PRADEONFB_DEVICE_EXTENSION DeviceExtension)
{
    ULONG i;

    DeviceExtension->ModeCount = 0;

    if (DeviceExtension->HasPanel)
    {
        static const USHORT Sizes[][2] =
        {
            { 1280, 720 }, { 1024, 768 }, { 800, 600 }, { 640, 480 }
        };
        PRADEONFB_TIMING Native = &DeviceExtension->NativeMode;

        /* Keep the native refresh and link timing. Only the source
         * viewport and stride change when the panel scaler is used. */
        DeviceExtension->Timings[0] = *Native;
        DeviceExtension->ModeCount = 1;
        if (atom_parse_cmd_header(DeviceExtension->AtomContext,
                                  GetIndexIntoMasterTable(COMMAND, EnableScaler), NULL, NULL) &&
            atom_parse_cmd_header(DeviceExtension->AtomContext,
                                  GetIndexIntoMasterTable(COMMAND, SetCRTC_OverScan), NULL, NULL))
        {
            for (i = 0; i < RTL_NUMBER_OF(Sizes) &&
                        DeviceExtension->ModeCount < RADEONFB_MAX_MODES; ++i)
            {
                PRADEONFB_TIMING Source;
                if (Sizes[i][0] > Native->HDisplay || Sizes[i][1] > Native->VDisplay ||
                    (Sizes[i][0] == Native->HDisplay && Sizes[i][1] == Native->VDisplay))
                    continue;

                Source = &DeviceExtension->Timings[DeviceExtension->ModeCount++];
                *Source = *Native;
                Source->HDisplay = Sizes[i][0];
                Source->VDisplay = Sizes[i][1];
            }
        }
    }
    else
    {
        for (i = 0; i < RTL_NUMBER_OF(RadeonDefaultTimings); i++)
        {
            const RADEONFB_TIMING *Timing = &RadeonDefaultTimings[i];
            ULONG SizeInBytes;

            /* MaxPixelClock from FirmwareInfo is in 10kHz units */
            if (DeviceExtension->MaxPixelClock != 0 &&
                (Timing->ClockKHz / 10) > DeviceExtension->MaxPixelClock)
            {
                continue;
            }

            SizeInBytes = ((Timing->HDisplay * 4 + 255) & ~255UL) *
                          Timing->VDisplay;
            if (SizeInBytes > DeviceExtension->FbMapLength)
                continue;

            DeviceExtension->Timings[DeviceExtension->ModeCount++] = *Timing;
        }
    }

    for (i = 0; i < DeviceExtension->ModeCount; i++)
        RadeonBuildModeInfo(DeviceExtension, i);
}

#include "cursor.h"

typedef struct
{
    ULONG GfxProbe;
    ULONG Drm;
    ULONG Gart;
    ULONG DisableDpm;
    ULONG DisableGfxCg, DisableGfxPg;
    UNICODE_STRING FirmwareDirectory;
    WCHAR Buffer[200];
} RADEON_PARAMETERS;

static NTSTATUS NTAPI
RadeonReadParameter(PWSTR Name, ULONG Type, PVOID Data, ULONG Length, PVOID Context, PVOID Entry)
{
    RADEON_PARAMETERS *P = Context;
    if (Entry == &P->GfxProbe || Entry == &P->Drm || Entry == &P->Gart || Entry == &P->DisableDpm ||
        Entry == &P->DisableGfxCg || Entry == &P->DisableGfxPg)
    {
        if (Type == REG_DWORD && Length == sizeof(ULONG))
            *(PULONG)Entry = *(PULONG)Data;
        else
            DbgPrint("radeonfb: Parameters\\%ws is not a REG_DWORD, using %lu\n", Name,
                     *(PULONG)Entry);
    }
    else if (Type == REG_SZ && Length < sizeof(P->Buffer) && Length >= sizeof(WCHAR) &&
             *(PWCHAR)Data)
    {
        RtlCopyMemory(P->Buffer, Data, Length);
        P->Buffer[Length / sizeof(WCHAR)] = 0;
        RtlInitUnicodeString(&P->FirmwareDirectory, P->Buffer);
    }
    else
        DbgPrint("radeonfb: Parameters\\FirmwareDirectory is not a usable REG_SZ, using %wZ\n",
                 &P->FirmwareDirectory);
    return STATUS_SUCCESS;
}

/* Services\radeonfb\Parameters: GfxProbe (REG_DWORD, default 1), Drm
 * (REG_DWORD, default 1: keep CP0 running for Mesa after the probe), Gart
 * (REG_DWORD, default 1: GTT buffers in system pages behind the GART),
 * DisableDpm (REG_DWORD, default 0: 1 keeps the engine clock at the boot
 * state instead of starting SCLK DPM), DisableGfxCg and DisableGfxPg
 * (REG_DWORD, default 0: 1 leaves GFX clock or power gating off; with both
 * the RLC is not started) and FirmwareDirectory (REG_SZ NT path, default
 * below). Absent values and an absent key keep the defaults. */
static VOID
RadeonQueryParameters(RADEON_PARAMETERS *P)
{
    RTL_QUERY_REGISTRY_TABLE Table[8];

    P->GfxProbe = 1;
    P->Drm = 1;
    P->Gart = 1;
    P->DisableDpm = 0;
    P->DisableGfxCg = 0;
    P->DisableGfxPg = 0;
    RtlInitUnicodeString(&P->FirmwareDirectory, L"\\SystemRoot\\System32\\drivers\\firmware\\radeon");
    if (!RadeonServiceKey.Length)
        return;
    RtlZeroMemory(Table, sizeof(Table));
    Table[0].QueryRoutine = RadeonReadParameter;
    Table[0].Name = L"GfxProbe";
    Table[0].EntryContext = &P->GfxProbe;
    Table[1].QueryRoutine = RadeonReadParameter;
    Table[1].Flags = RTL_QUERY_REGISTRY_NOEXPAND;
    Table[1].Name = L"FirmwareDirectory";
    Table[1].EntryContext = &P->FirmwareDirectory;
    Table[2].QueryRoutine = RadeonReadParameter;
    Table[2].Name = L"Drm";
    Table[2].EntryContext = &P->Drm;
    Table[3].QueryRoutine = RadeonReadParameter;
    Table[3].Name = L"Gart";
    Table[3].EntryContext = &P->Gart;
    Table[4].QueryRoutine = RadeonReadParameter;
    Table[4].Name = L"DisableDpm";
    Table[4].EntryContext = &P->DisableDpm;
    Table[5].QueryRoutine = RadeonReadParameter;
    Table[5].Name = L"DisableGfxCg";
    Table[5].EntryContext = &P->DisableGfxCg;
    Table[6].QueryRoutine = RadeonReadParameter;
    Table[6].Name = L"DisableGfxPg";
    Table[6].EntryContext = &P->DisableGfxPg;
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, RadeonServiceKey.Buffer, Table, P, NULL);
}

/* See aruba_gfx.h. PASSIVE_LEVEL only: FindAdapter of a system-start driver,
 * after the boot volume is mounted. */
int
RadeonArubaReadFile(PCUNICODE_STRING Directory, const char *Name, void *Buffer,
                    ULONG Capacity, ULONG *Size)
{
    WCHAR PathBuffer[260];
    UNICODE_STRING Path;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    FILE_STANDARD_INFORMATION Info;
    LARGE_INTEGER Offset;
    HANDLE File;
    NTSTATUS Status;
    ULONG Want;

    *Size = 0;
    Path.Buffer = PathBuffer;
    Path.Length = 0;
    Path.MaximumLength = sizeof(PathBuffer);
    if (!NT_SUCCESS(RtlAppendUnicodeStringToString(&Path, Directory)) ||
        !NT_SUCCESS(RtlAppendUnicodeToString(&Path, L"\\")))
        return -1;
    for (; *Name; ++Name)
    {
        if (Path.Length + sizeof(WCHAR) > Path.MaximumLength)
            return -1;
        Path.Buffer[Path.Length / sizeof(WCHAR)] = (WCHAR)*Name;
        Path.Length += sizeof(WCHAR);
    }
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&File, GENERIC_READ | SYNCHRONIZE, &Attributes, &Io, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND ||
        Status == STATUS_NO_SUCH_FILE)
        return 0;
    if (!NT_SUCCESS(Status))
        return -1;
    Status = ZwQueryInformationFile(File, &Io, &Info, sizeof(Info), FileStandardInformation);
    if (NT_SUCCESS(Status) && Info.EndOfFile.HighPart)
        Status = STATUS_FILE_TOO_LARGE;
    if (NT_SUCCESS(Status))
    {
        *Size = Info.EndOfFile.LowPart;
        Want = min(*Size, Capacity);
        Offset.QuadPart = 0;
        Status = Want ? ZwReadFile(File, NULL, NULL, NULL, &Io, Buffer, Want, &Offset, NULL) : STATUS_SUCCESS;
        if (NT_SUCCESS(Status) && Want && Io.Information != Want)
            Status = STATUS_END_OF_FILE;
    }
    ZwClose(File);
    return NT_SUCCESS(Status) ? 1 : -1;
}

static VP_STATUS NTAPI
RadeonReadDmaPolicy(PVOID Device, PVOID Context, PWSTR Name, PVOID Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Name);
    *(PBOOLEAN)Context = !Data || Length != sizeof(ULONG) || *(PULONG)Data != 0;
    return NO_ERROR;
}

/* OpenGLDriver names the ICD (radeonfb.inf: RosMesa). A missing, empty,
 * non-string or too long value leaves it unnamed. */
static VP_STATUS NTAPI
RadeonReadOpenGl(PVOID Device, PVOID Context, PWSTR Name, PVOID Data, ULONG Length)
{
    PWCHAR Driver = Context;
    ULONG Chars = Length / sizeof(WCHAR), i;

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Name);
    if (!Data || Chars < 2 || ((PWCHAR)Data)[Chars - 1])
        return ERROR_INVALID_PARAMETER;
    --Chars;
    if (Chars >= FB_OPENGL_NAME_CHARS)
        return ERROR_INVALID_PARAMETER;
    for (i = 0; i < Chars; ++i)
        if (!((PWCHAR)Data)[i])
            return ERROR_INVALID_PARAMETER;
    VideoPortMoveMemory(Driver, Data, Chars * sizeof(WCHAR));
    Driver[Chars] = 0;
    return NO_ERROR;
}

/* GFX gating (aruba_gating.c) needs the RLC microcode and its two blocks
 * in private VRAM, below the CP0 probe's. Only with the probe's memory:
 * gating starts only on a running CP0, which it tests the block on. */
static VOID
RadeonPrepareGating(PRADEONFB_DEVICE_EXTENSION Dev, RADEON_PARAMETERS *P, ULONG Required)
{
    ARUBA_GATING *G = &Dev->Gating;
    PHYSICAL_ADDRESS Address;
    ULONG Offset;

    G->WantCg = P->DisableGfxCg == 0;
    G->WantPg = P->DisableGfxPg == 0;
    if (!Dev->Graphics.Memory || (!G->WantCg && !G->WantPg) ||
        !RadeonArubaGatingLoad(G, &P->FirmwareDirectory) ||
        Dev->FbMapLength - Required - CURSOR_BYTES < sizeof(ARUBA_RLC_MEMORY))
        return;
    Offset = Dev->FbMapLength - sizeof(ARUBA_RLC_MEMORY);
    Address.QuadPart = Dev->FbPhysical.QuadPart + Offset;
    G->Memory = VideoPortGetDeviceBase(Dev, Address, sizeof(ARUBA_RLC_MEMORY), VIDEO_MEMORY_SPACE_MEMORY);
    if (!G->Memory)
        return;
    G->MemoryVa = Dev->Dma.VramBase + Offset;
    Dev->FbMapLength = Offset;
}

/* FindAdapter runs before any mapping is exposed. Reserve from the end of
 * the capped aperture first, then allocate the cursor immediately below it.
 * Both uncached device mappings live as long as the register mapping. */
static VOID
RadeonReserveDma(PRADEONFB_DEVICE_EXTENSION Dev, PPCI_COMMON_CONFIG Pci)
{
    PHYSICAL_ADDRESS Address = Dev->FbPhysical;
    ULONG Required = 0, i, Size;
    BOOLEAN Disabled = FALSE;
    RADEON_PARAMETERS Parameters;
    USHORT Command;
    const USHORT Enables = PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER;

    if (!RadeonArubaBoard(Dev->Family, Dev->VendorId, Dev->DeviceId,
                          Pci->u.type0.SubVendorID, Pci->u.type0.SubSystemID))
    {
        Dev->Dma.Failure = "unsupported board or subsystem ID";
        return;
    }
    if (!Dev->HasPanel || !Dev->HasOutput || !Dev->AtomContext || !Dev->AssignedBars)
    {
        Dev->Dma.Failure = !Dev->AssignedBars ? "unassigned BARs" : "panel routing or ATOM unavailable";
        DbgPrint("radeonfb: Aruba DMA0 requires a routed panel and assigned BARs\n");
        return;
    }
    VideoPortGetRegistryParameters(Dev, L"DisableArubaDma", FALSE, RadeonReadDmaPolicy, &Disabled);
    if (Disabled ||
        VideoPortGetBusData(Dev, PCIConfiguration, Dev->PciSlot, &Command,
                            FIELD_OFFSET(PCI_COMMON_CONFIG, Command), sizeof(Command)) != sizeof(Command) ||
        Command == 0xffff || (Command & Enables) != Enables)
    {
        Dev->Dma.Failure = Disabled ? "disabled by registry" : "PCI memory or bus mastering disabled";
        DbgPrint("radeonfb: Aruba DMA0 disabled by registry or PCI command\n");
        return;
    }

    for (i = 0; i < Dev->ModeCount; ++i)
    {
        PVIDEO_MODE_INFORMATION Mode = &Dev->Modes[i];
        if (!Mode->VisScreenHeight || Mode->ScreenStride > Dev->FbMapLength / Mode->VisScreenHeight)
        {
            Dev->Dma.Failure = "mode size exceeds aperture";
            return;
        }
        Size = Mode->ScreenStride * Mode->VisScreenHeight;
        if (Size > Required)
            Required = Size;
    }
    if (!RadeonArubaPlan(&Dev->Dma, (PULONG)Dev->Rmmio, Dev->RmmioLength,
                         Dev->FbBarLength, Dev->FbMapLength, Required + CURSOR_BYTES,
                         Dev->Bios, Dev->BiosLength, Dev->AtomContext->data_table,
                         GetIndexIntoMasterTable(DATA, VRAM_UsageByFirmware)))
        return;
    Address.QuadPart += Dev->Dma.Offset;
    Dev->Dma.Memory = VideoPortGetDeviceBase(Dev, Address, ARUBA_DMA_BYTES, VIDEO_MEMORY_SPACE_MEMORY);
    if (!Dev->Dma.Memory)
    {
        Dev->Dma.Failure = "private VRAM mapping failed";
        DbgPrint("radeonfb: Aruba DMA0 private mapping failed\n");
        return;
    }
    Dev->FbMapLength = Dev->Dma.Offset;
    /* The CP test never borrows visible pixels, cursor storage or DMA0
     * pages. Reserve its own range before creating any framebuffer map,
     * and only once GfxProbe allows it and the microcode has loaded. */
    RadeonQueryParameters(&Parameters);
    Dev->Graphics.Keep = Parameters.Drm != 0;
    Dev->Gart = Parameters.Gart != 0;
    if (RadeonArubaGraphicsPrepare(&Dev->Graphics, Parameters.GfxProbe, &Parameters.FirmwareDirectory) &&
        Dev->FbMapLength - Required - CURSOR_BYTES >= sizeof(ARUBA_GFX_MEMORY))
    {
        Dev->Graphics.Offset = Dev->FbMapLength - sizeof(ARUBA_GFX_MEMORY);
        Address.QuadPart = Dev->FbPhysical.QuadPart + Dev->Graphics.Offset;
        Dev->Graphics.Memory = VideoPortGetDeviceBase(Dev, Address, sizeof(ARUBA_GFX_MEMORY),
                                                       VIDEO_MEMORY_SPACE_MEMORY);
        if (Dev->Graphics.Memory)
            Dev->FbMapLength = Dev->Graphics.Offset;
    }
    if (Dev->Graphics.Microcode)
        DbgPrint("radeonfb: Aruba CP0 private VRAM %s\n",
                 Dev->Graphics.Memory ? "reserved" : "unavailable");
    RadeonPrepareGating(Dev, &Parameters, Required);
    for (i = 0; i < Dev->ModeCount; ++i)
        Dev->Modes[i].DriverSpecificAttributeFlags = FRAMEBUF_UPLOAD;
    VideoPortDebugPrint(Info, "radeonfb: reserved Aruba DMA0 ring at VRAM +0x%lx\n", Dev->Dma.Offset);
}

/* The probe left CP0 running: open the KMS subset on it for Mesa. */
/* RDRM_CMD_PRESENT: the display driver's GPU copy of a rendered window,
 * on DMA0 like its other screen blits. */
static int
RadeonDrmPresent(PVOID HwDeviceExtension, ULONGLONG Source, ULONG Pitch, LONG X, LONG Y,
                 const RDRM_RECT *Rects, ULONG Count)
{
    PRADEONFB_DEVICE_EXTENSION Dev = HwDeviceExtension;
    PVIDEO_MODE_INFORMATION Mode = &Dev->Modes[Dev->CurrentMode];
    RADEON_DMA_QUEUE *Q = &Dev->Dma.Queue;
    FB_RECT Copy[FB_MAX_RECTS];
    ULONG i;
    int Result;

    if (Count > FB_MAX_RECTS)
        return -RDRM_EINVAL;
    for (i = 0; i < Count; ++i)
    {
        Copy[i].left = Rects[i].Left;
        Copy[i].top = Rects[i].Top;
        Copy[i].right = Rects[i].Right;
        Copy[i].bottom = Rects[i].Bottom;
    }
    if (InterlockedCompareExchange(&Dev->DisplayBusy, 1, 0))
        return -RDRM_EBUSY;
    if (!Dev->HasDce || !Dev->ModeProgrammed || Dev->PowerState != VideoPowerOn ||
        !Dev->FrameBufferMaps || !RadeonArubaReady(&Dev->Dma) || !Q->CanCopy ||
        Q->Width != Mode->VisScreenWidth || Q->Height != Mode->VisScreenHeight ||
        Q->Pitch != Mode->ScreenStride || Mode->BitsPerPlane != 32)
        Result = -RDRM_ENODEV;
    else if (RadeonDmaPresent(Q, Source, Pitch, X, Y, Copy, Count))
        Result = 0;
    else if (Q->Fault)
    {
        RadeonArubaStop(&Dev->Dma);
        VideoPortDebugPrint(Error, "radeonfb: Aruba DMA0 fault in a present, queue retired\n");
        Result = -RDRM_ENODEV;
    }
    else
        Result = -RDRM_EINVAL;
    InterlockedExchange(&Dev->DisplayBusy, 0);
    return Result;
}

static VOID
RadeonStartDrm(PRADEONFB_DEVICE_EXTENSION Dev)
{
    RADEON_DRM_SETUP Setup;
    RADEON_DRM *Drm;
    Setup.HwDeviceExtension = Dev;
    Setup.FbPhysical = Dev->FbPhysical;
    Setup.FbBarLength = Dev->FbBarLength;
    Setup.Window = min(Dev->FbBarLength, RADEONFB_MAX_FB_MAP);
    Setup.VramBase = Dev->Dma.VramBase;
    Setup.Usable = Dev->Dma.Usable;
    Setup.Cp = &Dev->Graphics.Cp;
    Setup.DeviceId = Dev->DeviceId;
    Setup.Family = Dev->Family;
    Setup.GbAddrConfig = RadeonRegRead(Dev, 0x98f8); /* as the probe programmed them */
    Setup.BackendMap = RadeonRegRead(Dev, 0x98fc);
    Setup.Present = RadeonDrmPresent;
    Setup.Gart = Dev->Gart;
    Drm = RadeonDrmCreate(&Setup);
    if (Drm)
    {
        /* Under DisplayBusy: DMA0 checks VM context 0 against this. */
        Dev->Dma.Gart = RadeonDrmGart(Drm);
        InterlockedExchangePointer((PVOID *)&Dev->Drm, Drm);
    }
}

/* SCLK DPM (aruba_dpm.c). The tables are parsed at FindAdapter; the SMU
 * is started once, after the CP0 probe, from RadeonStartDma. */
static ULONG
RadeonDpmRead(PVOID Context, ULONG Offset)
{
    PRADEONFB_DEVICE_EXTENSION Dev = Context;
    if (Offset > Dev->RmmioLength - 4)
        return ~0u;
    return READ_REGISTER_ULONG((PULONG)(Dev->Rmmio + Offset));
}

static VOID
RadeonDpmWrite(PVOID Context, ULONG Offset, ULONG Value)
{
    PRADEONFB_DEVICE_EXTENSION Dev = Context;
    if (Offset <= Dev->RmmioLength - 4)
        WRITE_REGISTER_ULONG((PULONG)(Dev->Rmmio + Offset), Value);
}

static VOID
RadeonDpmDelay(PVOID Context, ULONG Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    VideoPortStallExecution(Microseconds);
}

/* radeon_atom_get_clock_dividers, ComputeMemoryEnginePLL format 4 (fusion):
 * the clock in, the post divider in the top byte out. */
static int
RadeonDpmEngineDivider(PVOID Context, ULONG Sclk, ULONG *PostDivider)
{
    PRADEONFB_DEVICE_EXTENSION Dev = Context;
    int Index = GetIndexIntoMasterTable(COMMAND, ComputeMemoryEnginePLL);
    uint32_t Args[8];
    u8 Frev, Crev;

    if (!atom_parse_cmd_header(Dev->AtomContext, Index, &Frev, &Crev) || Crev != 4)
        return 0;
    RtlZeroMemory(Args, sizeof(Args));
    Args[0] = Sclk & 0xffffff;
    if (atom_execute_table(Dev->AtomContext, Index, Args))
        return 0;
    *PostDivider = Args[0] >> 24;
    return 1;
}

static VOID
RadeonPrepareDpm(PRADEONFB_DEVICE_EXTENSION Dev)
{
    RADEON_PARAMETERS Parameters;

    if (Dev->Family != CHIP_ARUBA || !Dev->AtomContext || !Dev->Bios)
        return;
    RadeonQueryParameters(&Parameters);
    if (Parameters.DisableDpm)
    {
        DbgPrint("radeonfb: Aruba DPM off (Parameters\\DisableDpm), engine clock stays at the boot state\n");
        return;
    }
    RtlZeroMemory(&Dev->Dpm, sizeof(Dev->Dpm));
    Dev->Dpm.Xclk = Dev->P1Pll.ReferenceFreq;
    if (!RadeonArubaDpmParse(&Dev->Dpm, Dev->Bios, Dev->BiosLength, Dev->AtomContext->data_table))
    {
        DbgPrint("radeonfb: Aruba DPM off (%s), engine clock stays at the boot state\n",
                 Dev->Dpm.Failure);
        return;
    }
    Dev->DpmParsed = TRUE;
}

static VOID
RadeonStartDpm(PRADEONFB_DEVICE_EXTENSION Dev)
{
    ARUBA_DPM_IO Io;
    ARUBA_DPM *D = &Dev->Dpm;
    ULONG i, Sclk[ARUBA_DPM_LEVELS], Vid[ARUBA_DPM_LEVELS];
    int Up;

    if (!Dev->DpmParsed || Dev->DpmTried)
        return;
    Dev->DpmTried = TRUE;
    Io.Context = Dev;
    Io.Read = RadeonDpmRead;
    Io.Write = RadeonDpmWrite;
    Io.Delay = RadeonDpmDelay;
    Io.EngineDivider = RadeonDpmEngineDivider;
    Up = RadeonArubaDpmStart(D, &Io);
    for (i = 0; i < ARUBA_DPM_LEVELS; i++)
    {
        Sclk[i] = i < D->Current.Levels ? D->Current.Level[i].Sclk * 10 : 0;
        Vid[i] = i < D->Current.Levels ? D->Vid[i] : 0;
    }
    DbgPrint("radeonfb: Aruba DPM %s (%s), state %ld of %lu, %lu levels kHz/vid "
             "%lu/0x%02lx %lu/0x%02lx %lu/0x%02lx %lu/0x%02lx %lu/0x%02lx, boot %lu, SMC resp 0x%lx\n",
             Up ? "on" : "off", Up ? "SMU running" : D->Failure, D->Picked, D->States,
             D->Current.Levels, Sclk[0], Vid[0], Sclk[1], Vid[1], Sclk[2], Vid[2],
             Sclk[3], Vid[3], Sclk[4], Vid[4], D->BootSclk * 10, D->Response);
}

/* GFX clock and power gating (aruba_gating.c), once, after SCLK DPM and
 * before the KMS subset gets CP0. The ring test is a fence on CP0: the
 * end-of-pipe event needs the GFX block, so it signals only if the RLC
 * woke the block up. 100 ms per test. */
static int
RadeonGatingRingTest(PVOID Context)
{
    PRADEONFB_DEVICE_EXTENSION Dev = Context;
    ARUBA_CP *Cp = &Dev->Graphics.Cp;
    ULONG Sequence = RadeonArubaCpFence(Cp) + 1, i;

    if (!RadeonArubaCpPing(Cp, Sequence))
        return 0;
    for (i = 0; i < 100000 && RadeonArubaCpFence(Cp) != Sequence; i += 10)
        VideoPortStallExecution(10);
    return RadeonArubaCpFence(Cp) == Sequence;
}

static VOID
RadeonStartGating(PRADEONFB_DEVICE_EXTENSION Dev)
{
    ARUBA_GATING_IO Io;
    ARUBA_GATING *G = &Dev->Gating;

    if (Dev->GatingTried)
        return;
    Dev->GatingTried = TRUE;
    G->DpmOn = Dev->Dpm.Enabled;
    G->RingUp = Dev->Graphics.Cp.Running;
    G->DeviceId = Dev->DeviceId;
    G->Xclk = Dev->P1Pll.ReferenceFreq;
    Io.Context = Dev;
    Io.Read = RadeonDpmRead;
    Io.Write = RadeonDpmWrite;
    Io.Delay = RadeonDpmDelay;
    Io.EngineDivider = RadeonDpmEngineDivider;
    Io.RingTest = RadeonGatingRingTest;
    RadeonArubaGatingStart(G, &Io);
    /* A ring the undo did not bring back is no use to the KMS subset */
    if (G->RingDead)
        RadeonArubaCpHalt(&Dev->Graphics.Cp);
}

/* Called under DisplayBusy, after an upload-capable display has requested
 * the queue. Failed activation leaves the ordinary bitmap available. */
static VOID
RadeonStartDma(PRADEONFB_DEVICE_EXTENSION Dev)
{
    PVIDEO_MODE_INFORMATION Mode = &Dev->Modes[Dev->CurrentMode];
    BOOLEAN Kept = FALSE;
    if (!Dev->UploadRequested || !Dev->Dma.Memory || Dev->Dma.Blocked || Dev->Dma.Owned ||
        !Dev->FrameBufferMaps || !Dev->ModeProgrammed || Dev->PowerState != VideoPowerOn ||
        Mode->BitsPerPlane != 32)
        return;
    if (RadeonArubaStart(&Dev->Dma, Mode->VisScreenWidth, Mode->VisScreenHeight,
                         Mode->ScreenStride, Dev->FbMapLength))
    {
        DbgPrint("radeonfb: Aruba DMA0 WRITE + FENCE passed, %lux%lu pitch %lu, COPY %s\n",
                 Mode->VisScreenWidth, Mode->VisScreenHeight, Mode->ScreenStride,
                 Dev->Dma.Queue.CanCopy ? "passed" : "failed");
        Kept = RadeonArubaGraphicsTest(&Dev->Graphics, &Dev->Dma) && Dev->Graphics.Cp.Running;
    }
    else
        VideoPortDebugPrint(Warn, "radeonfb: Aruba DMA0 activation failed (blocked %d, uncertain %d)\n",
                            Dev->Dma.Blocked, Dev->Dma.Uncertain);
    /* Once the CP0 probe is done, with or without DMA0. Gating tests CP0
     * while it is still the miniport's alone. */
    RadeonStartDpm(Dev);
    RadeonStartGating(Dev);
    if (Kept && Dev->Graphics.Cp.Running)
        RadeonStartDrm(Dev);
}

static VOID
RadeonReserveCursor(PRADEONFB_DEVICE_EXTENSION Dev)
{
    PHYSICAL_ADDRESS Address = Dev->FbPhysical;
    ULONG i, Offset;

    if (!Dev->HasOutput || Dev->FbMapLength <= CURSOR_BYTES)
        return;

    Offset = (Dev->FbMapLength - CURSOR_BYTES) & ~4095UL;
    for (i = 0; i < Dev->ModeCount; ++i)
        if (Dev->Modes[i].ScreenStride > Offset / Dev->Modes[i].VisScreenHeight)
            return;

    Address.QuadPart += Offset;
    Dev->Cursor = VideoPortGetDeviceBase(Dev, Address, CURSOR_BYTES,
                                          VIDEO_MEMORY_SPACE_MEMORY);
    if (Dev->Cursor)
    {
        Dev->FbMapLength = Offset;
        for (i = 0; i < Dev->ModeCount; ++i)
            Dev->Modes[i].DriverSpecificAttributeFlags =
                Dev->Dma.Memory ? FRAMEBUF_UPLOAD_CURSOR : FRAMEBUF_ARGB_CURSOR;
    }
}

static VOID
RadeonCursorPosition(PRADEONFB_DEVICE_EXTENSION Dev, LONG X, LONG Y, BOOLEAN Enable)
{
    PVIDEO_MODE_INFORMATION Mode = &Dev->Modes[Dev->CurrentMode];
    ULONG Update, Left, Top;
    ULONGLONG Address;

    if (!Enable || X <= -CURSOR_SIDE || Y <= -CURSOR_SIDE ||
        X >= (LONG)Mode->VisScreenWidth || Y >= (LONG)Mode->VisScreenHeight)
    {
        RadeonRegWrite(Dev, EVERGREEN_CUR_CONTROL, 0);
        return;
    }
    Left = X < 0 ? -X : 0;
    Top = Y < 0 ? -Y : 0;
    Address = ((ULONGLONG)(RadeonRegRead(Dev, MC_VM_FB_LOCATION) & 0xffff) << 24) +
              Dev->FbMapLength;
    Update = RadeonRegRead(Dev, EVERGREEN_CUR_UPDATE);
    RadeonRegWrite(Dev, EVERGREEN_CUR_UPDATE, Update | EVERGREEN_CURSOR_UPDATE_LOCK);
    RadeonRegWrite(Dev, EVERGREEN_CUR_POSITION, ((X + Left) << 16) | (Y + Top));
    RadeonRegWrite(Dev, EVERGREEN_CUR_HOT_SPOT, (Left << 16) | Top);
    RadeonRegWrite(Dev, EVERGREEN_CUR_SIZE, ((CURSOR_SIDE - 1) << 16) | (CURSOR_SIDE - 1));
    RadeonRegWrite(Dev, EVERGREEN_CUR_SURFACE_ADDRESS_HIGH, (ULONG)(Address >> 32));
    RadeonRegWrite(Dev, EVERGREEN_CUR_SURFACE_ADDRESS, (ULONG)Address);
    if (Dev->CursorMono)
    {
        RadeonRegWrite(Dev, EVERGREEN_CUR_COLOR1, 0);
        RadeonRegWrite(Dev, EVERGREEN_CUR_COLOR2, 0xffffff);
    }
    RadeonRegWrite(Dev, EVERGREEN_CUR_CONTROL,
                   Dev->CursorMono ? EVERGREEN_CURSOR_MONO_ENABLE : EVERGREEN_CURSOR_ARGB_ENABLE);
    RadeonRegWrite(Dev, EVERGREEN_CUR_UPDATE, Update & ~EVERGREEN_CURSOR_UPDATE_LOCK);
}

static VP_STATUS
RadeonCursorRequest(PRADEONFB_DEVICE_EXTENSION Dev, PVIDEO_REQUEST_PACKET Request)
{
    PVIDEO_POINTER_ATTRIBUTES Shape = Request->InputBuffer;
    PVIDEO_POINTER_POSITION Pos = Request->InputBuffer;
    ULONG Mono[CURSOR_MONO_BYTES / sizeof(ULONG)];
    int Mode;

    if (!Dev->Cursor || !Dev->ModeProgrammed)
        return ERROR_INVALID_FUNCTION;
    if (Request->IoControlCode == IOCTL_VIDEO_DISABLE_POINTER)
    {
        RadeonCursorPosition(Dev, 0, 0, FALSE);
        return NO_ERROR;
    }
    if (Request->IoControlCode == IOCTL_VIDEO_SET_POINTER_POSITION)
    {
        if (Request->InputBufferLength < sizeof(*Pos))
            return ERROR_INSUFFICIENT_BUFFER;
        if (!Dev->CursorValid)
            return ERROR_INVALID_FUNCTION;
        RadeonCursorPosition(Dev, Pos->Column, Pos->Row, TRUE);
        return NO_ERROR;
    }

    Mode = RadeonCursorMode(Shape, Request->InputBufferLength);
    if (Mode < 0)
        return ERROR_INVALID_PARAMETER;

    /* The cursor fetches its image when the surface address is written,
     * which RadeonCursorPosition does after the copy. */
    RadeonCursorPosition(Dev, 0, 0, FALSE);
    if (Mode == CURSOR_MODE_MONO)
    {
        RadeonMonoCursor((UCHAR *)Mono, Shape->Pixels);
        WRITE_REGISTER_BUFFER_ULONG(Dev->Cursor, Mono, CURSOR_MONO_BYTES / sizeof(ULONG));
    }
    else
    {
        WRITE_REGISTER_BUFFER_ULONG(Dev->Cursor, (PULONG)Shape->Pixels, CURSOR_SIDE * CURSOR_SIDE);
    }
    Dev->CursorMono = Mode == CURSOR_MODE_MONO;
    Dev->CursorValid = TRUE;
    RadeonCursorPosition(Dev, Shape->Column, Shape->Row, Shape->Enable != 0);
    return NO_ERROR;
}

VP_STATUS
NTAPI
RadeonFindAdapter(
    _In_ PVOID HwDeviceExtension,
    _In_ PVOID HwContext,
    _In_ PWSTR ArgumentString,
    _Inout_ PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    _Out_ PUCHAR Again)
{
    PRADEONFB_DEVICE_EXTENSION DeviceExtension = HwDeviceExtension;
    VIDEO_ACCESS_RANGE AccessRanges[RADEONFB_MAX_ACCESS_RANGES];
    PCI_COMMON_CONFIG PciConfig;
    const RADEONFB_PCI_ID *PciId;
    USHORT VendorId = 0x1002;
    VP_STATUS Status;
    ULONG Read;
    ULONG MappedLength;
    ULONG InIoSpace;
    PVOID Mapped;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;
    VideoPortZeroMemory(DeviceExtension, sizeof(*DeviceExtension));

    if (ConfigInfo->Length < sizeof(VIDEO_PORT_CONFIG_INFO))
        return ERROR_INVALID_PARAMETER;

    VideoPortZeroMemory(AccessRanges, sizeof(AccessRanges));
    Status = VideoPortGetAccessRanges(DeviceExtension,
                                      0,
                                      NULL,
                                      RADEONFB_MAX_ACCESS_RANGES,
                                      AccessRanges,
                                      &VendorId,
                                      NULL,
                                      &DeviceExtension->PciSlot);
    if (Status != NO_ERROR)
    {
        VideoPortDebugPrint(Trace,
            "radeonfb: VideoPortGetAccessRanges failed (0x%lx)\n", Status);
        return ERROR_DEV_NOT_EXIST;
    }

    DeviceExtension->PciBus = ConfigInfo->SystemIoBusNumber;

    Read = VideoPortGetBusData(DeviceExtension,
                               PCIConfiguration,
                               DeviceExtension->PciSlot,
                               &PciConfig,
                               0,
                               sizeof(PciConfig));
    if (Read < PCI_COMMON_HDR_LENGTH || PciConfig.VendorID != 0x1002)
        return ERROR_DEV_NOT_EXIST;

    PciId = RadeonLookupPciId(PciConfig.DeviceID);
    if (PciId == NULL)
    {
        VideoPortDebugPrint(Warn,
            "radeonfb: unsupported AMD device 0x%04x\n", PciConfig.DeviceID);
        return ERROR_DEV_NOT_EXIST;
    }

    DeviceExtension->VendorId = PciConfig.VendorID;
    DeviceExtension->DeviceId = PciConfig.DeviceID;
    DeviceExtension->PowerState = VideoPowerOn;
    DeviceExtension->Family = PciId->Family;
    DeviceExtension->ChipFlags = PciId->Flags;
    DeviceExtension->HasDce = (PciId->Family != CHIP_HAINAN);

    if (!RadeonCaptureBars(DeviceExtension, &PciConfig,
                           AccessRanges, RADEONFB_MAX_ACCESS_RANGES))
    {
        VideoPortDebugPrint(Error, "radeonfb: unusable BAR layout\n");
        return ERROR_DEV_NOT_EXIST;
    }

    RadeonEnablePciDecodes(DeviceExtension, &PciConfig);

    /* Map the register aperture (uncached device memory) */
    MappedLength = DeviceExtension->RmmioLength;
    InIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
    Mapped = NULL;
    Status = VideoPortMapMemory(DeviceExtension,
                                DeviceExtension->RmmioPhysical,
                                &MappedLength,
                                &InIoSpace,
                                &Mapped);
    if (Status != NO_ERROR || Mapped == NULL)
    {
        VideoPortDebugPrint(Error,
            "radeonfb: register BAR mapping failed (0x%lx)\n", Status);
        return ERROR_DEV_NOT_EXIST;
    }
    DeviceExtension->Rmmio = Mapped;
    DeviceExtension->RmmioLength = MappedLength;

    DeviceExtension->FbMapLength = DeviceExtension->FbBarLength;
    if (DeviceExtension->FbMapLength > RADEONFB_MAX_FB_MAP)
        DeviceExtension->FbMapLength = RADEONFB_MAX_FB_MAP;

    if (DeviceExtension->HasDce)
    {
        if (!RadeonAtomBringUp(DeviceExtension))
        {
            VideoPortDebugPrint(Error,
                "radeonfb: ATOM bring-up failed for 0x%04x, "
                "leaving the device to the VGA/VBE fallback\n",
                DeviceExtension->DeviceId);
            if (DeviceExtension->AtomContext != NULL)
            {
                atom_free(DeviceExtension->AtomContext->scratch);
                atom_destroy(DeviceExtension->AtomContext);
                DeviceExtension->AtomContext = NULL;
            }
            VideoPortUnmapMemory(DeviceExtension, DeviceExtension->Rmmio, NULL);
            DeviceExtension->Rmmio = NULL;
            if (DeviceExtension->Bios != NULL)
            {
                ExFreePoolWithTag(DeviceExtension->Bios, RADEONFB_TAG);
                DeviceExtension->Bios = NULL;
            }
            return ERROR_DEV_NOT_EXIST;
        }
    }
    else
    {
        VideoPortDebugPrint(Info,
            "radeonfb: 0x%04x has no display block (Hainan); exposing an "
            "off-screen VRAM surface only\n", DeviceExtension->DeviceId);
    }

    RadeonBuildModeList(DeviceExtension);
    if (DeviceExtension->ModeCount == 0)
    {
        VideoPortDebugPrint(Error, "radeonfb: no usable modes\n");
        VideoPortUnmapMemory(DeviceExtension, DeviceExtension->Rmmio, NULL);
        DeviceExtension->Rmmio = NULL;
        return ERROR_DEV_NOT_EXIST;
    }

    RadeonReserveDma(DeviceExtension, &PciConfig);
    RadeonPrepareDpm(DeviceExtension);
    RadeonReserveCursor(DeviceExtension);
    C_ASSERT(sizeof(DeviceExtension->OpenGLDriver) == sizeof(FB_OPENGL_DRIVER));
    if (VideoPortGetRegistryParameters(DeviceExtension, L"OpenGLDriver", FALSE, RadeonReadOpenGl,
                                       DeviceExtension->OpenGLDriver) != NO_ERROR)
        DeviceExtension->OpenGLDriver[0] = 0;
    VideoPortDebugPrint(Info,
        "radeonfb: claimed 1002:%04x (family %lu%s), FB 0x%I64x/%lu KB, "
        "MMIO 0x%I64x/%lu KB, %lu mode(s)%s\n",
        DeviceExtension->DeviceId,
        DeviceExtension->Family,
        (DeviceExtension->ChipFlags & RADEONFB_IS_IGP) ? " IGP" : "",
        DeviceExtension->FbPhysical.QuadPart,
        DeviceExtension->FbBarLength / 1024,
        DeviceExtension->RmmioPhysical.QuadPart,
        DeviceExtension->RmmioLength / 1024,
        DeviceExtension->ModeCount,
        DeviceExtension->HasPanel ? ", native panel" : "");

    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->EmulatorAccessEntriesContext = 0;
    ConfigInfo->HardwareStateSize = 0;
    ConfigInfo->VdmPhysicalVideoMemoryAddress.QuadPart = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;

    return NO_ERROR;
}

BOOLEAN
NTAPI
RadeonInitialize(
    _In_ PVOID HwDeviceExtension)
{
    /* The actual mode-set is deferred to the first
     * IOCTL_VIDEO_SET_CURRENT_MODE, keeping the firmware-lit console alive
     * until win32k takes over. */
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    return TRUE;
}

/* IOCTL SURFACE *************************************************************/

BOOLEAN
NTAPI
RadeonStartIO(
    _In_ PVOID HwDeviceExtension,
    _In_ PVIDEO_REQUEST_PACKET RequestPacket)
{
    PRADEONFB_DEVICE_EXTENSION DeviceExtension = HwDeviceExtension;
    VP_STATUS Status = ERROR_INVALID_FUNCTION;
    PVIDEO_MODE_INFORMATION ModeInfo;
    PVIDEO_MEMORY VideoMemory;
    PVIDEO_MEMORY_INFORMATION MemoryInfo;
    PVIDEO_MODE VideoMode;
    PVIDEO_NUM_MODES NumModes;
    PVIDEO_POINTER_CAPABILITIES PointerCaps;
    ULONG InIoSpace;
    ULONG RequestedMode;
    ULONG i;

    switch (RequestPacket->IoControlCode)
    {
        case IOCTL_ARUBA_QUERY_TEST:
            RequestPacket->StatusBlock->Information = 0;
            if (DeviceExtension->DeviceId != 0x990d)
                break;
            if (!RequestPacket->OutputBuffer ||
                RequestPacket->OutputBufferLength != sizeof(ARUBA_TEST_RESULT))
                Status = ERROR_INSUFFICIENT_BUFFER;
            else if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
                Status = ERROR_BUSY;
            else
            {
                ARUBA_TEST_RESULT *Result = RequestPacket->OutputBuffer;
                *Result = DeviceExtension->Graphics.Result;
                if (Result->Stage == ArubaNoDma)
                {
                    const char *Reason = DeviceExtension->Dma.Failure;
                    if (!Reason)
                        Reason = DeviceExtension->UploadRequested ? "mode or DMA0 state unsuitable" :
                                                                    "no 32-bit upload request";
                    for (i = 0; i + 1 < sizeof(Result->DmaFailure) && Reason[i]; ++i)
                        Result->DmaFailure[i] = Reason[i];
                    Result->DmaFailure[i] = 0;
                }
                RequestPacket->StatusBlock->Information = sizeof(ARUBA_TEST_RESULT);
                InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
                Status = NO_ERROR;
            }
            break;
        case IOCTL_RADEON_DRM:
            Status = RadeonDrmIoctl(DeviceExtension->Drm, RequestPacket);
            break;
        case IOCTL_FB_QUERY_OPENGL:
            RequestPacket->StatusBlock->Information = 0;
            if (!DeviceExtension->OpenGLDriver[0])
                break;
            if (!RequestPacket->OutputBuffer ||
                RequestPacket->OutputBufferLength < sizeof(FB_OPENGL_DRIVER))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            VideoPortMoveMemory(RequestPacket->OutputBuffer, DeviceExtension->OpenGLDriver,
                                sizeof(FB_OPENGL_DRIVER));
            RequestPacket->StatusBlock->Information = sizeof(FB_OPENGL_DRIVER);
            Status = NO_ERROR;
            break;
        case IOCTL_FB_QUERY_UPLOAD:
        case IOCTL_FB_UPLOAD:
        case IOCTL_FB_QUERY_BLIT:
        case IOCTL_FB_BLIT:
        {
            BOOLEAN Query = RequestPacket->IoControlCode == IOCTL_FB_QUERY_UPLOAD ||
                            RequestPacket->IoControlCode == IOCTL_FB_QUERY_BLIT;
            RADEON_DMA_QUEUE *Q = &DeviceExtension->Dma.Queue;
            BOOLEAN Ready;
            RequestPacket->StatusBlock->Information = 0;
            if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
            {
                Status = ERROR_BUSY;
                break;
            }
            ModeInfo = &DeviceExtension->Modes[DeviceExtension->CurrentMode];
            if (Query && RequestPacket->OutputBuffer && RequestPacket->OutputBufferLength >= sizeof(ULONG) &&
                DeviceExtension->FrameBufferMaps && DeviceExtension->Dma.Memory)
            {
                DeviceExtension->UploadRequested = TRUE;
                RadeonStartDma(DeviceExtension);
            }
            Ready = DeviceExtension->HasDce && DeviceExtension->ModeProgrammed &&
                    DeviceExtension->PowerState == VideoPowerOn && DeviceExtension->FrameBufferMaps &&
                    RadeonArubaReady(&DeviceExtension->Dma) &&
                    Q->Family == DeviceExtension->Family && Q->Width == ModeInfo->VisScreenWidth &&
                    Q->Height == ModeInfo->VisScreenHeight && Q->Pitch == ModeInfo->ScreenStride &&
                    ModeInfo->BitsPerPlane == 32;
            if (Query)
            {
                if (!RequestPacket->OutputBuffer || RequestPacket->OutputBufferLength < sizeof(ULONG))
                    Status = ERROR_INSUFFICIENT_BUFFER;
                else if (DeviceExtension->Dma.Uncertain)
                    Status = ERROR_BUSY;
                else
                {
                    if (RequestPacket->IoControlCode == IOCTL_FB_QUERY_BLIT)
                        *(PULONG)RequestPacket->OutputBuffer =
                            Ready && Q->CanCopy ? FB_BLIT_COPY | FB_BLIT_FILL : 0;
                    else
                        *(PULONG)RequestPacket->OutputBuffer = Ready ? FB_MAX_PIXELS : 0;
                    RequestPacket->StatusBlock->Information = sizeof(ULONG);
                    Status = NO_ERROR;
                }
            }
            else if (!Ready)
                Status = ERROR_DEV_NOT_EXIST;
            else if (RequestPacket->IoControlCode == IOCTL_FB_BLIT)
            {
                if (RadeonDmaBlit(Q, RequestPacket->InputBuffer, RequestPacket->InputBufferLength))
                {
                    if (!DeviceExtension->BlitReported)
                    {
                        DeviceExtension->BlitReported = TRUE;
                        DbgPrint("radeonfb: Aruba DMA0 first screen blit completed\n");
                    }
                    Status = NO_ERROR;
                }
                else
                    Status = ERROR_INVALID_PARAMETER;
            }
            else if (RadeonDmaUpload(Q, RequestPacket->InputBuffer, RequestPacket->InputBufferLength))
            {
                if (!DeviceExtension->UploadReported)
                {
                    DeviceExtension->UploadReported = TRUE;
                    DbgPrint("radeonfb: Aruba DMA0 first scanout upload completed\n");
                }
                Status = NO_ERROR;
            }
            else
                Status = ERROR_INVALID_PARAMETER;
            if (Status == ERROR_INVALID_PARAMETER && Q->Fault)
            {
                RadeonArubaStop(&DeviceExtension->Dma);
                VideoPortDebugPrint(Error, "radeonfb: Aruba DMA0 fault, queue retired\n");
                Status = ERROR_DEV_NOT_EXIST;
            }
            InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
            break;
        }

        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
            if (RequestPacket->OutputBufferLength < sizeof(VIDEO_NUM_MODES))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            NumModes = (PVIDEO_NUM_MODES)RequestPacket->OutputBuffer;
            NumModes->NumModes = DeviceExtension->ModeCount;
            NumModes->ModeInformationLength = sizeof(VIDEO_MODE_INFORMATION);
            RequestPacket->StatusBlock->Information = sizeof(VIDEO_NUM_MODES);
            Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
            if (RequestPacket->OutputBufferLength <
                DeviceExtension->ModeCount * sizeof(VIDEO_MODE_INFORMATION))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            ModeInfo = (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer;
            for (i = 0; i < DeviceExtension->ModeCount; i++)
            {
                VideoPortMoveMemory(&ModeInfo[i],
                                    &DeviceExtension->Modes[i],
                                    sizeof(VIDEO_MODE_INFORMATION));
            }
            RequestPacket->StatusBlock->Information =
                DeviceExtension->ModeCount * sizeof(VIDEO_MODE_INFORMATION);
            Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_QUERY_CURRENT_MODE:
            if (RequestPacket->OutputBufferLength <
                sizeof(VIDEO_MODE_INFORMATION))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            ModeInfo = (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer;
            VideoPortMoveMemory(ModeInfo,
                                &DeviceExtension->Modes[DeviceExtension->CurrentMode],
                                sizeof(VIDEO_MODE_INFORMATION));
            RequestPacket->StatusBlock->Information =
                sizeof(VIDEO_MODE_INFORMATION);
            Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_SET_CURRENT_MODE:
            if (RequestPacket->InputBufferLength < sizeof(VIDEO_MODE))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            VideoMode = (PVIDEO_MODE)RequestPacket->InputBuffer;
            RequestedMode = VideoMode->RequestedMode & ~(VIDEO_MODE_NO_ZERO_MEMORY |
                                                         VIDEO_MODE_MAP_MEM_LINEAR);
            if (RequestedMode >= DeviceExtension->ModeCount)
            {
                Status = ERROR_INVALID_PARAMETER;
                break;
            }
            if (DeviceExtension->HasDce)
            {
                BOOLEAN Programmed;
                if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
                {
                    Status = ERROR_BUSY;
                    break;
                }
                Programmed = RadeonArubaStop(&DeviceExtension->Dma) &&
                    DeviceExtension->PowerState == VideoPowerOn &&
                    RadeonSetMode(DeviceExtension, &DeviceExtension->Timings[RequestedMode]);
                DeviceExtension->ModeProgrammed = Programmed;
                if (Programmed)
                {
                    DeviceExtension->CurrentMode = RequestedMode;
                    RadeonStartDma(DeviceExtension);
                }
                InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
                if (!Programmed)
                {
                    VideoPortDebugPrint(Error,
                        "radeonfb: ATOM mode-set failed for mode %lu\n",
                        RequestedMode);
                    Status = ERROR_INVALID_PARAMETER;
                    break;
                }
            }
            else
                DeviceExtension->CurrentMode = RequestedMode;
            Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_RESET_DEVICE:
            if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
            {
                VideoPortDebugPrint(Error, "radeonfb: reset while the display is busy\n");
                Status = ERROR_BUSY;
                break;
            }
            Status = RadeonArubaStop(&DeviceExtension->Dma) ? NO_ERROR : ERROR_BUSY;
            DeviceExtension->ModeProgrammed = FALSE;
            InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
            break;

        case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
            if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY) ||
                RequestPacket->OutputBufferLength < sizeof(VIDEO_MEMORY_INFORMATION))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            VideoMemory = (PVIDEO_MEMORY)RequestPacket->InputBuffer;
            MemoryInfo = (PVIDEO_MEMORY_INFORMATION)RequestPacket->OutputBuffer;
            if (DeviceExtension->Dma.Memory && VideoMemory->RequestedVirtualAddress)
            {
                /* The DMA-capable surface is a kernel-only GDI mapping. */
                Status = ERROR_INVALID_PARAMETER;
                break;
            }
            if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
            {
                Status = ERROR_BUSY;
                break;
            }
            InIoSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;
            MemoryInfo->VideoRamBase = VideoMemory->RequestedVirtualAddress;
            MemoryInfo->VideoRamLength = DeviceExtension->FbMapLength;
            Status = VideoPortMapMemory(DeviceExtension,
                                        DeviceExtension->FbPhysical,
                                        &MemoryInfo->VideoRamLength,
                                        &InIoSpace,
                                        &MemoryInfo->VideoRamBase);
            if (Status == NO_ERROR)
            {
                MemoryInfo->FrameBufferBase = MemoryInfo->VideoRamBase;
                MemoryInfo->FrameBufferLength = MemoryInfo->VideoRamLength;
                DeviceExtension->MappedFrameBuffer = MemoryInfo->VideoRamBase;
                DeviceExtension->FrameBufferMaps++;
                RequestPacket->StatusBlock->Information =
                    sizeof(VIDEO_MEMORY_INFORMATION);
            }
            else
            {
                VideoPortDebugPrint(Error,
                    "radeonfb: VideoPortMapMemory failed (0x%lx)\n", Status);
            }
            InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
            break;

        case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
            if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            VideoMemory = (PVIDEO_MEMORY)RequestPacket->InputBuffer;
            if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
            {
                Status = ERROR_BUSY;
                break;
            }
            if (DeviceExtension->Dma.Memory &&
                (!DeviceExtension->FrameBufferMaps ||
                 DeviceExtension->MappedFrameBuffer != VideoMemory->RequestedVirtualAddress))
            {
                Status = ERROR_INVALID_PARAMETER;
                InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
                break;
            }
            if (DeviceExtension->FrameBufferMaps == 1)
            {
                /* The ring resides in a separate, adapter-lifetime mapping. */
                RadeonArubaStop(&DeviceExtension->Dma);
                DeviceExtension->UploadRequested = FALSE;
            }
            Status = VideoPortUnmapMemory(DeviceExtension,
                                          VideoMemory->RequestedVirtualAddress,
                                          NULL);
            if (Status == NO_ERROR && DeviceExtension->FrameBufferMaps &&
                !--DeviceExtension->FrameBufferMaps)
                DeviceExtension->MappedFrameBuffer = NULL;
            InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
            break;

        case IOCTL_VIDEO_SET_POINTER_ATTR:
        case IOCTL_VIDEO_SET_POINTER_POSITION:
        case IOCTL_VIDEO_DISABLE_POINTER:
            if (InterlockedCompareExchange(&DeviceExtension->DisplayBusy, 1, 0))
            {
                Status = ERROR_BUSY;
                break;
            }
            Status = RadeonCursorRequest(DeviceExtension, RequestPacket);
            InterlockedExchange(&DeviceExtension->DisplayBusy, 0);
            break;

        case IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES:
            if (RequestPacket->OutputBufferLength <
                sizeof(VIDEO_POINTER_CAPABILITIES))
            {
                Status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            PointerCaps =
                (PVIDEO_POINTER_CAPABILITIES)RequestPacket->OutputBuffer;
            VideoPortZeroMemory(PointerCaps, sizeof(*PointerCaps));
            if (DeviceExtension->Cursor)
            {
                PointerCaps->Flags = VIDEO_MODE_COLOR_POINTER | VIDEO_MODE_MONO_POINTER;
                PointerCaps->MaxWidth = CURSOR_SIDE;
                PointerCaps->MaxHeight = CURSOR_SIDE;
            }
            RequestPacket->StatusBlock->Information =
                sizeof(VIDEO_POINTER_CAPABILITIES);
            Status = NO_ERROR;
            break;

        default:
            /* Palette/VDM passthrough intentionally unsupported;
             * framebuf.dll copes with the rejection. */
            Status = ERROR_INVALID_FUNCTION;
            break;
    }

    RequestPacket->StatusBlock->Status = Status;
    return TRUE;
}

BOOLEAN
NTAPI
RadeonResetHw(
    _In_ PVOID DeviceExtension,
    _In_ ULONG Columns,
    _In_ ULONG Rows)
{
    PRADEONFB_DEVICE_EXTENSION Dev = DeviceExtension;
    UNREFERENCED_PARAMETER(Columns);
    UNREFERENCED_PARAMETER(Rows);
    if (!InterlockedCompareExchange(&Dev->DisplayBusy, 1, 0))
    {
        RadeonArubaStop(&Dev->Dma);
        Dev->ModeProgrammed = FALSE;
        InterlockedExchange(&Dev->DisplayBusy, 0);
    }
    /* Let the HAL perform the INT 10h VGA reset on BIOS systems. */
    return FALSE;
}

VP_STATUS
NTAPI
RadeonGetPowerState(
    _In_ PVOID HwDeviceExtension,
    _In_ ULONG HwId,
    _In_ PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    PRADEONFB_DEVICE_EXTENSION Dev = HwDeviceExtension;
    UNREFERENCED_PARAMETER(HwId);

    if (VideoPowerControl == NULL)
        return ERROR_INVALID_PARAMETER;

    VideoPowerControl->Length = sizeof(*VideoPowerControl);
    VideoPowerControl->DPMSVersion = 0x100;
    VideoPowerControl->PowerState = Dev->PowerState;
    return NO_ERROR;
}

VP_STATUS
NTAPI
RadeonSetPowerState(
    _In_ PVOID HwDeviceExtension,
    _In_ ULONG HwId,
    _In_ PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    PRADEONFB_DEVICE_EXTENSION Dev = HwDeviceExtension;
    VIDEO_POWER_STATE State;
    VP_STATUS Status = NO_ERROR;
    UNREFERENCED_PARAMETER(HwId);

    if (!VideoPowerControl || VideoPowerControl->Length != sizeof(*VideoPowerControl))
        return ERROR_INVALID_PARAMETER;
    State = VideoPowerControl->PowerState;
    if (State < VideoPowerOn || State > VideoPowerOff)
        return ERROR_INVALID_FUNCTION;
    if (InterlockedCompareExchange(&Dev->DisplayBusy, 1, 0))
        return ERROR_BUSY;

    /* Keep timing and link clocks running while the panel is dark. */
    if (State != VideoPowerOn && !RadeonArubaStop(&Dev->Dma))
        Status = ERROR_BUSY;
    else if ((Dev->PowerState == VideoPowerOn) != (State == VideoPowerOn) &&
        (!Dev->ModeProgrammed || !RadeonPanelPower(Dev, State == VideoPowerOn)))
        Status = ERROR_INVALID_FUNCTION;
    if (Status == NO_ERROR)
        Dev->PowerState = State;
    if (Dev->PowerState == VideoPowerOn)
        RadeonStartDma(Dev);
    InterlockedExchange(&Dev->DisplayBusy, 0);
    return Status;
}

/* ATOM BRING-UP *************************************************************/

BOOLEAN
RadeonAtomBringUp(
    _Inout_ PRADEONFB_DEVICE_EXTENSION DeviceExtension)
{
    struct card_info *CardInfo = &DeviceExtension->CardInfo;

    if (!RadeonGetBios(DeviceExtension))
    {
        VideoPortDebugPrint(Error, "radeonfb: no usable ATOM VBIOS found\n");
        return FALSE;
    }

    CardInfo->dev = DeviceExtension;
    CardInfo->family = DeviceExtension->Family;
    CardInfo->reg_read = RadeonCailRegRead;
    CardInfo->reg_write = RadeonCailRegWrite;
    CardInfo->ioreg_read = RadeonCailRegRead;
    CardInfo->ioreg_write = RadeonCailRegWrite;
    CardInfo->mc_read = RadeonCailMcRead;
    CardInfo->mc_write = RadeonCailMcWrite;
    CardInfo->pll_read = RadeonCailPllRead;
    CardInfo->pll_write = RadeonCailPllWrite;

    DeviceExtension->AtomContext =
        atom_parse(CardInfo, DeviceExtension->Bios);
    if (DeviceExtension->AtomContext == NULL)
    {
        VideoPortDebugPrint(Error, "radeonfb: atom_parse failed\n");
        return FALSE;
    }

    if (atom_allocate_fb_scratch(DeviceExtension->AtomContext) != 0)
    {
        VideoPortDebugPrint(Error, "radeonfb: ATOM scratch alloc failed\n");
        return FALSE;
    }

    /* The adapter must have been POSTed (it is the boot display, or the
     * system BIOS initialized it).  Programming display tables on an
     * un-POSTed adapter would require running ASIC_Init first; that is out
     * of scope - decline and leave the device alone. */
    if (RadeonRegRead(DeviceExtension, CONFIG_MEMSIZE) == 0)
    {
        VideoPortDebugPrint(Warn,
            "radeonfb: adapter not POSTed, declining\n");
        return FALSE;
    }

    if (!RadeonAtomGetClockInfo(DeviceExtension))
    {
        VideoPortDebugPrint(Error, "radeonfb: no ATOM FirmwareInfo\n");
        return FALSE;
    }

    if (!RadeonAtomParseObjectTable(DeviceExtension))
    {
        VideoPortDebugPrint(Warn,
            "radeonfb: no supported display output found\n");
        return FALSE;
    }

    if (DeviceExtension->HasPanel &&
        !RadeonAtomGetLvdsInfo(DeviceExtension))
    {
        VideoPortDebugPrint(Error,
            "radeonfb: LCD present but no LVDS_Info table\n");
        return FALSE;
    }

    if (DeviceExtension->HasPanel)
    {
        PRADEONFB_TIMING Mode = &DeviceExtension->NativeMode;
        ULONG Stride = (Mode->HDisplay * 4 + 255) & ~255UL;

        if (Stride > DeviceExtension->FbMapLength / Mode->VDisplay)
            return FALSE;

        /* Never run LVDS transmitter commands against a DP link. */
        if (DeviceExtension->EncoderMode == ATOM_ENCODER_MODE_DP &&
            !RadeonCanKeepPanel(DeviceExtension, Mode))
        {
            VideoPortDebugPrint(Warn,
                "radeonfb: no active native eDP stream on CRTC0, declining\n");
            return FALSE;
        }
    }

    return TRUE;
}
