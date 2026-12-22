/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native videoport miniport for GF114 and GP106.
 *
 * With a firmware (GOP) framebuffer, scan out of it and leave display
 * ownership, clocks and the graphics engine untouched. A GF114 booted by
 * UEFI without a GOP driver has never been POSTed: run the VBIOS devinit
 * scripts, read EDID from each connector and drive one head per monitor,
 * each head as its own display device (DualView).
 */
#include "../uefifb/uefifb.h"
#include "scanout.h"
#include "submit.h"
#include "nvkm/nvkm_glue.h"
#include "gpu_selftest.h"
#include "nouveau_drm.h"
#include "drm/ndrm_proto.h"
#include "edid.h"
#include "../../displays/framebuf/opengl.h"
#include "nouveau_opengl.h"

#define NV_MMIO_FULL 0x01000000 /* PROM at 0x300000, PRAMIN at 0x700000 */
#define NV_ROM_MAX 0x20000
#define NV_GPU_HEAP 0x04000000ull /* 64 MiB of VRAM for engine objects, above the surfaces */
#define NV_USERD_BYTES (NV_GPU_CHIDS * 0x1000)

/* Service key + "\\Parameters", captured in DriverEntry. */
static WCHAR NvServiceKeyBuffer[256];
static UNICODE_STRING NvServiceKey;

typedef struct
{
    struct nvkm_device Device;
    struct nvkm_bios Bios;
    struct nv_disp Disp;
    struct nv_head_cfg Cfg[2];
    UCHAR Edid[2][EDID_BLOCK];
    ULONG Monitors;          /* monitors with a valid EDID (child devices) */
    ULONG Drivable;          /* digital monitors among them, Cfg[] order */
    ULONG Heads;             /* heads we drive, 0 = firmware owns display */
    PVOID Mmio;
    PHYSICAL_ADDRESS Bar1;
    ULONG Bar1Length;
    PVOID Userd;             /* CPU view of the USERD pages in BAR1 */
    ULONG UserdBar1;         /* their BAR1 offset, above the surfaces */
    NV_SELFTEST *Gpu;        /* engines, kept up after a passing self-test */
    NV_DRM *Drm;             /* the kernel ABI subset for Mesa, on Gpu */
    UCHAR Rom[NV_ROM_MAX];
} NV_HW;

typedef struct
{
    UEFIFB_DEVICE_EXTENSION Fb; /* Shared videoport callbacks expect this first. */
    ULONG Refresh, Chip;
    NV_QUEUE Queue; /* Unbound until PFIFO, GPU VM and copy objects are ready. */
    NV_HW *Hw;      /* GF114 display/EDID state, shared by both heads */
    ULONG Head;     /* the head this display device scans out */
    WCHAR OpenGLDriver[FB_OPENGL_NAME_CHARS]; /* the ICD, from OpenGLDriver */
} NV_EXTENSION;

static u32
NvHwRd32(void *Ctx, u32 Addr)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)((NV_HW *)Ctx)->Mmio + Addr));
}

static void
NvHwWr32(void *Ctx, u32 Addr, u32 Data)
{
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)((NV_HW *)Ctx)->Mmio + Addr), Data);
}

static u8
NvHwRd08(void *Ctx, u32 Addr)
{
    return READ_REGISTER_UCHAR((PUCHAR)((NV_HW *)Ctx)->Mmio + Addr);
}

static void
NvHwWr08(void *Ctx, u32 Addr, u8 Data)
{
    WRITE_REGISTER_UCHAR((PUCHAR)((NV_HW *)Ctx)->Mmio + Addr, Data);
}

static void
NvHwDelay(void *Ctx, u32 Usec)
{
    UNREFERENCED_PARAMETER(Ctx);
    /* VideoPortStallExecution() is meant for short waits: chunk it. */
    while (Usec)
    {
        ULONG Step = Usec > 50 ? 50 : Usec;
        VideoPortStallExecution(Step);
        Usec -= Step;
    }
}

