/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Outputs, panel power, backlight, and mode setting
 * COPYRIGHT:   Copyright (c) 2006-2024 Intel Corporation (Linux drivers/gpu/drm/i915:
 *              intel_display.c, intel_ddi.c, intel_pps.c, intel_backlight.c, intel_cdclk.c,
 *              i9xx_wm.c)
 *              Copyright 2026 Kreijstal
 */

#include "intel.h"

#define DP_SET_POWER            0x600

BOOLEAN
IntelWait(PINTEL_GPU Gpu, ULONG Offset, ULONG Mask, ULONG Value, ULONG Milliseconds)
{
    ULONG i;

    for (i = 0; i < 100; ++i)
    {
        if ((IntelRead(Gpu, Offset) & Mask) == Value)
            return TRUE;
        IntelStallUs(10);
    }
    for (i = 1; i < Milliseconds; ++i)
    {
        IntelSleepMs(1);
        if ((IntelRead(Gpu, Offset) & Mask) == Value)
            return TRUE;
    }
    return (IntelRead(Gpu, Offset) & Mask) == Value;
}

static VOID
Modify(PINTEL_GPU Gpu, ULONG Offset, ULONG Clear, ULONG Set)
{
    IntelWrite(Gpu, Offset, (IntelRead(Gpu, Offset) & ~Clear) | Set);
}

/* POWER WELL ****************************************************************/

/* Everything but pipe A, the eDP transcoder and DDI A is behind this well */
static BOOLEAN
SetPowerWell(PINTEL_GPU Gpu, BOOLEAN On)
{
    if (On)
    {
        IntelWrite(Gpu, PWR_WELL_DRIVER, PWR_WELL_REQUEST);
        if (!IntelWait(Gpu, PWR_WELL_DRIVER, PWR_WELL_STATE, PWR_WELL_STATE, 20))
        {
            VP_PRINT("the display power well does not start\n");
            return FALSE;
        }
    }
    else
        IntelWrite(Gpu, PWR_WELL_DRIVER, 0);
    /* The request the firmware left would keep the well on forever */
    if (IntelRead(Gpu, PWR_WELL_BIOS) & PWR_WELL_REQUEST)
        IntelWrite(Gpu, PWR_WELL_BIOS, 0);
    Gpu->PowerWell = On;
    return TRUE;
}

/* PANEL POWER ***************************************************************/

static BOOLEAN
PanelIsOn(PINTEL_GPU Gpu)
{
    return (IntelRead(Gpu, PP_STATUS) & (PP_ON | PP_SEQUENCE_MASK | PP_CYCLE_ACTIVE | PP_STATE_MASK)) ==
           (PP_ON | PP_STATE_ON_IDLE);
}

static VOID
PanelControl(PINTEL_GPU Gpu, ULONG Clear, ULONG Set)
{
    ULONG Value = IntelRead(Gpu, PP_CONTROL) & 0xffff;

    IntelWrite(Gpu, PP_CONTROL, PP_UNLOCK | (Value & ~Clear) | Set);
    IntelRead(Gpu, PP_CONTROL);
}

/* T12: the time a panel must stay without power */
static VOID
PanelWaitCycle(PINTEL_GPU Gpu)
{
    ULONGLONG Off;

    if (!Gpu->PanelOffTime)
        return;
    Off = IntelTimeMs() - Gpu->PanelOffTime;
    if (Off < Gpu->PanelT12)
        IntelSleepMs((ULONG)(Gpu->PanelT12 - Off));
    Gpu->PanelOffTime = 0;
}

/* Powers the panel's AUX channel without a picture. Returns whether VDD was forced. */
static BOOLEAN
PanelVddOn(PINTEL_GPU Gpu)
{
    if ((IntelRead(Gpu, PP_STATUS) & PP_ON) || (IntelRead(Gpu, PP_CONTROL) & PP_FORCE_VDD))
        return FALSE;
    PanelWaitCycle(Gpu);
    PanelControl(Gpu, 0, PP_FORCE_VDD);
    IntelSleepMs(Gpu->PanelT3);
    return TRUE;
}

static VOID
PanelVddOff(PINTEL_GPU Gpu)
{
    if (!(IntelRead(Gpu, PP_CONTROL) & PP_FORCE_VDD))
        return;
    PanelControl(Gpu, PP_FORCE_VDD, 0);
    if (!(IntelRead(Gpu, PP_STATUS) & PP_ON))
        Gpu->PanelOffTime = IntelTimeMs();
}

static BOOLEAN
PanelOn(PINTEL_GPU Gpu)
{
    if (PanelIsOn(Gpu))
        return TRUE;
    if (!(IntelRead(Gpu, PP_CONTROL) & PP_FORCE_VDD))
        PanelWaitCycle(Gpu);
    /* The sequencer's own cycle delay */
    IntelWait(Gpu, PP_STATUS, PP_ON | PP_SEQUENCE_MASK | PP_CYCLE_ACTIVE, 0, 5000);
    PanelControl(Gpu, 0, PP_POWER_ON | PP_RESET);
    if (!IntelWait(Gpu, PP_STATUS, PP_ON | PP_SEQUENCE_MASK | PP_CYCLE_ACTIVE | PP_STATE_MASK,
                   PP_ON | PP_STATE_ON_IDLE, 5000))
    {
        VP_PRINT("panel power does not come up, status 0x%lx\n", IntelRead(Gpu, PP_STATUS));
        return FALSE;
    }
    PanelControl(Gpu, PP_FORCE_VDD, 0);
    return TRUE;
}

static VOID
PanelOff(PINTEL_GPU Gpu)
{
    PanelControl(Gpu, PP_POWER_ON | PP_RESET | PP_FORCE_VDD | PP_BACKLIGHT, 0);
    IntelWait(Gpu, PP_STATUS, PP_ON | PP_SEQUENCE_MASK, 0, 5000);
    Gpu->PanelOffTime = IntelTimeMs();
}

/*
 * The delay registers: keep what the firmware set, as the board's firmware
 * knows best, and fill them from the VBT when they are empty.
 */
