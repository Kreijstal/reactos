/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver state and the interface between its parts
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */
#pragma once

#ifdef INTEL_HOST_TEST
#include "test_host.h"
#else
#include <ntddk.h>
#include <dderror.h>
#define __BROKEN__                      /* miniport.h repeats INTERFACE_TYPE */
#include <miniport.h>
#undef __BROKEN__
#include <video.h>
#include <devioctl.h>
#define VP_PRINT(...) DbgPrint("intelfb: " __VA_ARGS__)
#endif
#include "intel_regs.h"

typedef enum { OutputNone, OutputEdp, OutputDp, OutputHdmi } INTEL_OUTPUT_TYPE;

typedef struct
{
    ULONG Clock;                        /* kHz */
    USHORT HDisplay, HSyncStart, HSyncEnd, HTotal;
    USHORT VDisplay, VSyncStart, VSyncEnd, VTotal;
    BOOLEAN PositiveHSync, PositiveVSync;
} INTEL_TIMING;

/* What the Video BIOS Table says about one port */
typedef struct
{
    INTEL_OUTPUT_TYPE Type;
    BOOLEAN IsHdmiToo;                  /* DP++: HDMI works on the same pins */
    UCHAR DdcPin;                       /* GMBUS pin, or 0 */
    UCHAR AuxPort;                      /* DDI number of the AUX channel */
    UCHAR HdmiLevel;                    /* buffer translation entry */
    BOOLEAN LaneReversal;
} INTEL_VBT_PORT;

typedef struct
{
    BOOLEAN Valid;
    USHORT Version;
    INTEL_VBT_PORT Ports[4];
    UCHAR PanelType;
    BOOLEAN HasPanelTiming;
    INTEL_TIMING PanelTiming;
    BOOLEAN PanelIs18Bpp;
    BOOLEAN LowVswing;
    USHORT T1T3, T8, T9, T10, T11T12;   /* 100 us units, 0 if unknown */
    BOOLEAN HasBacklight;
    BOOLEAN BacklightActiveLow;
    USHORT BacklightHz;
    UCHAR BacklightMin;
} INTEL_VBT;

typedef struct
{
    ULONG R, N, P;
} INTEL_WRPLL;

typedef struct
{
    INTEL_OUTPUT_TYPE Type;             /* OutputNone: port not wired */
    ULONG Port;                         /* DDI number */
    ULONG Trans;                        /* transcoder */
    ULONG Pipe;
    const INTEL_VBT_PORT *Vbt;
    BOOLEAN Present;                    /* hotplug pin, outputs other than the panel */
    BOOLEAN Connected;                  /* and we know how to drive it */
    BOOLEAN Active;                     /* transcoder runs, programmed by us or the firmware */
    BOOLEAN HasEdid;
    BOOLEAN IsHdmiSink;                 /* HDMI vendor block present, not DVI */
    INTEL_TIMING Timing;                /* what the monitor is driven with */
    ULONG Bpp;                          /* on the link: 18 or 24 */
    UCHAR Dpcd[16];
    ULONG LinkRate;                     /* symbol clock, kHz */
    ULONG Lanes;
    UCHAR Edid[256];
} INTEL_OUTPUT;

#define INTEL_MAX_OUTPUTS   4
#define INTEL_CURSOR_SIDE   64
#define INTEL_CURSOR_BYTES  (INTEL_CURSOR_SIDE * INTEL_CURSOR_SIDE * 4)

typedef struct
{
    ULONG Cntr, Stride, Surf, Offset, Src, PfCtl, PfPos, PfSize;
} INTEL_PLANE_STATE;

/* Blitter: one context, polled */
typedef struct
{
    BOOLEAN Ready;
    BOOLEAN Failed;
    PULONG Memory;                      /* system memory, coherent with the engines */
    ULONGLONG MemoryPhysical;
    ULONG MemoryLength;
    ULONG Tail;
    ULONG Seqno;
    UCHAR CsbRead;
} INTEL_BLT;

typedef struct _INTEL_GPU
{
    PUCHAR Regs;                        /* BAR 0 */
    ULONG GttBytes;
    ULONG StolenBase, StolenSize;

    /* The screen: at the start of stolen memory and of the aperture */
    ULONG ScreenLength;                 /* bytes that modes may use */
    ULONG CursorOffset;                 /* in the aperture */
    ULONG Width, Height, Stride;
    BOOLEAN ScreenOn;
    BOOLEAN CursorOn;
    LONG CursorX, CursorY;

    INTEL_VBT Vbt;
    INTEL_OUTPUT Outputs[INTEL_MAX_OUTPUTS];
    ULONG Primary;                      /* index of the output that names the modes */
    ULONG CdClk, RawClk;                /* kHz */
    ULONG Wm0Latency;                   /* 100 ns */
    BOOLEAN PowerWell;

    /* The panel */
    ULONG FirmwareTrans[DDI_BUF_TRANS_ENTRIES * 2];
    BOOLEAN HasFirmwareTrans;
    ULONGLONG PanelOffTime;             /* ms, 0 while powered */
    ULONG PanelT3, PanelT12;            /* ms */
    ULONG BacklightPeriod;              /* PWM ticks */
    UCHAR Brightness;                   /* percent */
    INTEL_PLANE_STATE Firmware;
    BOOLEAN HasFirmwarePlane;

    INTEL_BLT Blt;
} INTEL_GPU, *PINTEL_GPU;