static u64
NvHwNsec(void *Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    return KeQueryInterruptTime() * 100;
}

static void
NvHwLog(void *Ctx, int Level, const char *Fmt, ...)
{
    va_list Ap;
    UNREFERENCED_PARAMETER(Ctx);
    if (Level > NV_DBG_INFO)
        return;
    va_start(Ap, Fmt);
    vDbgPrintExWithPrefix("nouveau: ", DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, Fmt, Ap);
    va_end(Ap);
}

/* BAR1 accesses: only the USERD window is mapped for the CPU. */
static u32
NvHwBar1Rd32(void *Ctx, u32 Offset)
{
    NV_HW *Hw = Ctx;
    if (!Hw->Userd || Offset < Hw->UserdBar1 || Offset - Hw->UserdBar1 > NV_USERD_BYTES - 4)
        return 0xffffffff;
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)Hw->Userd + (Offset - Hw->UserdBar1)));
}

static void
NvHwBar1Wr32(void *Ctx, u32 Offset, u32 Data)
{
    NV_HW *Hw = Ctx;
    if (!Hw->Userd || Offset < Hw->UserdBar1 || Offset - Hw->UserdBar1 > NV_USERD_BYTES - 4)
        return;
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Hw->Userd + (Offset - Hw->UserdBar1)), Data);
}

static const struct nvkm_hw NvHwOps = {
    NvHwRd32, NvHwWr32, NvHwRd08, NvHwWr08, NvHwDelay, NvHwNsec, NvHwLog,
    NvHwBar1Rd32, NvHwBar1Wr32,
};

typedef struct
{
    ULONG GfxProbe;
    ULONG Drm;
} NV_PARAMETERS;

static NTSTATUS NTAPI
NvReadParameter(PWSTR Name, ULONG Type, PVOID Data, ULONG Length, PVOID Context, PVOID Entry)
{
    UNREFERENCED_PARAMETER(Context);
    if (Type == REG_DWORD && Length == sizeof(ULONG))
        *(PULONG)Entry = *(PULONG)Data;
    else
        DbgPrint("nouveau: Parameters\\%ws is not a REG_DWORD, using %lu\n", Name,
                 *(PULONG)Entry);
    return STATUS_SUCCESS;
}

/* Services\nouveau\Parameters: GfxProbe (REG_DWORD, default 1) runs the
 * PFIFO/PGRAPH bring-up and self-test after the modeset; 0 leaves both
 * engines in reset. Drm (REG_DWORD, default 1) then serves the nouveau
 * kernel ABI subset to Mesa (nouveau_drm.c); 0 keeps the engines to the
 * self-test. An absent value or key keeps the default. */
static VOID
NvQueryParameters(NV_PARAMETERS *P)
{
    RTL_QUERY_REGISTRY_TABLE Table[3];

    P->GfxProbe = 1;
    P->Drm = 1;
    if (!NvServiceKey.Length)
        return;
    RtlZeroMemory(Table, sizeof(Table));
    Table[0].QueryRoutine = NvReadParameter;
    Table[0].Name = L"GfxProbe";
    Table[0].EntryContext = &P->GfxProbe;
    Table[1].QueryRoutine = NvReadParameter;
    Table[1].Name = L"Drm";
    Table[1].EntryContext = &P->Drm;
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, NvServiceKey.Buffer, Table, P, NULL);
}

static void
NvTestLog(void *Ctx, const char *Fmt, ...)
{
    va_list Ap;
    UNREFERENCED_PARAMETER(Ctx);
    va_start(Ap, Fmt);
    vDbgPrintExWithPrefix("nouveau: ", DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, Fmt, Ap);
    va_end(Ap);
}