static VOID
PanelInitSequencer(PINTEL_GPU Gpu)
{
    ULONG On = IntelRead(Gpu, PP_ON_DELAYS), Off = IntelRead(Gpu, PP_OFF_DELAYS);
    ULONG Div = IntelRead(Gpu, PP_DIVISOR);
    ULONG T3 = (On >> 16) & 0x1fff, T8 = On & 0x1fff;
    ULONG T10 = (Off >> 16) & 0x1fff, T9 = Off & 0x1fff;
    ULONG T12 = (Div & 0x1f) ? ((Div & 0x1f) - 1) * 1000 : 0;
    BOOLEAN Empty = !T3 && !T10 && !T12;

    /* The limits of the eDP specification stand in for what nobody says */
    T3 = max(T3, (ULONG)Gpu->Vbt.T1T3);
    T10 = max(T10, (ULONG)Gpu->Vbt.T10);
    T12 = max(T12, (ULONG)Gpu->Vbt.T11T12);
    if (!T3)
        T3 = 2100;
    if (!T10)
        T10 = 5000;
    if (!T12)
        T12 = 5100;
    if (T3 > 0x1fff)
        T3 = 0x1fff;
    if (T10 > 0x1fff)
        T10 = 0x1fff;
    Gpu->PanelT3 = (T3 + 9) / 10;
    /* The off sequence ends T10 after the link stops; T12 counts from there */
    Gpu->PanelT12 = (T12 + 9) / 10 + 100;

    if (Empty)
    {
        /* T8 and T9 are waited for in software */
        IntelWrite(Gpu, PP_ON_DELAYS, T3 << 16 | max(T8, 1));
        IntelWrite(Gpu, PP_OFF_DELAYS, T10 << 16 | max(T9, 1));
        IntelWrite(Gpu, PP_DIVISOR, (Gpu->RawClk / 1000 * 100 / 2 - 1) << 8 |
                                    min((T12 + 999) / 1000 + 1, 0x1f));
    }
    PanelControl(Gpu, 0, 0);            /* unlock */
}

/* BACKLIGHT *****************************************************************/

static ULONG
BacklightDuty(PINTEL_GPU Gpu)
{
    ULONG Min = Gpu->BacklightPeriod * Gpu->Vbt.BacklightMin / 255;

    /* A driver that turns the screen dark at 0 % cannot be told from a hang */
    Min = max(Min, Gpu->BacklightPeriod / 50);
    return Min + (ULONG)((ULONGLONG)(Gpu->BacklightPeriod - Min) * Gpu->Brightness / 100);
}

static VOID
BacklightInit(PINTEL_GPU Gpu)
{
    ULONG Ctl1 = IntelRead(Gpu, BLC_PCH_CTL1), Ctl2 = IntelRead(Gpu, BLC_PCH_CTL2);
    ULONG Duty, Hz, Step;

    Gpu->BacklightPeriod = Ctl2 >> 16;
    if (!Gpu->BacklightPeriod)
    {
        /* The PWM counts 128 or 16 periods of a 24 MHz clock per step */
        Hz = Gpu->Vbt.BacklightHz ? Gpu->Vbt.BacklightHz : 200;
        Step = (IntelRead(Gpu, SOUTH_CHICKEN2) & LPT_PWM_GRANULARITY) ? 128 : 16;
        Gpu->BacklightPeriod = min(24000000 / (Hz * Step), 0xffff);
    }
    /* Without the override, the PCH takes the duty cycle from the CPU's PWM */
    if (!(Ctl1 & BLC_PCH_OVERRIDE) && (IntelRead(Gpu, BLC_CPU_CTL2) & BLC_ENABLE))
        Duty = IntelRead(Gpu, BLC_CPU_CTL) & 0xffff;
    else
        Duty = Ctl2 & 0xffff;
    if (!(Ctl1 & BLC_ENABLE) || !Duty)
        Gpu->Brightness = 100;
    else
    {
        Duty = min(Duty, Gpu->BacklightPeriod);
        if (Ctl1 & BLC_PCH_POLARITY)
            Duty = Gpu->BacklightPeriod - Duty;
        Gpu->Brightness = (UCHAR)((Duty * 100ULL + Gpu->BacklightPeriod / 2) / Gpu->BacklightPeriod);
        if (Gpu->Brightness < 10)
            Gpu->Brightness = 10;
    }
}

static VOID
BacklightWrite(PINTEL_GPU Gpu, ULONG Duty)
{
    if (Gpu->Vbt.BacklightActiveLow)
        Duty = Gpu->BacklightPeriod - Duty;
    IntelWrite(Gpu, BLC_PCH_CTL2, Gpu->BacklightPeriod << 16 | Duty);
}

static VOID
BacklightOn(PINTEL_GPU Gpu)
{
    ULONG Polarity = Gpu->Vbt.BacklightActiveLow ? BLC_PCH_POLARITY : 0;

    BacklightWrite(Gpu, BacklightDuty(Gpu));
    IntelWrite(Gpu, BLC_PCH_CTL1, Polarity | BLC_PCH_OVERRIDE);
    IntelRead(Gpu, BLC_PCH_CTL1);
    IntelWrite(Gpu, BLC_PCH_CTL1, Polarity | BLC_PCH_OVERRIDE | BLC_ENABLE);
    if (IntelRead(Gpu, BLC_CPU_CTL2) & BLC_ENABLE)
        IntelWrite(Gpu, BLC_CPU_CTL2, IntelRead(Gpu, BLC_CPU_CTL2) & ~BLC_ENABLE);
    if (!(IntelRead(Gpu, PP_CONTROL) & PP_BACKLIGHT))
    {
        /* T8: valid video before light */
        IntelSleepMs(max((Gpu->Vbt.T8 + 9) / 10, 1));
        PanelControl(Gpu, 0, PP_BACKLIGHT);
    }
}

static VOID
BacklightOff(PINTEL_GPU Gpu)
{
    if (IntelRead(Gpu, PP_CONTROL) & PP_BACKLIGHT)
    {
        PanelControl(Gpu, PP_BACKLIGHT, 0);
        /* T9: no light before the end of valid video */
        IntelSleepMs(max((Gpu->Vbt.T9 + 9) / 10, 1));
    }
    BacklightWrite(Gpu, 0);
    Modify(Gpu, BLC_CPU_CTL2, BLC_ENABLE, 0);
    Modify(Gpu, BLC_PCH_CTL1, BLC_ENABLE, 0);
}

VOID
IntelSetBrightness(PINTEL_GPU Gpu, UCHAR Percent)
{
    Gpu->Brightness = min(Percent, 100);
    if (Gpu->ScreenOn && Gpu->Outputs[0].Type == OutputEdp && Gpu->Outputs[0].Active)
        BacklightWrite(Gpu, BacklightDuty(Gpu));
}