/* intelfb.c, or the test's model */
ULONG IntelRead(PINTEL_GPU Gpu, ULONG Offset);
VOID IntelWrite(PINTEL_GPU Gpu, ULONG Offset, ULONG Value);
VOID IntelStallUs(ULONG Microseconds);
VOID IntelSleepMs(ULONG Milliseconds);
ULONGLONG IntelTimeMs(VOID);

/* intel_vbt.c */
BOOLEAN IntelParseVbt(INTEL_VBT *Vbt, const UCHAR *Data, ULONG Length);
BOOLEAN IntelParseDtd(INTEL_TIMING *Timing, const UCHAR *Dtd);
BOOLEAN IntelEdidValid(const UCHAR *Edid);
BOOLEAN IntelEdidTiming(const UCHAR *Edid, ULONG MaxClock, INTEL_TIMING *Timing);
BOOLEAN IntelEdidIsHdmi(const UCHAR *Edid);
BOOLEAN IntelCalcWrpll(ULONG Clock, INTEL_WRPLL *Pll);
VOID IntelLinkMN(ULONGLONG M, ULONGLONG N, PULONG OutM, PULONG OutN);

/* intel_dp.c */
BOOLEAN IntelDpcdRead(PINTEL_GPU Gpu, ULONG Aux, ULONG Address, PUCHAR Data, ULONG Length);
BOOLEAN IntelDpcdWrite(PINTEL_GPU Gpu, ULONG Aux, ULONG Address, const UCHAR *Data, ULONG Length);
BOOLEAN IntelAuxReadEdid(PINTEL_GPU Gpu, ULONG Aux, PUCHAR Edid);
BOOLEAN IntelGmbusReadEdid(PINTEL_GPU Gpu, UCHAR Pin, PUCHAR Edid);
BOOLEAN IntelDpTrain(PINTEL_GPU Gpu, INTEL_OUTPUT *Output);
VOID IntelDpTrainEnd(PINTEL_GPU Gpu, INTEL_OUTPUT *Output);
VOID IntelLoadBufTrans(PINTEL_GPU Gpu, INTEL_OUTPUT *Output);

/* intel_display.c */
BOOLEAN IntelWait(PINTEL_GPU Gpu, ULONG Offset, ULONG Mask, ULONG Value, ULONG Milliseconds);
BOOLEAN IntelDisplayInit(PINTEL_GPU Gpu);
BOOLEAN IntelHotplug(PINTEL_GPU Gpu);
BOOLEAN IntelSetMode(PINTEL_GPU Gpu, ULONG Width, ULONG Height, ULONG Stride);
VOID IntelScreenOff(PINTEL_GPU Gpu);
VOID IntelRestoreFirmware(PINTEL_GPU Gpu);
VOID IntelSetBrightness(PINTEL_GPU Gpu, UCHAR Percent);
VOID IntelCursorUpdate(PINTEL_GPU Gpu);

/* intel_gt.c */
VOID IntelMapStolen(PINTEL_GPU Gpu, ULONG Bytes);
VOID IntelWriteGtt(PINTEL_GPU Gpu, ULONG Index, ULONGLONG Pte);
VOID IntelFlushGtt(PINTEL_GPU Gpu);
BOOLEAN IntelWakeEngines(PINTEL_GPU Gpu);
VOID IntelSetupPat(PINTEL_GPU Gpu);
BOOLEAN IntelBltInit(PINTEL_GPU Gpu);
VOID IntelBltStop(PINTEL_GPU Gpu);
/* Rects are left, top, right, bottom. A copy takes (x + Dx, y + Dy). */
BOOLEAN IntelBltFill(PINTEL_GPU Gpu, ULONG Color, const LONG (*Rects)[4], ULONG Count);
BOOLEAN IntelBltCopy(PINTEL_GPU Gpu, LONG Dx, LONG Dy, const LONG (*Rects)[4], ULONG Count);
/* Memory layout of the blitter: ring, status page, context, page tables */
#define BLT_RING_BYTES      0x4000
#define BLT_STATUS_OFFSET   0x4000
#define BLT_CONTEXT_OFFSET  0x5000      /* 2 pages, then a spare one */
#define BLT_PML4_OFFSET     0x8000
#define BLT_PDP_OFFSET      0x9000
#define BLT_PD_OFFSET       0xa000
#define BLT_PT_OFFSET       0xb000      /* 2 MB of the screen each */
#define BLT_MAX_PT          64
#define BLT_MEMORY_BYTES    (BLT_PT_OFFSET + BLT_MAX_PT * 0x1000)
#define BLT_GGTT_BASE       0x20000000  /* past the 256 MB aperture */