/* Shadow and parse the VBIOS from PROM, log what the card carries. */
static BOOLEAN
NvHwBios(NV_HW *Hw)
{
    u8 Types[4];
    u32 Size, Count, i;

    nvkm_device_setup(&Hw->Device, &NvHwOps, Hw, NV_GF114);
    Size = nvkm_bios_shadow_prom(&Hw->Device, Hw->Rom, sizeof(Hw->Rom));
    if (!Size || nvkm_bios_parse(&Hw->Device, &Hw->Bios, Hw->Rom, Size))
    {
        VideoPortDebugPrint(Error, "nouveau: no usable VBIOS in PROM (%lu bytes)\n", Size);
        return FALSE;
    }
    Count = nvkm_bios_images(&Hw->Bios, Types, RTL_NUMBER_OF(Types));
    for (i = 0; i < Count; i++)
        VideoPortDebugPrint(Error, "nouveau: VBIOS image %lu code type %02x (%s)\n", i,
                            Types[i], Types[i] == 0 ? "x86" : Types[i] == 3 ? "EFI" : "other");
    return TRUE;
}

/*
 * Read the EDID of every connector. Keep up to two monitors for the child
 * devices, and the digital ones among them as heads to drive.
 */
static VOID
NvHwMonitors(NV_HW *Hw, struct nv_connector *Out)
{
    struct nv_connector Conn[8];
    NV_EDID Info;
    int Count, i, Ret;

    Hw->Monitors = Hw->Drivable = 0;
    Count = nv_connectors(&Hw->Device, Conn, RTL_NUMBER_OF(Conn));
    for (i = 0; i < Count && Hw->Monitors < 2; i++)
    {
        UCHAR *E = Hw->Edid[Hw->Monitors];
        struct nv_mode *M = &Hw->Cfg[Hw->Drivable].mode;

        Ret = nv_edid_read(&Hw->Device, Conn[i].i2c, E, EDID_BLOCK);
        if (Ret)
        {
            VideoPortDebugPrint(Error, "nouveau: connector %u (DDC %u): no EDID (%d)\n",
                                Conn[i].index, Conn[i].i2c, Ret);
            continue;
        }
        if (!EdidParse(E, EDID_BLOCK, &Info))
        {
            VideoPortDebugPrint(Error, "nouveau: connector %u: invalid EDID\n", Conn[i].index);
            continue;
        }
        Hw->Monitors++;
        VideoPortDebugPrint(Error,
            "nouveau: connector %u: %s%04x \"%s\" %s, preferred %lux%lu %lu kHz\n",
            Conn[i].index, Info.Vendor, Info.Product, Info.Name,
            Info.Digital ? "digital" : "analog", Info.Preferred.HActive,
            Info.Preferred.VActive, Info.Preferred.Clock);
        if (!Info.Digital || !Conn[i].has_tmds)
        {
            /* DAC outputs are not driven yet: report the monitor only. */
            VideoPortDebugPrint(Error, "nouveau: connector %u: analog monitor not driven\n",
                                Conn[i].index);
            continue;
        }
        Out[Hw->Drivable] = Conn[i];
        M->clock = Info.Preferred.Clock;
        M->hactive = Info.Preferred.HActive;
        M->hfront = Info.Preferred.HFront;
        M->hsync = Info.Preferred.HSync;
        M->hblank = Info.Preferred.HBlank;
        M->vactive = Info.Preferred.VActive;
        M->vfront = Info.Preferred.VFront;
        M->vsync = Info.Preferred.VSync;
        M->vblank = Info.Preferred.VBlank;
        M->nhsync = !Info.Preferred.HSyncPositive;
        M->nvsync = !Info.Preferred.VSyncPositive;
        Hw->Drivable++;
    }
}