/* Ends self refresh, frame buffer compression and the pixel storage of pipe A */
static VOID
StopPowerSavers(PINTEL_GPU Gpu)
{
    if (IntelRead(Gpu, PSR_CTL_EDP) & PSR_ENABLE)
    {
        Modify(Gpu, PSR_CTL_EDP, PSR_ENABLE, 0);
        IntelWait(Gpu, PSR_STATUS_EDP, PSR_STATE_MASK, 0, 2000);
    }
    Modify(Gpu, FBC_CTL, FBC_ENABLE, 0);
    if (IntelRead(Gpu, IPS_CTL) & IPS_ENABLE)
    {
        /* On Broadwell the power controller owns the switch */
        IntelWait(Gpu, PCODE_MAILBOX, PCODE_READY, 0, 2);
        IntelWrite(Gpu, PCODE_DATA, 0);
        IntelWrite(Gpu, PCODE_DATA1, 0);
        IntelWrite(Gpu, PCODE_MAILBOX, PCODE_READY | PCODE_IPS_CONTROL);
        if (!IntelWait(Gpu, PCODE_MAILBOX, PCODE_READY, 0, 20) ||
            !IntelWait(Gpu, IPS_CTL, IPS_ENABLE, 0, 100))
            VP_PRINT("intermediate pixel storage does not stop\n");
    }
}

/* DETECTION *****************************************************************/

static ULONG
OutputAux(const INTEL_OUTPUT *Output)
{
    return Output->Vbt ? Output->Vbt->AuxPort : Output->Port;
}

/* Lanes and rate for a timing. Fewer, faster lanes, as the firmware does it. */
static BOOLEAN
ChooseLink(INTEL_OUTPUT *Output)
{
    static const ULONG Rates[] = {162000, 270000, 540000};
    ULONG MaxRate = Output->Dpcd[1] * 27000, MaxLanes = Output->Dpcd[2] & 0x1f;
    ULONGLONG Need = (ULONGLONG)Output->Timing.Clock * Output->Bpp / 8;
    ULONG Lanes, i;

    if (Output->Port == 0)
        MaxLanes = min(MaxLanes, 4);
    for (i = 0; i < RTL_NUMBER_OF(Rates); ++i)
        for (Lanes = 1; Lanes <= MaxLanes; Lanes <<= 1)
            if (Rates[i] <= MaxRate && (ULONGLONG)Rates[i] * Lanes >= Need)
            {
                Output->LinkRate = Rates[i];
                Output->Lanes = Lanes;
                return TRUE;
            }
    return FALSE;
}

static VOID
ReadTiming(PINTEL_GPU Gpu, ULONG Trans, INTEL_TIMING *Timing)
{
    ULONG Value;

    Value = IntelRead(Gpu, TRANS(Trans, T_HTOTAL));
    Timing->HDisplay = (USHORT)((Value & 0xffff) + 1);
    Timing->HTotal = (USHORT)((Value >> 16) + 1);
    Value = IntelRead(Gpu, TRANS(Trans, T_HSYNC));
    Timing->HSyncStart = (USHORT)((Value & 0xffff) + 1);
    Timing->HSyncEnd = (USHORT)((Value >> 16) + 1);
    Value = IntelRead(Gpu, TRANS(Trans, T_VTOTAL));
    Timing->VDisplay = (USHORT)((Value & 0xffff) + 1);
    Timing->VTotal = (USHORT)((Value >> 16) + 1);
    Value = IntelRead(Gpu, TRANS(Trans, T_VSYNC));
    Timing->VSyncStart = (USHORT)((Value & 0xffff) + 1);
    Timing->VSyncEnd = (USHORT)((Value >> 16) + 1);
    Value = IntelRead(Gpu, TRANS(Trans, T_DDI_FUNC_CTL));
    Timing->PositiveHSync = (Value & DDI_PHSYNC) != 0;
    Timing->PositiveVSync = (Value & DDI_PVSYNC) != 0;
}

/* The panel as the firmware left it: is a picture running on pipe A? */
static BOOLEAN
ReadFirmwarePanel(PINTEL_GPU Gpu, INTEL_OUTPUT *Panel)
{
    ULONG Func = IntelRead(Gpu, TRANS(TRANS_EDP, T_DDI_FUNC_CTL)), Input, Rate, M, N;

    if (!(IntelRead(Gpu, TRANS_CONF(TRANS_EDP)) & TRANS_CONF_ENABLE) || !(Func & DDI_FUNC_ENABLE) ||
        (Func & DDI_MODE_MASK) != DDI_MODE_DP_SST || !(IntelRead(Gpu, PP_STATUS) & PP_ON) ||
        !(IntelRead(Gpu, DDI_BUF_CTL(0)) & DDI_BUF_ENABLE))
        return FALSE;
    Input = Func & DDI_EDP_INPUT_MASK;
    if (Input != DDI_EDP_INPUT_A_ON && Input != DDI_EDP_INPUT_A_ONOFF)
    {
        VP_PRINT("the firmware runs the panel from another pipe\n");
        return FALSE;
    }
    switch (IntelRead(Gpu, PORT_CLK_SEL(0)) & PORT_CLK_NONE)
    {
        case PORT_CLK_LCPLL_2700: Rate = 540000; break;
        case PORT_CLK_LCPLL_1350: Rate = 270000; break;
        case PORT_CLK_LCPLL_810: Rate = 162000; break;
        default: return FALSE;
    }
    M = IntelRead(Gpu, TRANS(TRANS_EDP, T_LINK_M1)) & 0xffffff;
    N = IntelRead(Gpu, TRANS(TRANS_EDP, T_LINK_N1)) & 0xffffff;
    if (!M || !N)
        return FALSE;
    ReadTiming(Gpu, TRANS_EDP, &Panel->Timing);
    Panel->Timing.Clock = (ULONG)((ULONGLONG)Rate * M / N);
    Panel->Bpp = (Func & DDI_BPC_MASK) == DDI_BPC_6 ? 18 : 24;
    Panel->LinkRate = Rate;
    Panel->Lanes = ((Func >> 1) & 7) + 1;
    return TRUE;
}