/* Lay the head surfaces out in BAR1 and bring the display up. */
static BOOLEAN
NvHwModeset(NV_HW *Hw, const struct nv_connector *Conn, ULONG Heads)
{
    struct nv_head_cfg Cfg[2];
    ULONGLONG Offset = 0;
    ULONG i;
    int Ret;

    for (i = 0; i < Heads; i++)
    {
        Cfg[i] = Hw->Cfg[i];
        Cfg[i].head = i;
        Cfg[i].outp = Conn[i].tmds;
        Cfg[i].pitch = (Cfg[i].mode.hactive * 4 + 0xff) & ~0xffu;
        Cfg[i].offset = Offset;
        Offset += ((ULONGLONG)Cfg[i].pitch * Cfg[i].mode.vactive + 0xfffff) & ~0xfffffull;
        Hw->Cfg[i] = Cfg[i]; /* keeps the BAR1 offset */
    }
    Ret = nv50_disp_bringup(&Hw->Disp, &Hw->Device, Cfg, Heads, Hw->Bar1Length);
    VideoPortDebugPrint(Error, "nouveau: modeset %lu head(s): %d (IED %lu, VPLL %lu)\n",
                        Heads, Ret, Hw->Disp.ied_scripts, Hw->Disp.vpll_sets);
    return Ret == 0;
}

/* Black the surfaces through BAR1 before the desktop paints them. */
static VOID
NvHwClear(PVOID Dev, NV_HW *Hw)
{
    PHYSICAL_ADDRESS Phys;
    ULONG i, Size;
    PVOID Va;

    for (i = 0; i < Hw->Heads; i++)
    {
        Phys.QuadPart = Hw->Bar1.QuadPart + Hw->Cfg[i].offset;
        Size = Hw->Cfg[i].pitch * Hw->Cfg[i].mode.vactive;
        Va = VideoPortGetDeviceBase(Dev, Phys, Size, FALSE);
        if (!Va)
            continue;
        VideoPortZeroDeviceMemory(Va, Size);
        VideoPortFreeDeviceBase(Dev, Va);
    }
}

/*
 * Bring PFIFO and PGRAPH up behind the running display and prove them with
 * the self-test (gpu_selftest.c). Any failure leaves both engines in reset
 * and the scanout as it is; the desktop comes up either way.
 */
static VOID
NvHwGpu(PVOID Dev, NV_HW *Hw)
{
    NV_PARAMETERS Parameters;
    PHYSICAL_ADDRESS Phys;
    NV_STAGE Stage;

    NvQueryParameters(&Parameters);
    if (!Parameters.GfxProbe)
    {
        VideoPortDebugPrint(Error, "nouveau: gpu: GfxProbe is 0, PFIFO/PGRAPH left in reset\n");
        return;
    }
    Hw->UserdBar1 = (Hw->Disp.bar1_scanout + 0xfffff) & ~0xfffffu;
    if ((ULONGLONG)Hw->UserdBar1 + NV_USERD_BYTES > Hw->Bar1Length)
    {
        VideoPortDebugPrint(Error, "nouveau: gpu: self-test SKIP: BAR1 %lu MiB has no room for USERD\n",
                            Hw->Bar1Length >> 20);
        return;
    }
    Phys.QuadPart = Hw->Bar1.QuadPart + Hw->UserdBar1;
    Hw->Userd = VideoPortGetDeviceBase(Dev, Phys, NV_USERD_BYTES, FALSE);
    Hw->Gpu = VideoPortAllocatePool(Dev, VpNonPagedPool, sizeof(*Hw->Gpu), 'vuoN');
    if (!Hw->Userd || !Hw->Gpu)
    {
        VideoPortDebugPrint(Error, "nouveau: gpu: self-test SKIP: no memory\n");
        goto Fail;
    }
    VideoPortDebugPrint(Error, "nouveau: gpu: self-test start: VRAM %lu MiB, heap %08lx, USERD BAR1 %08lx of %lu MiB, PMC %08lx\n",
                        (ULONG)(Hw->Disp.vram_size >> 20), (ULONG)NV_GPU_HEAP, Hw->UserdBar1,
                        Hw->Bar1Length >> 20, NvHwRd32(Hw, 0x000200));
    Stage = NvSelfTest(Hw->Gpu, &Hw->Device, &Hw->Disp, NV_GPU_HEAP, Hw->UserdBar1,
                       NvTestLog, NULL);
    if (Stage == NvStagePass)
    {
        NV_DRM_SETUP Setup;
        if (!Parameters.Drm)
        {
            VideoPortDebugPrint(Error, "nouveau: drm: Drm is 0, no kernel ABI for Mesa\n");
            return;
        }
        VideoPortZeroMemory(&Setup, sizeof(Setup));
        Setup.HwDeviceExtension = Dev;
        Setup.Gpu = &Hw->Gpu->Gpu;
        Setup.Bar1 = Hw->Bar1;
        Setup.Bar1Length = Hw->Bar1Length;
        Setup.Bar1Start = (Hw->UserdBar1 + NV_USERD_BYTES + 0xfffff) & ~0xfffffu;
        Setup.DeviceId = 0x1200;
        Setup.HeapStart = NV_GPU_HEAP + NV_HEAP_PAGES * 0x1000ull;
        Hw->Drm = NvDrmCreate(&Setup);
        return;
    }
Fail:
    if (Hw->Gpu)
        VideoPortFreePool(Dev, Hw->Gpu);
    Hw->Gpu = NULL;
    if (Hw->Userd)
        VideoPortFreeDeviceBase(Dev, Hw->Userd);
    Hw->Userd = NULL;
}