static VOID
DetectPanel(PINTEL_GPU Gpu, INTEL_OUTPUT *Panel)
{
    INTEL_TIMING Timing;
    BOOLEAN Forced;
    ULONG i;

    Panel->Pipe = 0;
    Panel->Trans = TRANS_EDP;
    PanelInitSequencer(Gpu);

    /* The firmware's voltage and emphasis levels fit the board */
    if (IntelRead(Gpu, DDI_BUF_CTL(0)) & DDI_BUF_ENABLE)
    {
        for (i = 0; i < DDI_BUF_TRANS_ENTRIES * 2; ++i)
            Gpu->FirmwareTrans[i] = IntelRead(Gpu, DDI_BUF_TRANS(0, i));
        Gpu->HasFirmwareTrans = Gpu->FirmwareTrans[0] != 0;
    }

    StopPowerSavers(Gpu);
    Panel->Active = ReadFirmwarePanel(Gpu, Panel);
    if (Panel->Active)
    {
        Gpu->Firmware.Cntr = IntelRead(Gpu, PIPE(0, DSPCNTR));
        Gpu->Firmware.Stride = IntelRead(Gpu, PIPE(0, DSPSTRIDE));
        Gpu->Firmware.Surf = IntelRead(Gpu, PIPE(0, DSPSURF));
        Gpu->Firmware.Offset = IntelRead(Gpu, PIPE(0, DSPOFFSET));
        Gpu->Firmware.Src = IntelRead(Gpu, PIPESRC(0));
        Gpu->Firmware.PfCtl = IntelRead(Gpu, PF(0, PF_CTL));
        Gpu->Firmware.PfPos = IntelRead(Gpu, PF(0, PF_WIN_POS));
        Gpu->Firmware.PfSize = IntelRead(Gpu, PF(0, PF_WIN_SZ));
        Gpu->HasFirmwarePlane = (Gpu->Firmware.Cntr & DSP_ENABLE) != 0;
    }

    Forced = PanelVddOn(Gpu);
    for (i = 0; i < 3 && !IntelDpcdRead(Gpu, OutputAux(Panel), 0, Panel->Dpcd, 16); ++i)
        IntelSleepMs(10);
    if (i == 3)
        RtlZeroMemory(Panel->Dpcd, sizeof(Panel->Dpcd));
    else
        Panel->HasEdid = IntelAuxReadEdid(Gpu, OutputAux(Panel), Panel->Edid);
    if (Forced)
        PanelVddOff(Gpu);

    if (!Panel->Dpcd[0] && !Panel->Active)
    {
        VP_PRINT("no panel answers on DDI A\n");
        return;
    }
    Panel->Connected = TRUE;
    BacklightInit(Gpu);
    if (Panel->Active)
    {
        /* Timings come from the hardware: they are known to work */
        if (Panel->HasEdid && IntelEdidTiming(Panel->Edid, 540000, &Timing) &&
            (Timing.HDisplay != Panel->Timing.HDisplay || Timing.VDisplay != Panel->Timing.VDisplay))
            VP_PRINT("the firmware runs the panel at %ux%u, not at its %ux%u\n",
                     Panel->Timing.HDisplay, Panel->Timing.VDisplay, Timing.HDisplay, Timing.VDisplay);
        return;
    }
    if (Panel->HasEdid && IntelEdidTiming(Panel->Edid, 540000, &Timing))
        Panel->Timing = Timing;
    else if (Gpu->Vbt.HasPanelTiming)
        Panel->Timing = Gpu->Vbt.PanelTiming;
    else
    {
        VP_PRINT("the panel has neither an EDID nor timings in the VBT\n");
        Panel->Connected = FALSE;
        return;
    }
    Panel->Bpp = Gpu->Vbt.Valid && !Gpu->Vbt.PanelIs18Bpp ? 24 : 18;
    if (!ChooseLink(Panel))
    {
        VP_PRINT("the panel's link is too slow for its timing\n");
        Panel->Connected = FALSE;
    }
}

static BOOLEAN
HotplugPin(PINTEL_GPU Gpu, const INTEL_OUTPUT *Output)
{
    return (IntelRead(Gpu, SDEISR) & SDE_PORT_HOTPLUG(Output->Port)) != 0;
}

static VOID
DetectMonitor(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    const INTEL_VBT_PORT *Vbt = Output->Vbt;
    static const UCHAR Pins[4] = {0, 5, 4, 6};

    Output->Connected = Output->HasEdid = Output->IsHdmiSink = FALSE;
    Output->Present = HotplugPin(Gpu, Output);
    if (!Output->Present)
        return;

    Output->Bpp = 24;
    if (!Vbt || Vbt->Type == OutputDp)
    {
        Output->Type = OutputDp;
        if (IntelDpcdRead(Gpu, OutputAux(Output), 0, Output->Dpcd, 16) && Output->Dpcd[1])
        {
            Output->HasEdid = IntelAuxReadEdid(Gpu, OutputAux(Output), Output->Edid);
            if (!Output->HasEdid || !IntelEdidTiming(Output->Edid, Gpu->CdClk * 95 / 100, &Output->Timing))
            {
                VP_PRINT("DP monitor on DDI %lu without a usable EDID\n", Output->Port);
                return;
            }
            Output->Connected = ChooseLink(Output);
            return;
        }
        if (Vbt && !Vbt->IsHdmiToo)
            return;
    }
    Output->Type = OutputHdmi;
    Output->HasEdid = IntelGmbusReadEdid(Gpu, Vbt && Vbt->DdcPin ? Vbt->DdcPin : Pins[Output->Port],
                                         Output->Edid);
    if (!Output->HasEdid ||
        !IntelEdidTiming(Output->Edid, min(300000, Gpu->CdClk * 95 / 100), &Output->Timing))
    {
        VP_PRINT("HDMI monitor on DDI %lu without a usable EDID\n", Output->Port);
        return;
    }
    Output->IsHdmiSink = IntelEdidIsHdmi(Output->Edid);
    Output->Connected = TRUE;
}

static VOID
DetectExternal(PINTEL_GPU Gpu)
{
    ULONG i;

    for (i = 1; i < INTEL_MAX_OUTPUTS; ++i)
        if (Gpu->Outputs[i].Type != OutputNone && !Gpu->Outputs[i].Active)
            DetectMonitor(Gpu, &Gpu->Outputs[i]);
}

/* WATERMARKS ****************************************************************/

/*
 * Level 0 watermarks for one or two pipes. The low power levels are only
 * valid for a single pipe and stay off: they save power, nothing else.
 */
static VOID
SetWatermarks(PINTEL_GPU Gpu, const INTEL_OUTPUT *Output, ULONG Width)
{
    const INTEL_TIMING *Timing = &Output->Timing;
    ULONG Lines, Primary, Cursor;
    ULONGLONG Rate = Timing->Clock;

    /* Bytes fetched during the memory latency, in cache lines, and two more */
    if (Width > Timing->HDisplay)
        Rate = Rate * Width / Timing->HDisplay;
    Primary = (ULONG)((Rate * 4 * Gpu->Wm0Latency + 9999) / 10000);
    Primary = (Primary + 63) / 64 + 2;
    Lines = (ULONG)(Rate * Gpu->Wm0Latency / 10000 / Timing->HTotal) + 1;
    Cursor = (Lines * INTEL_CURSOR_SIDE * 4 + 63) / 64 + 2;
    Primary = min(Primary, 255);
    Cursor = min(Cursor, 63);
    IntelWrite(Gpu, WM0_PIPE(Output->Pipe), Primary << 16 | Cursor);
    /* Line time in 1/8 us */
    IntelWrite(Gpu, WM_LINETIME(Output->Pipe),
               min((Timing->HTotal * 8000UL + Timing->Clock / 2) / Timing->Clock, 0x1ff));
}

static VOID
DisableLowPowerWatermarks(PINTEL_GPU Gpu)
{
    ULONG i, Value;

    for (i = 1; i <= 3; ++i)
    {
        Value = IntelRead(Gpu, WM_LP(i));
        if (Value & WM_LP_ENABLE)
            IntelWrite(Gpu, WM_LP(i), Value & ~WM_LP_ENABLE);
    }
}

/* PLANES ********************************************************************/

static VOID
WaitVblank(PINTEL_GPU Gpu, ULONG Pipe)
{
    ULONG Frame = IntelRead(Gpu, PIPE(Pipe, PIPE_FRMCNT)), i;

    for (i = 0; i < 100; ++i)
    {
        IntelSleepMs(1);
        if (IntelRead(Gpu, PIPE(Pipe, PIPE_FRMCNT)) != Frame)
            return;
    }
}

/*
 * The size of the screen, its place on the monitor and the plane. All of it
 * takes effect at the next vertical blank after the surface address.
 */
static VOID
SetPlane(PINTEL_GPU Gpu, const INTEL_OUTPUT *Output)
{
    const INTEL_TIMING *Timing = &Output->Timing;
    ULONG Pipe = Output->Pipe, X, Y, W, H;

    IntelWrite(Gpu, PIPESRC(Pipe), (Gpu->Width - 1) << 16 | (Gpu->Height - 1));
    if (Gpu->Width != Timing->HDisplay || Gpu->Height != Timing->VDisplay)
    {
        /* As large as the shape allows, centred, at even places */
        W = Timing->HDisplay;
        H = Timing->HDisplay * Gpu->Height / Gpu->Width;
        if (H > Timing->VDisplay)
        {
            H = Timing->VDisplay;
            W = Timing->VDisplay * Gpu->Width / Gpu->Height;
        }
        W &= ~1;
        H &= ~1;
        X = ((Timing->HDisplay - W) / 2) & ~1;
        Y = ((Timing->VDisplay - H) / 2) & ~1;
        IntelWrite(Gpu, PF(Pipe, PF_CTL), PF_ENABLE | Pipe << 29 | PF_FILTER_MED_3X3);
        IntelWrite(Gpu, PF(Pipe, PF_WIN_POS), X << 16 | Y);
        IntelWrite(Gpu, PF(Pipe, PF_WIN_SZ), W << 16 | H);
    }
    else if (IntelRead(Gpu, PF(Pipe, PF_CTL)) & PF_ENABLE)
    {
        IntelWrite(Gpu, PF(Pipe, PF_CTL), 0);
        IntelWrite(Gpu, PF(Pipe, PF_WIN_POS), 0);
        IntelWrite(Gpu, PF(Pipe, PF_WIN_SZ), 0);
    }
    IntelWrite(Gpu, PIPE(Pipe, DSPSTRIDE), Gpu->Stride);
    IntelWrite(Gpu, PIPE(Pipe, DSPOFFSET), 0);
    IntelWrite(Gpu, PIPE(Pipe, DSPCNTR), DSP_ENABLE | DSP_FORMAT_XRGB);
    IntelWrite(Gpu, PIPE(Pipe, DSPSURF), 0);
    IntelRead(Gpu, PIPE(Pipe, DSPSURF));
}

VOID
IntelCursorUpdate(PINTEL_GPU Gpu)
{
    ULONG i, Pos;
    LONG X = Gpu->CursorX, Y = Gpu->CursorY;
    BOOLEAN Visible = Gpu->CursorOn && Gpu->ScreenOn && X > -INTEL_CURSOR_SIDE && Y > -INTEL_CURSOR_SIDE &&
                      X < (LONG)Gpu->Width && Y < (LONG)Gpu->Height;

    Pos = (X < 0 ? CUR_NEG_X | (ULONG)-X : (ULONG)X) | (Y < 0 ? CUR_NEG_Y | (ULONG)-Y << 16 : (ULONG)Y << 16);
    for (i = 0; i < INTEL_MAX_OUTPUTS; ++i)
    {
        const INTEL_OUTPUT *Output = &Gpu->Outputs[i];

        if (!Output->Active)
            continue;
        /* The base address arms the other two */
        IntelWrite(Gpu, PIPE(Output->Pipe, CURCNTR), Visible ? CUR_MODE_64_ARGB : 0);
        IntelWrite(Gpu, PIPE(Output->Pipe, CURPOS), Visible ? Pos : 0);
        IntelWrite(Gpu, PIPE(Output->Pipe, CURBASE), Visible ? Gpu->CursorOffset : 0);
    }
}

/* PIPES *********************************************************************/

static VOID
SendAviInfoFrame(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    /* Version 2, 13 bytes: RGB, active format 8, underscanned, no VIC */
    UCHAR Frame[20] = {0x82, 0x02, 13, 0, 0, 0x12, 0x08, 0x00};
    ULONG i, Sum = 0;

    for (i = 0; i < sizeof(Frame); ++i)
        Sum += Frame[i];
    /* The hardware adds the header's ECC in byte 3; the data starts at 4 */
    Frame[4] = (UCHAR)(0x100 - (Sum & 0xff));
    IntelWrite(Gpu, TRANS(Output->Trans, T_DIP_CTL), 0);
    for (i = 0; i < 32; i += 4)
        IntelWrite(Gpu, TRANS(Output->Trans, T_DIP_AVI_DATA) + i,
                   i < sizeof(Frame) ? Frame[i] | Frame[i + 1] << 8 | Frame[i + 2] << 16 |
                                       (ULONG)Frame[i + 3] << 24 : 0);
    IntelWrite(Gpu, TRANS(Output->Trans, T_DIP_CTL), DIP_ENABLE_AVI);
}