static VOID
NvConfigureHead(NV_EXTENSION *Dev, NV_HW *Hw, ULONG Head)
{
    LOADER_PARAMETER_FRAMEBUFFER Fb = {0};
    const struct nv_head_cfg *Cfg = &Hw->Cfg[Head];
    NV_MODE Mode = {0};

    Fb.FrameBufferBase.QuadPart = Hw->Bar1.QuadPart + Cfg->offset;
    Fb.FrameBufferSize = Cfg->pitch * Cfg->mode.vactive;
    Fb.HorizontalResolution = Cfg->mode.hactive;
    Fb.VerticalResolution = Cfg->mode.vactive;
    Fb.PixelsPerScanLine = Cfg->pitch / 4;
    Fb.PixelFormat = 32;
    Fb.RedMask = 0x00ff0000;
    Fb.GreenMask = 0x0000ff00;
    Fb.BlueMask = 0x000000ff;
    Fb.Reserved = 0xff000000;
    UefiFbConfigure(&Dev->Fb, &Fb, Fb.FrameBufferSize);
    Dev->Hw = Hw;
    Dev->Head = Head;
    Dev->Chip = NV_GF114;
    Mode.Clock = Cfg->mode.clock;
    Mode.HActive = Cfg->mode.hactive;
    Mode.HBlank = Cfg->mode.hblank;
    Mode.VActive = Cfg->mode.vactive;
    Mode.VBlank = Cfg->mode.vblank;
    Dev->Refresh = NvModeRefresh(&Mode);
}

/*
 * No GOP framebuffer: take the display over. POST when the option ROM never
 * ran, find the monitors, drive a head for each and expose the second head
 * as a secondary display device.
 */