static VOID
SetTranscoder(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    const INTEL_TIMING *T = &Output->Timing;
    ULONG Trans = Output->Trans, M, N;

    if (Output->Type != OutputHdmi)
    {
        IntelLinkMN((ULONGLONG)T->Clock * Output->Bpp, (ULONGLONG)Output->LinkRate * Output->Lanes * 8, &M, &N);
        IntelWrite(Gpu, TRANS(Trans, T_DATA_M1), 63u << 25 | M);
        IntelWrite(Gpu, TRANS(Trans, T_DATA_N1), N);
        IntelLinkMN(T->Clock, Output->LinkRate, &M, &N);
        IntelWrite(Gpu, TRANS(Trans, T_LINK_M1), M);
        IntelWrite(Gpu, TRANS(Trans, T_LINK_N1), N);
    }
    IntelWrite(Gpu, TRANS(Trans, T_VSYNCSHIFT), 0);
    IntelWrite(Gpu, TRANS(Trans, T_HTOTAL), (T->HTotal - 1) << 16 | (T->HDisplay - 1));
    IntelWrite(Gpu, TRANS(Trans, T_HBLANK), (T->HTotal - 1) << 16 | (T->HDisplay - 1));
    IntelWrite(Gpu, TRANS(Trans, T_HSYNC), (T->HSyncEnd - 1) << 16 | (T->HSyncStart - 1));
    IntelWrite(Gpu, TRANS(Trans, T_VTOTAL), (T->VTotal - 1) << 16 | (T->VDisplay - 1));
    IntelWrite(Gpu, TRANS(Trans, T_VBLANK), (T->VTotal - 1) << 16 | (T->VDisplay - 1));
    IntelWrite(Gpu, TRANS(Trans, T_VSYNC), (T->VSyncEnd - 1) << 16 | (T->VSyncStart - 1));
    if (Trans != TRANS_EDP)
        IntelWrite(Gpu, TRANS(Trans, T_MULT), 0);
    IntelWrite(Gpu, TRANS_CONF(Trans), 0);
    IntelWrite(Gpu, PIPE(Output->Pipe, PIPE_MISC), Output->Bpp == 18 ? PIPE_MISC_BPC_6 | PIPE_MISC_DITHER : 0);
}

static ULONG
TranscoderFunction(const INTEL_OUTPUT *Output)
{
    ULONG Value = DDI_FUNC_ENABLE | (Output->Bpp == 18 ? DDI_BPC_6 : DDI_BPC_8);

    if (Output->Timing.PositiveHSync)
        Value |= DDI_PHSYNC;
    if (Output->Timing.PositiveVSync)
        Value |= DDI_PVSYNC;
    if (Output->Trans == TRANS_EDP)
        Value |= DDI_EDP_INPUT_A_ON;
    else
        Value |= DDI_FUNC_PORT(Output->Port);
    if (Output->Type == OutputHdmi)
        Value |= Output->IsHdmiSink ? DDI_MODE_HDMI : DDI_MODE_DVI;
    else
        Value |= DDI_MODE_DP_SST | DDI_WIDTH(Output->Lanes);
    return Value;
}

static VOID
DisableOutput(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    ULONG Port = Output->Port, Pipe = Output->Pipe, Trans = Output->Trans, Value;
    UCHAR Sleep = 2;

    if (Output->Type == OutputEdp)
        BacklightOff(Gpu);

    IntelWrite(Gpu, PIPE(Pipe, CURCNTR), 0);
    IntelWrite(Gpu, PIPE(Pipe, CURBASE), 0);
    IntelWrite(Gpu, PIPE(Pipe, SPRCTL), 0);
    IntelWrite(Gpu, PIPE(Pipe, SPRSURF), 0);
    IntelWrite(Gpu, PIPE(Pipe, DSPCNTR), 0);
    IntelWrite(Gpu, PIPE(Pipe, DSPSURF), 0);
    WaitVblank(Gpu, Pipe);

    Modify(Gpu, TRANS_CONF(Trans), TRANS_CONF_ENABLE, 0);
    if (!IntelWait(Gpu, TRANS_CONF(Trans), TRANS_CONF_STATE, 0, 100))
        VP_PRINT("transcoder %lu does not stop\n", Trans);
    Modify(Gpu, TRANS(Trans, T_DDI_FUNC_CTL), DDI_FUNC_ENABLE | DDI_FUNC_PORT(7u) | DDI_MODE_MASK, 0);
    IntelWrite(Gpu, PF(Pipe, PF_CTL), 0);
    IntelWrite(Gpu, PF(Pipe, PF_WIN_POS), 0);
    IntelWrite(Gpu, PF(Pipe, PF_WIN_SZ), 0);

    if (Output->Type != OutputHdmi)
        IntelDpcdWrite(Gpu, OutputAux(Output), DP_SET_POWER, &Sleep, 1);
    else
        IntelWrite(Gpu, TRANS(Trans, T_DIP_CTL), 0);
    if (Trans != TRANS_EDP)
        IntelWrite(Gpu, TRANS_CLK_SEL(Trans), 0);
    Modify(Gpu, DDI_BUF_CTL(Port), DDI_BUF_ENABLE, 0);
    if (Output->Type != OutputHdmi)
    {
        Value = IntelRead(Gpu, DP_TP_CTL(Port)) & ~(DP_TP_ENABLE | DP_TP_PAT_MASK);
        IntelWrite(Gpu, DP_TP_CTL(Port), Value | DP_TP_PAT1);
    }
    IntelWait(Gpu, DDI_BUF_CTL(Port), DDI_BUF_IS_IDLE, DDI_BUF_IS_IDLE, 2);
    if (Output->Type == OutputEdp)
        PanelOff(Gpu);
    IntelWrite(Gpu, PORT_CLK_SEL(Port), PORT_CLK_NONE);
    if (Output->Type == OutputHdmi)
        Modify(Gpu, WRPLL_CTL(0), WRPLL_ENABLE, 0);
    Output->Active = FALSE;
}

/* Turns on the port, trains the link. Fails without leaving anything on. */
static BOOLEAN
EnablePort(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    ULONG Port = Output->Port, Clock;
    INTEL_WRPLL Pll;
    UCHAR Wake = 1;
    ULONG Try;

    if (Output->Type == OutputHdmi)
    {
        if (!IntelCalcWrpll(Output->Timing.Clock, &Pll))
            return FALSE;
        IntelWrite(Gpu, WRPLL_CTL(0), WRPLL_ENABLE | WRPLL_REF_LCPLL | Pll.N << 16 | Pll.P << 8 | Pll.R);
        IntelRead(Gpu, WRPLL_CTL(0));
        IntelStallUs(20);
        IntelWrite(Gpu, PORT_CLK_SEL(Port), PORT_CLK_WRPLL(0));
        IntelLoadBufTrans(Gpu, Output);
        return TRUE;
    }

    if (Output->Type == OutputEdp && !PanelOn(Gpu))
        return FALSE;
    for (Try = 0; Try < 4; ++Try)
    {
        Clock = Output->LinkRate == 540000 ? PORT_CLK_LCPLL_2700 :
                Output->LinkRate == 270000 ? PORT_CLK_LCPLL_1350 : PORT_CLK_LCPLL_810;
        IntelWrite(Gpu, PORT_CLK_SEL(Port), Clock);
        IntelLoadBufTrans(Gpu, Output);
        if (!IntelDpcdWrite(Gpu, OutputAux(Output), DP_SET_POWER, &Wake, 1))
            IntelSleepMs(1);
        if (IntelDpTrain(Gpu, Output))
            return TRUE;
        VP_PRINT("DDI %lu: link training at %lu kHz with %lu lane(s) failed\n",
                 Port, Output->LinkRate, Output->Lanes);
        /* More lanes first, for the same picture at an easier rate */
        if (Output->Lanes < (Output->Dpcd[2] & 0x1fu) && Output->Lanes < 4)
            Output->Lanes <<= 1;
    }
    Modify(Gpu, DDI_BUF_CTL(Port), DDI_BUF_ENABLE, 0);
    Modify(Gpu, DP_TP_CTL(Port), DP_TP_ENABLE, 0);
    IntelWait(Gpu, DDI_BUF_CTL(Port), DDI_BUF_IS_IDLE, DDI_BUF_IS_IDLE, 2);
    if (Output->Type == OutputEdp)
        PanelOff(Gpu);
    IntelWrite(Gpu, PORT_CLK_SEL(Port), PORT_CLK_NONE);
    return FALSE;
}

static BOOLEAN
EnableOutput(PINTEL_GPU Gpu, INTEL_OUTPUT *Output)
{
    ULONG Trans = Output->Trans, Value;

    if (!EnablePort(Gpu, Output))
        return FALSE;
    if (Trans != TRANS_EDP)
        IntelWrite(Gpu, TRANS_CLK_SEL(Trans), TRANS_CLK_PORT(Output->Port));
    SetTranscoder(Gpu, Output);
    if (Output->Type == OutputHdmi && Output->IsHdmiSink)
        SendAviInfoFrame(Gpu, Output);
    SetWatermarks(Gpu, Output, Gpu->Width);
    IntelWrite(Gpu, PIPESRC(Output->Pipe), (Gpu->Width - 1) << 16 | (Gpu->Height - 1));
    IntelWrite(Gpu, TRANS(Trans, T_DDI_FUNC_CTL), TranscoderFunction(Output));
    IntelWrite(Gpu, TRANS_CONF(Trans), TRANS_CONF_ENABLE);
    IntelRead(Gpu, TRANS_CONF(Trans));

    if (Output->Type == OutputHdmi)
    {
        Value = IntelRead(Gpu, DDI_BUF_CTL(Output->Port)) & DDI_BUF_REVERSAL;
        IntelWrite(Gpu, DDI_BUF_CTL(Output->Port), Value | DDI_BUF_ENABLE);
    }
    else
        IntelDpTrainEnd(Gpu, Output);
    Output->Active = TRUE;
    SetPlane(Gpu, Output);
    if (Output->Type == OutputEdp)
    {
        WaitVblank(Gpu, Output->Pipe);
        BacklightOn(Gpu);
    }
    return TRUE;
}

/* The external monitor that shows the screen besides the primary one, or 0 */
static ULONG
ChooseExternal(PINTEL_GPU Gpu, ULONG Width, ULONG Height)
{
    ULONG i;

    for (i = 1; i < INTEL_MAX_OUTPUTS; ++i)
    {
        const INTEL_OUTPUT *Output = &Gpu->Outputs[i];

        if (!Output->Connected)
            continue;
        /* The fitter enlarges at will, but hardly shrinks */
        if (Output->Timing.HDisplay >= Width && Output->Timing.VDisplay >= Height)
            return i;
        VP_PRINT("the monitor on DDI %lu is too small for %lux%lu\n", Output->Port, Width, Height);
    }
    return 0;
}

BOOLEAN
IntelSetMode(PINTEL_GPU Gpu, ULONG Width, ULONG Height, ULONG Stride)
{
    INTEL_OUTPUT *Panel = &Gpu->Outputs[0];
    ULONG External = ChooseExternal(Gpu, Width, Height), i;
    BOOLEAN Shown = FALSE;

    Gpu->Width = Width;
    Gpu->Height = Height;
    Gpu->Stride = Stride;
    DisableLowPowerWatermarks(Gpu);

    for (i = 1; i < INTEL_MAX_OUTPUTS; ++i)
        if (Gpu->Outputs[i].Active && i != External)
            DisableOutput(Gpu, &Gpu->Outputs[i]);

    if (Panel->Type == OutputEdp && Panel->Connected)
    {
        if (Panel->Active)
        {
            /* The link and the timing stay; only what they show changes */
            SetWatermarks(Gpu, Panel, Width);
            SetPlane(Gpu, Panel);
            WaitVblank(Gpu, Panel->Pipe);
            BacklightOn(Gpu);
            Shown = TRUE;
        }
        else
            Shown = EnableOutput(Gpu, Panel);
    }

    if (External)
    {
        INTEL_OUTPUT *Output = &Gpu->Outputs[External];

        if (!Gpu->PowerWell && !SetPowerWell(Gpu, TRUE))
            External = 0;
        else if (Output->Active)
        {
            SetWatermarks(Gpu, Output, Width);
            SetPlane(Gpu, Output);
            Shown = TRUE;
        }
        else
        {
            Output->Pipe = 1;
            Output->Trans = 1;
            if (EnableOutput(Gpu, Output))
                Shown = TRUE;
            else
                External = 0;
        }
    }
    if (!External && Gpu->PowerWell)
        SetPowerWell(Gpu, FALSE);
    Gpu->ScreenOn = Shown;
    IntelCursorUpdate(Gpu);
    return Shown;
}

/* Follows monitors that came or went. Returns whether anything changed. */
BOOLEAN
IntelHotplug(PINTEL_GPU Gpu)
{
    BOOLEAN Changed = FALSE;
    ULONG i;

    for (i = 1; i < INTEL_MAX_OUTPUTS; ++i)
    {
        INTEL_OUTPUT *Output = &Gpu->Outputs[i];
        BOOLEAN Present;

        if (Output->Type == OutputNone)
            continue;
        Present = HotplugPin(Gpu, Output);
        if (Present == Output->Present)
            continue;
        VP_PRINT("DDI %lu: monitor %s\n", i, Present ? "connected" : "disconnected");
        Changed = TRUE;
        if (Output->Active)
            DisableOutput(Gpu, Output);
        DetectMonitor(Gpu, Output);
    }
    if (Changed && Gpu->Width)
        IntelSetMode(Gpu, Gpu->Width, Gpu->Height, Gpu->Stride);
    return Changed;
}