static VP_STATUS
NvTakeOver(NV_EXTENSION *Dev, PHYSICAL_ADDRESS Registers, ULONGLONG Aperture,
           ULONG Length, PVIDEO_PORT_CONFIG_INFO Config)
{
    struct nv_connector Conn[2];
    NV_EXTENSION *Second;
    NV_HW *Hw;
    ULONG Boot;
    int Ret;

    Hw = VideoPortAllocatePool(Dev, VpNonPagedPool, sizeof(*Hw), 'vuoN');
    if (!Hw)
        return ERROR_NOT_ENOUGH_MEMORY;
    VideoPortZeroMemory(Hw, sizeof(*Hw));
    Hw->Bar1.QuadPart = Aperture;
    Hw->Bar1Length = Length;
    Hw->Mmio = VideoPortGetDeviceBase(Dev, Registers, NV_MMIO_FULL, FALSE);
    if (!Hw->Mmio)
        goto Fail;
    Boot = NvHwRd32(Hw, 0);
    if (NvIdentify(0x1200, Boot) != NV_GF114 || !NvHwBios(Hw))
        goto Fail;

    VideoPortDebugPrint(Error, "nouveau: no GOP framebuffer; GPU %s (0x2240c %08lx)\n",
                        nvkm_devinit_needs_post(&Hw->Device) ? "not POSTed" : "POSTed",
                        NvHwRd32(Hw, 0x02240c));
    if (nvkm_devinit_needs_post(&Hw->Device))
    {
        Ret = nvkm_devinit_run(&Hw->Device);
        VideoPortDebugPrint(Error, "nouveau: devinit %d, %lu ops, POST %s\n", Ret,
                            Hw->Device.init_ops,
                            nvkm_devinit_needs_post(&Hw->Device) ? "incomplete" : "done");
        if (Ret || nvkm_devinit_needs_post(&Hw->Device))
            goto Fail;
    }

    NvHwMonitors(Hw, Conn);
    if (!Hw->Drivable)
    {
        VideoPortDebugPrint(Error, "nouveau: no digital monitor found\n");
        goto Fail;
    }
    Hw->Heads = Hw->Drivable;
    if (!NvHwModeset(Hw, Conn, Hw->Heads))
    {
        /* Keep one picture rather than none. */
        if (Hw->Heads < 2 || !NvHwModeset(Hw, Conn, 1))
            goto Fail;
        Hw->Heads = 1;
    }
    NvHwClear(Dev, Hw);
    NvHwGpu(Dev, Hw);
    NvConfigureHead(Dev, Hw, 0);

    if (Hw->Heads > 1)
    {
        if (VideoPortCreateSecondaryDisplay(Dev, (PVOID *)&Second, 0) == NO_ERROR)
        {
            NvConfigureHead(Second, Hw, 1);
            /* One adapter, one ICD. */
            VideoPortMoveMemory(Second->OpenGLDriver, Dev->OpenGLDriver,
                                sizeof(Second->OpenGLDriver));
        }
        else
        {
            VideoPortDebugPrint(Error, "nouveau: no secondary display device\n");
        }
    }

    Config->NumEmulatorAccessEntries = 0;
    Config->HardwareStateSize = 0;
    Config->VdmPhysicalVideoMemoryAddress = Dev->Fb.FrameBufferPhysical;
    Config->VdmPhysicalVideoMemoryLength = Dev->Fb.FrameBufferSize;
    VideoPortDebugPrint(Error, "nouveau: PCI 10de:1200 NV%03x driving %lu head(s), %lux%lu\n",
                        NV_GF114, Hw->Heads, Dev->Fb.ScreenWidth, Dev->Fb.ScreenHeight);
    return NO_ERROR;

Fail:
    if (Hw->Mmio)
        VideoPortFreeDeviceBase(Dev, Hw->Mmio);
    VideoPortFreePool(Dev, Hw);
    return ERROR_DEV_NOT_EXIST;
}

/* GOP path on a GF114: read the monitors' EDID without touching display. */
static VOID
NvProbeMonitors(NV_EXTENSION *Dev, PVOID Base)
{
    struct nv_connector Conn[2];
    NV_HW *Hw = VideoPortAllocatePool(Dev, VpNonPagedPool, sizeof(*Hw), 'vuoN');

    if (!Hw)
        return;
    VideoPortZeroMemory(Hw, sizeof(*Hw));
    Hw->Mmio = Base;
    if (NvHwBios(Hw))
        NvHwMonitors(Hw, Conn);
    Hw->Mmio = NULL;
    Dev->Hw = Hw;
}

static ULONG
NvRead(void *Base, ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)Base + Offset));
}

/* OpenGLDriver (REG_SZ) of the device key names the ICD (nouveau.inf:
 * RosMesa); anything else names none and GL stays in software. */
static VP_STATUS NTAPI
NvReadOpenGl(PVOID Device, PVOID Context, PWSTR Name, PVOID Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Name);
    return NvOpenGlName(Context, Data, Length) ? NO_ERROR : ERROR_INVALID_PARAMETER;
}

static VP_STATUS NTAPI
NvFind(PVOID Extension, PVOID Context, PWSTR Arguments,
       PVIDEO_PORT_CONFIG_INFO Config, PUCHAR Again)
{
    NV_EXTENSION *Dev = Extension;
    VIDEO_ACCESS_RANGE Ranges[16] = {0};
    PCI_COMMON_CONFIG Pci;
    LOADER_PARAMETER_FRAMEBUFFER Fb;
    ULONG Slot, Index, Chip, Size, Length = 0, RegLength = 0;
    ULONG *Bars = Pci.u.type0.BaseAddresses;
    PHYSICAL_ADDRESS Registers;
    ULONGLONG Aperture;
    PVOID Base;
    BOOLEAN FoundRegisters = FALSE;
    USHORT Vendor = 0x10de;
    BOOLEAN Gop;

    *Again = FALSE;
    VideoPortZeroMemory(Dev, sizeof(*Dev));
    if (Config->Length < sizeof(*Config))
        return ERROR_DEV_NOT_EXIST;
    if (VideoPortGetRegistryParameters(Dev, L"OpenGLDriver", FALSE, NvReadOpenGl,
                                       Dev->OpenGLDriver) != NO_ERROR)
        Dev->OpenGLDriver[0] = 0;
    Gop = InbvGetGopFrameBufferInfo(&Fb);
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
        {
            FoundRegisters = TRUE;
            RegLength = Range->RangeLength;
        }
    }
    if (!Gop)
    {
        if (Pci.DeviceID != 0x1200 || !FoundRegisters || RegLength < NV_MMIO_FULL ||
            !Length)
            return ERROR_DEV_NOT_EXIST;
        return NvTakeOver(Dev, Registers, Aperture, Length, Config);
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
    if (Chip == NV_GF114)
        NvProbeMonitors(Dev, Base);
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

    if (Request->IoControlCode == IOCTL_NOUVEAU_DRM)
    {
        Request->StatusBlock->Status = NvDrmIoctl(Dev->Hw ? Dev->Hw->Drm : NULL, Request);
        return TRUE;
    }
    if (Request->IoControlCode == IOCTL_FB_QUERY_OPENGL)
    {
        BOOLEAN Small;
        Request->StatusBlock->Information =
            NvOpenGlQuery(Dev->OpenGLDriver, Request->OutputBuffer,
                          Request->OutputBufferLength, &Small);
        Request->StatusBlock->Status = Small ? ERROR_INSUFFICIENT_BUFFER : NO_ERROR;
        return TRUE;
    }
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
    NV_EXTENSION *Dev = Extension;
    ULONG Monitors = Dev->Hw ? Dev->Hw->Monitors : 1;

    if (!Info || Info->Size < sizeof(*Info) || !Type || !Uid || !Unused ||
        !Info->ChildIndex)
        return VIDEO_ENUM_INVALID_DEVICE;
    *Unused = 0;
    if (Info->ChildIndex == DISPLAY_ADAPTER_HW_ID)
        *Type = VideoChip;
    else if (Info->ChildIndex >= 1 && Info->ChildIndex <= Monitors)
    {
        /* One child per monitor, with the EDID read over its DDC bus. */
        if (Descriptor)
        {
            VideoPortZeroMemory(Descriptor, Info->ChildDescriptorSize);
            if (Dev->Hw && Info->ChildDescriptorSize >= EDID_BLOCK)
                VideoPortMoveMemory(Descriptor, Dev->Hw->Edid[Info->ChildIndex - 1],
                                    EDID_BLOCK);
        }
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

    /* Context2 is the service key; keep it for Parameters (NvQueryParameters). */
    NvServiceKey.Buffer = NvServiceKeyBuffer;
    NvServiceKey.MaximumLength = sizeof(NvServiceKeyBuffer);
    if (!Context2 || !NT_SUCCESS(RtlAppendUnicodeStringToString(&NvServiceKey, Context2)) ||
        !NT_SUCCESS(RtlAppendUnicodeToString(&NvServiceKey, L"\\Parameters")))
        NvServiceKey.Length = 0;
    return VideoPortInitialize(Context1, Context2, &Init, NULL);
}