VOID
IntelScreenOff(PINTEL_GPU Gpu)
{
    ULONG i;

    for (i = INTEL_MAX_OUTPUTS; i-- > 0;)
        if (Gpu->Outputs[i].Active)
            DisableOutput(Gpu, &Gpu->Outputs[i]);
    if (Gpu->PowerWell)
        SetPowerWell(Gpu, FALSE);
    Gpu->ScreenOn = FALSE;
}

/* Shows the firmware's framebuffer again, for the boot video driver's blue screen */
VOID
IntelRestoreFirmware(PINTEL_GPU Gpu)
{
    const INTEL_PLANE_STATE *Old = &Gpu->Firmware;
    INTEL_OUTPUT *Panel = &Gpu->Outputs[0];

    if (!Gpu->HasFirmwarePlane)
        return;
    if (!Panel->Active)
    {
        Gpu->Width = Panel->Timing.HDisplay;
        Gpu->Height = Panel->Timing.VDisplay;
        Gpu->Stride = Old->Stride;
        if (!EnableOutput(Gpu, Panel))
            return;
    }
    IntelWrite(Gpu, PIPE(0, CURCNTR), 0);
    IntelWrite(Gpu, PIPE(0, CURBASE), 0);
    IntelWrite(Gpu, PIPESRC(0), Old->Src);
    IntelWrite(Gpu, PF(0, PF_CTL), Old->PfCtl);
    IntelWrite(Gpu, PF(0, PF_WIN_POS), Old->PfPos);
    IntelWrite(Gpu, PF(0, PF_WIN_SZ), Old->PfSize);
    IntelWrite(Gpu, PIPE(0, DSPSTRIDE), Old->Stride);
    IntelWrite(Gpu, PIPE(0, DSPOFFSET), Old->Offset);
    IntelWrite(Gpu, PIPE(0, DSPCNTR), Old->Cntr);
    IntelWrite(Gpu, PIPE(0, DSPSURF), Old->Surf);
}

BOOLEAN
IntelDisplayInit(PINTEL_GPU Gpu)
{
    static const ULONG CdClocks[4] = {450000, 540000, 337500, 675000};
    ULONG Lcpll = IntelRead(Gpu, LCPLL_CTL), Strap, i;
    BOOLEAN Any = FALSE;

    if ((Lcpll & (LCPLL_PLL_DISABLE | LCPLL_PLL_LOCK | LCPLL_CD_SOURCE_FCLK)) != LCPLL_PLL_LOCK)
    {
        VP_PRINT("the display clock is off (LCPLL 0x%lx): not set up by the firmware\n", Lcpll);
        return FALSE;
    }
    Gpu->CdClk = (IntelRead(Gpu, FUSE_STRAP) & FUSE_CDCLK_LIMIT) ? 450000 : CdClocks[LCPLL_CLK_FREQ(Lcpll)];
    Gpu->RawClk = (IntelRead(Gpu, PCH_RAWCLK_FREQ) & 0x3ff) * 1000;
    if (!Gpu->RawClk)
        Gpu->RawClk = 24000;            /* the only crystal of the LP PCHs */
    Gpu->Wm0Latency = IntelRead(Gpu, MCH_SSKPD_HI) >> 24;
    if (!Gpu->Wm0Latency)
        Gpu->Wm0Latency = 20;
    IntelWrite(Gpu, FPGA_DBG, FPGA_DBG_RM_NOCLAIM);

    if (!SetPowerWell(Gpu, TRUE))
        return FALSE;
    if (!(IntelRead(Gpu, VGA_CONTROL) & VGA_DISABLE))
        IntelWrite(Gpu, VGA_CONTROL, VGA_DISABLE);

    /* The VBT names the ports, the straps are all there is without one */
    Strap = IntelRead(Gpu, SFUSE_STRAP);
    for (i = 0; i < INTEL_MAX_OUTPUTS; ++i)
    {
        INTEL_OUTPUT *Output = &Gpu->Outputs[i];

        Output->Port = i;
        if (Gpu->Vbt.Valid)
        {
            Output->Type = Gpu->Vbt.Ports[i].Type;
            Output->Vbt = Output->Type != OutputNone ? &Gpu->Vbt.Ports[i] : NULL;
        }
        else if (i == 0)
            Output->Type = (IntelRead(Gpu, DDI_BUF_CTL(0)) & DDI_BUF_DETECTED) ? OutputEdp : OutputNone;
        else
            Output->Type = (Strap & SFUSE_DDI_DETECTED(i)) ? OutputDp : OutputNone;
    }

    /* What the firmware put on the other pipes is not ours to keep */
    for (i = 0; i < 3; ++i)
    {
        ULONG Func = IntelRead(Gpu, TRANS(i, T_DDI_FUNC_CTL)), Port = (Func >> 28) & 7;

        if (!(IntelRead(Gpu, TRANS_CONF(i)) & TRANS_CONF_ENABLE) || Port == 0 || Port >= INTEL_MAX_OUTPUTS)
            continue;
        VP_PRINT("stopping transcoder %lu, which the firmware left on DDI %lu\n", i, Port);
        Gpu->Outputs[Port].Pipe = Gpu->Outputs[Port].Trans = i;
        Gpu->Outputs[Port].Type = (Func & DDI_MODE_MASK) == DDI_MODE_DP_SST ? OutputDp : OutputHdmi;
        DisableOutput(Gpu, &Gpu->Outputs[Port]);
    }

    if (Gpu->Outputs[0].Type == OutputEdp)
        DetectPanel(Gpu, &Gpu->Outputs[0]);
    DetectExternal(Gpu);
    for (i = 0; i < INTEL_MAX_OUTPUTS; ++i)
        if (Gpu->Outputs[i].Connected)
        {
            const INTEL_OUTPUT *Output = &Gpu->Outputs[i];

            if (!Any)
                Gpu->Primary = i;
            Any = TRUE;
            VP_PRINT("DDI %lu: %s %ux%u, %lu kHz%s\n", i,
                     Output->Type == OutputEdp ? "panel" : Output->Type == OutputDp ? "DisplayPort" : "HDMI",
                     Output->Timing.HDisplay, Output->Timing.VDisplay, Output->Timing.Clock,
                     Output->Active ? ", lit by the firmware" : "");
        }
    if (IntelRead(Gpu, FPGA_DBG) & FPGA_DBG_RM_NOCLAIM)
        VP_PRINT("a register access during detection was not claimed\n");
    return Any;
}
