/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dxgkrnl miniport services and segment model, checked through
 *              softgpu's driver-private escapes
 * COPYRIGHT:   Copyright 2026 ReactOS WDDM Team
 *
 * softgpu (drivers/directx/softgpu) answers two D3DKMT_ESCAPE_DRIVERPRIVATE
 * escapes that let a user-mode test see dxgkrnl from the miniport's side:
 *
 *  - SOFTGPU_ESCAPE_TIMEDOP runs a DxgkServicesTimedOperation scenario in the
 *    miniport (as atikmdag uses the interface) and returns the statuses.
 *    Windows' dxgkrnl (TdrTimedOperation*): Start requires the preset Size,
 *    takes |Timeout| (0 allowed) and clamps it to 5 s; Delay(NULL) returns at
 *    once; Delay/Wait ignore the sign of their interval; past the deadline
 *    they return STATUS_TIMEOUT and set TimeoutTriggered.
 *  - SOFTGPU_ESCAPE_PRESENT_STATS counts the DxgkDdiPresent(Blt) calls the
 *    kernel present path makes.  Like Windows' CDD it must Blt only the
 *    rectangles GDI dirtied: an idle desktop gets no full-screen Blts and a
 *    small GDI draw a small Blt.
 *  - SOFTGPU_ESCAPE_SEGMENT returns the segment softgpu reported through
 *    DXGKQAITYPE_QUERYSEGMENT3, which must be what
 *    KMTQAITYPE_GETSEGMENTSIZE then reports as dedicated video memory.
 *  - SOFTGPU_ESCAPE_DISPLAY_STATE reports what the last DxgkDdiCommitVidPn
 *    got.  In softgpu's late monitor test mode (service value LateConnectMs)
 *    its output reports disconnected at start and connects later through
 *    DxgkCbIndicateChildStatus, from a DPC.  Like Windows, dxgkrnl must then
 *    set the mode on a topology with a path to it, or the display stays
 *    dark for the whole session.  Like Windows, dxgkrnl asks for the
 *    children (DxgkDdiQueryChildRelations) once, at start: the descriptors
 *    list every child the miniport can have.
 *  - SOFTGPU_ESCAPE_LID switches the lid of softgpu's lid test mode (service
 *    value LidTest: its output is an internal panel) and
 *    SOFTGPU_ESCAPE_LID_STATE reports what dxgkrnl did about it.
 *
 * D3DKMTRender plays a user-mode driver: softgpu's DxgkDdiRender turns
 * SOFTGPU_UCMD_FILL commands into DMA packets the CPU "GPU" runs, so what
 * lands in the allocation shows that dxgkrnl did Render, Patch (the
 * allocation's address), SubmitCommand and the fence wait, and
 * re-entered DxgkDdiRender when the DMA buffer filled up.
 *
 * Other adapters do not know the escapes; the tests skip there.
 */

#include "precomp.h"
#include <winuser.h>
#include "../../../../drivers/directx/softgpu/softgpu_escape.h"

#define MS(x) ((long long)(x) * 10000)

/* DXGK_SEGMENTFLAGS from the kernel-mode d3dkmddi.h. */
#define SEGMENT_APERTURE       (1u << 0)
#define SEGMENT_CACHE_COHERENT (1u << 4)

/* dispmprt.h DXGK_EVENT_TYPE and wdm.h \Callback\PowerState argument */
#define DxgkPowerStateEvent     2
#define PO_CB_LID_SWITCH_STATE  4

static D3DKMT_HANDLE g_hAdapter, g_hDevice;

static NTSTATUS
SoftGpuEscape(void *Data, UINT Size)
{
    PFN_D3DKMTEscape pfnEscape = (PFN_D3DKMTEscape)LoadD3DKMTProc("D3DKMTEscape");
    D3DKMT_ESCAPE Escape;

    if (!pfnEscape)
        return STATUS_PROCEDURE_NOT_FOUND;

    memset(&Escape, 0, sizeof(Escape));
    Escape.hAdapter = g_hAdapter;
    Escape.hDevice = g_hDevice;
    Escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    Escape.pPrivateDriverData = Data;
    Escape.PrivateDriverDataSize = Size;
    return pfnEscape(&Escape);
}

static BOOL
RunTimedOp(ULONG Scenario, SOFTGPU_ESCAPE_TIMEDOP_DATA *Data)
{
    NTSTATUS Status;

    memset(Data, 0, sizeof(*Data));
    Data->Code = SOFTGPU_ESCAPE_TIMEDOP;
    Data->Scenario = Scenario;
    Status = SoftGpuEscape(Data, sizeof(*Data));
    ok(NT_SUCCESS(Status), "scenario %lu: escape 0x%08lx\n", Scenario, Status);
    if (!NT_SUCCESS(Status))
        return FALSE;
    ok(Data->QueryStatus == STATUS_SUCCESS,
       "scenario %lu: DxgkCbQueryServices(TimedOperation) 0x%08lx\n",
       Scenario, Data->QueryStatus);
    trace("scenario %lu: start 0x%08lx op 0x%08lx x%lu elapsed %lld00ns (fine %lld00ns) "
          "triggered %u\n",
          Scenario, Data->StartStatus, Data->OpStatus, Data->OpCount,
          Data->Elapsed100ns, Data->FineElapsed100ns, Data->TimeoutTriggered);
    return Data->QueryStatus == STATUS_SUCCESS;
}

static void
Test_TimedOperation(void)
{
    SOFTGPU_ESCAPE_TIMEDOP_DATA d;

    /* A zero timeout is accepted and is already expired. */
    if (RunTimedOp(SOFTGPU_TIMEDOP_ZERO_TIMEOUT, &d))
    {
        ok(d.StartStatus == STATUS_SUCCESS, "Start(0) returned 0x%08lx\n", d.StartStatus);
        ok(d.OpStatus == STATUS_TIMEOUT, "Delay after Start(0) returned 0x%08lx\n", d.OpStatus);
        ok(d.TimeoutTriggered, "TimeoutTriggered not set after Start(0)\n");
    }

    /* Delay(NULL) is a poll: it returns at once. */
    if (RunTimedOp(SOFTGPU_TIMEDOP_POLL, &d))
    {
        ok(d.StartStatus == STATUS_SUCCESS, "Start(2 s) returned 0x%08lx\n", d.StartStatus);
        ok(d.OpStatus == STATUS_SUCCESS, "Delay(NULL) returned 0x%08lx\n", d.OpStatus);
        ok(d.FineElapsed100ns < MS(5), "Delay(NULL) took %lld00ns, expected no wait\n",
           d.FineElapsed100ns);
        ok(!d.TimeoutTriggered, "TimeoutTriggered set before the deadline\n");
    }

    /* The sign of a timeout or interval is ignored. */
    if (RunTimedOp(SOFTGPU_TIMEDOP_NEGATIVE_TIMEOUT, &d))
    {
        ok(d.StartStatus == STATUS_SUCCESS, "Start(-2 s) returned 0x%08lx\n", d.StartStatus);
        ok(d.OpStatus == STATUS_SUCCESS, "Delay after Start(-2 s) returned 0x%08lx\n",
           d.OpStatus);
    }
    if (RunTimedOp(SOFTGPU_TIMEDOP_POSITIVE_INTERVAL, &d))
    {
        ok(d.StartStatus == STATUS_SUCCESS, "Start(2 s) returned 0x%08lx\n", d.StartStatus);
        ok(d.OpStatus == STATUS_SUCCESS, "Delay(+20 ms) returned 0x%08lx\n", d.OpStatus);
        ok(d.FineElapsed100ns >= MS(15), "Delay(+20 ms) took only %lld00ns\n",
           d.FineElapsed100ns);
    }

    /* The driver must preset Op->Size. */
    if (RunTimedOp(SOFTGPU_TIMEDOP_BAD_SIZE, &d))
    {
        ok(d.StartStatus == STATUS_INVALID_PARAMETER,
           "Start with Size 0 returned 0x%08lx\n", d.StartStatus);
    }

    /* Polling past the deadline ends in STATUS_TIMEOUT. */
    if (RunTimedOp(SOFTGPU_TIMEDOP_DEADLINE, &d))
    {
        ok(d.StartStatus == STATUS_SUCCESS, "Start(100 ms) returned 0x%08lx\n", d.StartStatus);
        ok(d.OpStatus == STATUS_TIMEOUT, "poll loop ended with 0x%08lx\n", d.OpStatus);
        ok(d.Elapsed100ns >= MS(95) && d.Elapsed100ns < MS(1000),
           "poll loop ended after %lld00ns, expected ~100 ms\n", d.Elapsed100ns);
        ok(d.TimeoutTriggered, "TimeoutTriggered not set at the deadline\n");
    }

    /* Longer than DXGK_TIMED_OPERATION_TIMEOUT_MAX_SECONDS is clamped to 5 s. */
    if (RunTimedOp(SOFTGPU_TIMEDOP_CLAMP, &d))
    {
        ok(d.StartStatus == STATUS_SUCCESS, "Start(10 s) returned 0x%08lx\n", d.StartStatus);
        ok(d.OpStatus == STATUS_TIMEOUT, "Wait(NULL) returned 0x%08lx\n", d.OpStatus);
        ok(d.Elapsed100ns >= MS(4900) && d.Elapsed100ns < MS(6000),
           "Start(10 s) expired after %lld00ns, expected the 5 s maximum\n", d.Elapsed100ns);
    }
}

static void
Test_SegmentSize(void)
{
    PFN_D3DKMTQueryAdapterInfo pfnQAI =
        (PFN_D3DKMTQueryAdapterInfo)LoadD3DKMTProc("D3DKMTQueryAdapterInfo");
    SOFTGPU_ESCAPE_SEGMENT_DATA Seg;
    D3DKMT_SEGMENTSIZEINFO SizeInfo;
    D3DKMT_QUERYADAPTERINFO Query;
    NTSTATUS Status;

    if (!pfnQAI)
    {
        skip("D3DKMTQueryAdapterInfo not exported\n");
        return;
    }

    memset(&Seg, 0, sizeof(Seg));
    Seg.Code = SOFTGPU_ESCAPE_SEGMENT;
    Status = SoftGpuEscape(&Seg, sizeof(Seg));
    ok(NT_SUCCESS(Status), "segment escape 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;
    trace("softgpu segment: flags 0x%lx base 0x%llx cpu 0x%llx size 0x%llx vram %lu\n",
          Seg.Flags, Seg.BaseAddress, Seg.CpuTranslatedAddress, Seg.Size, Seg.HasVram);

    memset(&SizeInfo, 0, sizeof(SizeInfo));
    memset(&Query, 0, sizeof(Query));
    Query.hAdapter = g_hAdapter;
    Query.Type = KMTQAITYPE_GETSEGMENTSIZE;
    Query.pPrivateDriverData = &SizeInfo;
    Query.PrivateDriverDataSize = sizeof(SizeInfo);
    Status = pfnQAI(&Query);
    ok(NT_SUCCESS(Status), "GETSEGMENTSIZE 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;
    trace("GETSEGMENTSIZE: video 0x%llx system 0x%llx shared 0x%llx\n",
          SizeInfo.DedicatedVideoMemorySize, SizeInfo.DedicatedSystemMemorySize,
          SizeInfo.SharedSystemMemorySize);

    /* What dxgkrnl parsed from the miniport's segment descriptor. */
    if (Seg.HasVram)
    {
        ok(!(Seg.Flags & SEGMENT_APERTURE),
           "VRAM reported as an aperture, flags %#lx\n", Seg.Flags);
        ok(SizeInfo.DedicatedVideoMemorySize == Seg.Size,
           "dedicated video memory 0x%llx, softgpu reported a 0x%llx-byte memory segment\n",
           SizeInfo.DedicatedVideoMemorySize, Seg.Size);
    }
    else
    {
        ok((Seg.Flags & (SEGMENT_APERTURE | SEGMENT_CACHE_COHERENT)) ==
           (SEGMENT_APERTURE | SEGMENT_CACHE_COHERENT),
           "Expected a cache-coherent system memory aperture, flags %#lx\n", Seg.Flags);
        ok(SizeInfo.DedicatedVideoMemorySize == 0,
           "dedicated video memory 0x%llx for an aperture-only adapter\n",
           SizeInfo.DedicatedVideoMemorySize);
        ok(SizeInfo.SharedSystemMemorySize == Seg.Size,
           "shared memory 0x%llx, softgpu reported a 0x%llx-byte aperture\n",
           SizeInfo.SharedSystemMemorySize, Seg.Size);
    }
}

static BOOL
GetPresentStats(SOFTGPU_ESCAPE_PRESENT_STATS_DATA *Stats)
{
    memset(Stats, 0, sizeof(*Stats));
    Stats->Code = SOFTGPU_ESCAPE_PRESENT_STATS;
    return NT_SUCCESS(SoftGpuEscape(Stats, sizeof(*Stats)));
}

static void
Test_DirtyRectPresent(BOOL HasVram)
{
    SOFTGPU_ESCAPE_PRESENT_STATS_DATA s0, s1, s2;
    HBRUSH Brush;
    RECT Rect = { 40, 40, 72, 56 };
    HDC hdc;

    if (!GetPresentStats(&s0))
    {
        ok(0, "present statistics escape failed\n");
        return;
    }
    if (!HasVram)
    {
        /* There is no hardware scanout. Successful packets would suppress
         * the firmware copy even though the null adapter cannot draw. */
        ok(s0.BltCount == 0, "Null adapter accepted %lu Blts\n", s0.BltCount);
        return;
    }
    if (s0.BltCount == 0)
    {
        skip("the kernel GPU present path is not active\n");
        return;
    }

    /* An idle desktop is not re-presented as a whole. */
    Sleep(2000);
    ok(GetPresentStats(&s1), "present statistics escape failed\n");
    trace("idle 2 s: %lu -> %lu Blts, %lu -> %lu full-screen\n",
          s0.BltCount, s1.BltCount, s0.FullBltCount, s1.FullBltCount);
    ok(s1.FullBltCount == s0.FullBltCount,
       "%lu full-screen Blts while idle\n", s1.FullBltCount - s0.FullBltCount);

    /* A small GDI draw is presented as a small Blt. */
    hdc = GetDC(NULL);
    Brush = CreateSolidBrush(RGB(255, 0, 255));
    FillRect(hdc, &Rect, Brush);
    DeleteObject(Brush);
    ReleaseDC(NULL, hdc);
    Sleep(500);

    ok(GetPresentStats(&s2), "present statistics escape failed\n");
    trace("after FillRect: %lu Blts (+%lu), last (%ld,%ld)-(%ld,%ld) of %lux%lu\n",
          s2.BltCount, s2.BltCount - s1.BltCount, s2.LastLeft, s2.LastTop,
          s2.LastRight, s2.LastBottom, s2.DstWidth, s2.DstHeight);
    ok(s2.BltCount > s1.BltCount, "the draw was not presented\n");
    ok(s2.FullBltCount == s1.FullBltCount,
       "the 32x16 draw was presented with a full-screen Blt\n");
    ok((unsigned long long)(s2.LastRight - s2.LastLeft) * (s2.LastBottom - s2.LastTop) * 4 <=
           (unsigned long long)s2.DstWidth * s2.DstHeight,
       "last Blt (%ld,%ld)-(%ld,%ld) covers more than a quarter of %lux%lu\n",
       s2.LastLeft, s2.LastTop, s2.LastRight, s2.LastBottom, s2.DstWidth, s2.DstHeight);
}

static void
Test_DisplayState(BOOL HasVram)
{
    SOFTGPU_ESCAPE_DISPLAY_STATE_DATA State;
    DEVMODEW DevMode;
    NTSTATUS Status;
    int i;

    memset(&State, 0, sizeof(State));
    State.Code = SOFTGPU_ESCAPE_DISPLAY_STATE;
    Status = SoftGpuEscape(&State, sizeof(State));
    ok(NT_SUCCESS(Status), "display state escape 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;
    if (State.LateConnectMs == 0)
    {
        /* With only a firmware framebuffer the scanout cannot change mode.
         * Exercise this with a GOP size outside the default list, e.g.
         * 1360x768. A smaller source leaves boot text around the desktop. */
        if (!HasVram && State.PostWidth && State.PostHeight)
        {
            trace("firmware %lux%lu, committed source %lux%lu\n",
                  State.PostWidth, State.PostHeight,
                  State.CommitSourceWidth, State.CommitSourceHeight);
            ok(State.CommitSourceWidth == State.PostWidth &&
               State.CommitSourceHeight == State.PostHeight,
               "committed source %lux%lu, firmware %lux%lu\n",
               State.CommitSourceWidth, State.CommitSourceHeight, State.PostWidth, State.PostHeight);
            ok(GetSystemMetrics(SM_CXSCREEN) == (int)State.PostWidth &&
               GetSystemMetrics(SM_CYSCREEN) == (int)State.PostHeight,
               "desktop %dx%d, firmware %lux%lu\n", GetSystemMetrics(SM_CXSCREEN),
               GetSystemMetrics(SM_CYSCREEN), State.PostWidth, State.PostHeight);
        }
        skip("softgpu's late monitor test mode is off (LateConnectMs)\n");
        return;
    }

    /* The topology update after the report runs in a work item. */
    for (i = 0; i < 50 && (State.IndicateCount == 0 || State.CommitPathCount == 0); i++)
    {
        Sleep(100);
        ok(NT_SUCCESS(SoftGpuEscape(&State, sizeof(State))), "display state escape failed\n");
    }
    trace("late monitor (%lu ms): connected %lu, %lu report(s) 0x%08lx, %lu mode set(s), "
          "last %lu path(s) %lux%lu, %lu child relations quer(ies)\n",
          State.LateConnectMs, State.MonitorConnected, State.IndicateCount,
          State.IndicateStatus, State.CommitCount, State.CommitPathCount,
          State.CommitSourceWidth, State.CommitSourceHeight, State.ChildRelationsCount);

    ok(State.MonitorConnected, "the monitor never got connected\n");
    ok(State.IndicateCount >= 1, "the connection was never reported\n");
    ok(State.IndicateStatus == STATUS_SUCCESS,
       "DxgkCbIndicateChildStatus returned 0x%08lx\n", State.IndicateStatus);
    ok(State.CommitCount >= 1, "no mode was set\n");
    ok(State.CommitPathCount >= 1,
       "the last mode set drove no output: the display stays dark\n");
    ok(State.CommitSourceWidth != 0 && State.CommitSourceHeight != 0,
       "the last mode set pinned no source mode (%lux%lu)\n",
       State.CommitSourceWidth, State.CommitSourceHeight);
    ok(State.ChildRelationsCount == 1,
       "DxgkDdiQueryChildRelations called %lu times, expected once at start\n",
       State.ChildRelationsCount);

    /* The output scans out the desktop GDI draws. */
    memset(&DevMode, 0, sizeof(DevMode));
    DevMode.dmSize = sizeof(DevMode);
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &DevMode))
    {
        ok(DevMode.dmPelsWidth == State.CommitSourceWidth &&
           DevMode.dmPelsHeight == State.CommitSourceHeight,
           "desktop %lux%lu, committed source %lux%lu\n",
           DevMode.dmPelsWidth, DevMode.dmPelsHeight,
           State.CommitSourceWidth, State.CommitSourceHeight);
    }
    else
    {
        ok(0, "EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS) failed %lu\n", GetLastError());
    }
}

static BOOL
GetLidState(SOFTGPU_ESCAPE_LID_STATE_DATA *State)
{
    memset(State, 0, sizeof(*State));
    State->Code = SOFTGPU_ESCAPE_LID_STATE;
    return NT_SUCCESS(SoftGpuEscape(State, sizeof(*State)));
}

static BOOL
SwitchLid(BOOL Open)
{
    SOFTGPU_ESCAPE_LID_DATA Lid;
    NTSTATUS Status;

    memset(&Lid, 0, sizeof(Lid));
    Lid.Code = SOFTGPU_ESCAPE_LID;
    Lid.Open = Open;
    Status = SoftGpuEscape(&Lid, sizeof(Lid));
    ok(NT_SUCCESS(Status), "lid %s: escape 0x%08lx\n", Open ? "open" : "closed", Status);
    return NT_SUCCESS(Status);
}

static void
TraceLidState(const char *When, const SOFTGPU_ESCAPE_LID_STATE_DATA *State)
{
    trace("%s: %lu notification(s), last type %lu event %lu arg %lu, sync 0x%08lx; "
          "seq close %ld open %ld hide %ld show %ld D3 %ld D0 %ld; panel D%lu blanked %lu\n",
          When, State->LidEventCount, State->LidEventType, State->LidEvent,
          State->LidArgument, State->LidSyncStatus, State->LidCloseSeq, State->LidOpenSeq,
          State->HideSeq, State->ShowSeq, State->PanelD3Seq, State->PanelD0Seq,
          State->PanelPowerState - 1, State->PanelBlanked);
}

/*
 * The lid of a laptop closes and opens again.  dxgkrnl tells the miniport
 * (DxgkDdiNotifyAcpiEvent(DxgkPowerStateEvent, PO_CB_LID_SWITCH_STATE)) at
 * PASSIVE_LEVEL; softgpu then blanks its panel from DISPATCH_LEVEL through
 * DxgkCbSynchronizeExecution, which the WDK allows there.  As Windows turns
 * the display off while the lid is closed, the internal panel's source
 * stops scanning out and the panel goes to D3; when the lid opens, the
 * panel goes back to D0 and then its source scans out again.  Before that,
 * the ASUS X550DP's panel stayed blanked after the lid reopened.
 */
static void
Test_Lid(void)
{
    SOFTGPU_ESCAPE_LID_STATE_DATA State;
    ULONG Count;
    int i;

    if (!GetLidState(&State))
    {
        ok(0, "lid state escape failed\n");
        return;
    }
    if (!State.LidTest)
    {
        skip("softgpu's lid test mode is off (LidTest)\n");
        return;
    }

    /* The lid closes.  dxgkrnl tells the miniport from a work item. */
    Count = State.LidEventCount;
    if (!SwitchLid(FALSE))
        return;
    for (i = 0; i < 50; i++)
    {
        Sleep(100);
        if (GetLidState(&State) && State.LidEventCount != Count &&
            State.PanelD3Seq > State.LidCloseSeq)
            break;
    }
    TraceLidState("lid closed", &State);
    ok(State.LidEventCount == Count + 1, "%lu lid notifications, expected 1\n",
       State.LidEventCount - Count);
    ok(State.LidEventType == DxgkPowerStateEvent && State.LidEvent == PO_CB_LID_SWITCH_STATE &&
       State.LidArgument == 0,
       "lid closed notified as type %lu event %lu argument %lu\n",
       State.LidEventType, State.LidEvent, State.LidArgument);
    ok(State.LidSyncStatus == STATUS_SUCCESS,
       "DxgkCbSynchronizeExecution at DISPATCH_LEVEL returned 0x%08lx\n", State.LidSyncStatus);
    ok(State.HideSeq > State.LidCloseSeq, "the panel's source was not hidden\n");
    ok(State.PanelD3Seq > State.HideSeq, "the panel was not powered down after its source "
       "was hidden (hide %ld, D3 %ld)\n", State.HideSeq, State.PanelD3Seq);
    ok(State.PanelPowerState == PowerDeviceD3, "the panel is D%lu with the lid closed\n",
       State.PanelPowerState - 1);

    /* The lid opens. */
    Count = State.LidEventCount;
    if (!SwitchLid(TRUE))
        return;
    for (i = 0; i < 50; i++)
    {
        Sleep(100);
        if (GetLidState(&State) && State.LidEventCount != Count &&
            State.ShowSeq > State.PanelD0Seq && State.PanelD0Seq > State.LidOpenSeq)
            break;
    }
    TraceLidState("lid open", &State);
    ok(State.LidEventCount == Count + 1, "%lu lid notifications, expected 1\n",
       State.LidEventCount - Count);
    ok(State.LidEventType == DxgkPowerStateEvent && State.LidEvent == PO_CB_LID_SWITCH_STATE &&
       State.LidArgument == 1,
       "lid open notified as type %lu event %lu argument %lu\n",
       State.LidEventType, State.LidEvent, State.LidArgument);
    ok(State.PanelD0Seq > State.LidOpenSeq, "the panel was not powered up after the lid opened\n");
    ok(State.ShowSeq > State.PanelD0Seq, "the panel's source was not shown after the panel "
       "was powered up (D0 %ld, show %ld)\n", State.PanelD0Seq, State.ShowSeq);
    ok(State.PanelPowerState == PowerDeviceD0, "the panel is D%lu with the lid open\n",
       State.PanelPowerState - 1);
    ok(!State.PanelBlanked, "the panel stays blanked after the lid opened\n");
}

/*
 * KMTQAITYPE_UMDRIVERPRIVATE is answered by the miniport: the caller's
 * buffer goes to DxgkDdiQueryAdapterInfo(DXGKQAITYPE_UMDRIVERPRIVATE) as
 * input and comes back as its output.  User-mode drivers (AMD's OpenGL ICD)
 * stop when the query fails.
 */
static void
Test_UmDriverPrivate(void)
{
    PFND3DKMT_QUERYADAPTERINFO pfn =
        (PFND3DKMT_QUERYADAPTERINFO)LoadD3DKMTProc("D3DKMTQueryAdapterInfo");
    D3DKMT_QUERYADAPTERINFO Query;
    union
    {
        SOFTGPU_UMDPRIVATE_DATA Data;
        UCHAR Bytes[600];
    } Buffer;
    NTSTATUS Status;

    if (!pfn)
    {
        skip("no D3DKMTQueryAdapterInfo\n");
        return;
    }

    memset(&Buffer, 0xCC, sizeof(Buffer));
    Buffer.Data.Magic = SOFTGPU_UMDPRIVATE_MAGIC;
    Buffer.Data.Cookie = 0x1234;
    memset(&Query, 0, sizeof(Query));
    Query.hAdapter = g_hAdapter;
    Query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    Query.pPrivateDriverData = &Buffer;
    Query.PrivateDriverDataSize = sizeof(Buffer);
    Status = pfn(&Query);
    ok(Status == STATUS_SUCCESS, "UMDRIVERPRIVATE returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(Buffer.Data.Magic == SOFTGPU_UMDPRIVATE_MAGIC && Buffer.Data.Cookie == 0x1235,
           "the miniport did not get the caller's input (magic 0x%08lx cookie 0x%lx)\n",
           Buffer.Data.Magic, Buffer.Data.Cookie);
        ok(Buffer.Data.InputDataSize == sizeof(Buffer),
           "the miniport got %lu input bytes, expected %u\n",
           Buffer.Data.InputDataSize, (unsigned)sizeof(Buffer));
        ok(Buffer.Data.OutputDataSize == sizeof(Buffer),
           "the miniport got %lu output bytes, expected %u\n",
           Buffer.Data.OutputDataSize, (unsigned)sizeof(Buffer));
        ok(Buffer.Bytes[sizeof(Buffer) - 1] == 0,
           "the miniport's output did not come back whole\n");
    }

    /* No buffer: refused before the miniport is asked. */
    Query.pPrivateDriverData = NULL;
    Query.PrivateDriverDataSize = 0;
    Status = pfn(&Query);
    ok(!NT_SUCCESS(Status), "UMDRIVERPRIVATE without a buffer returned 0x%08lx\n", Status);
}

static NTSTATUS
EchoEscape(D3DKMT_HANDLE hDevice, D3DKMT_HANDLE hContext, UINT Flags,
           SOFTGPU_ESCAPE_ECHO_DATA *Echo)
{
    PFN_D3DKMTEscape pfnEscape = (PFN_D3DKMTEscape)LoadD3DKMTProc("D3DKMTEscape");
    D3DKMT_ESCAPE Escape;

    if (!pfnEscape)
        return STATUS_PROCEDURE_NOT_FOUND;

    memset(Echo, 0xCC, sizeof(*Echo));
    Echo->Code = SOFTGPU_ESCAPE_ECHO;
    memset(&Escape, 0, sizeof(Escape));
    Escape.hAdapter = g_hAdapter;
    Escape.hDevice = hDevice;
    Escape.hContext = hContext;
    Escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    Escape.Flags.Value = Flags;
    Escape.pPrivateDriverData = Echo;
    Escape.PrivateDriverDataSize = sizeof(*Echo);
    return pfnEscape(&Escape);
}

/*
 * A driver-private D3DKMTEscape reaches DxgkDdiEscape with the WDK
 * DXGKARG_ESCAPE: the flags, the miniport's device and context handles when
 * the caller named a device and a context, and none for an adapter escape
 * (hDevice 0), which user-mode drivers (AMD's ADL) send.
 */
static void
Test_Escape(void)
{
    PFN_D3DKMTCreateContext pfnCreateContext =
        (PFN_D3DKMTCreateContext)LoadD3DKMTProc("D3DKMTCreateContext");
    PFN_D3DKMTDestroyContext pfnDestroyContext =
        (PFN_D3DKMTDestroyContext)LoadD3DKMTProc("D3DKMTDestroyContext");
    SOFTGPU_ESCAPE_ECHO_DATA Echo;
    D3DKMT_CREATECONTEXT Create;
    D3DKMT_DESTROYCONTEXT Destroy;
    NTSTATUS Status;

    /* An adapter escape */
    Status = EchoEscape(0, 0, 1 /* HardwareAccess */, &Echo);
    ok(Status == STATUS_SUCCESS, "adapter escape returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(Echo.Flags == 1, "the miniport got flags 0x%lx, expected 0x1\n", Echo.Flags);
        ok(!Echo.HasDevice, "the miniport got a device for an adapter escape\n");
        ok(!Echo.HasContext, "the miniport got a context for an adapter escape\n");
        ok(Echo.DataSize == sizeof(Echo), "the miniport got %lu bytes, expected %u\n",
           Echo.DataSize, (unsigned)sizeof(Echo));
    }

    /* A device escape */
    Status = EchoEscape(g_hDevice, 0, 0, &Echo);
    ok(Status == STATUS_SUCCESS, "device escape returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(Echo.Flags == 0, "the miniport got flags 0x%lx, expected 0\n", Echo.Flags);
        ok(Echo.HasDevice, "the miniport got no device for a device escape\n");
        ok(!Echo.HasContext, "the miniport got a context without one\n");
    }

    /* A context escape */
    if (!pfnCreateContext || !pfnDestroyContext)
        return;
    memset(&Create, 0, sizeof(Create));
    Create.hDevice = g_hDevice;
    Create.EngineAffinity = 1;
    Status = pfnCreateContext(&Create);
    ok(Status == STATUS_SUCCESS && Create.hContext, "CreateContext returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status) || !Create.hContext)
        return;
    Status = EchoEscape(g_hDevice, Create.hContext, 0, &Echo);
    ok(Status == STATUS_SUCCESS, "context escape returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(Echo.HasDevice, "the miniport got no device for a context escape\n");
        ok(Echo.HasContext, "the miniport got no context for a context escape\n");
    }
    memset(&Destroy, 0, sizeof(Destroy));
    Destroy.hContext = Create.hContext;
    pfnDestroyContext(&Destroy);
}

/* Words Test_Render checks after its first fills, and fills of its multipass render. */
#define RENDER_WORDS        64
#define RENDER_MULTIPASS    600     /* > the 256 patch locations of a DMA buffer */

static void
AddFill(SOFTGPU_UCMD_FILL_DATA *Cmd, unsigned long Offset, unsigned long Size,
        unsigned long Value)
{
    memset(Cmd, 0, sizeof(*Cmd));
    Cmd->Opcode = SOFTGPU_UCMD_FILL;
    Cmd->AllocationIndex = 0;
    Cmd->Offset = Offset;
    Cmd->Size = Size;
    Cmd->Value = Value;
}

/* Locks hAllocation and zeroes its first Count words (Clear) or copies them to Words. */
static BOOL
AccessAllocation(D3DKMT_HANDLE hAllocation, ULONG *Words, UINT Count, BOOL Clear)
{
    PFN_D3DKMTLock pfnLock = (PFN_D3DKMTLock)LoadD3DKMTProc("D3DKMTLock");
    PFN_D3DKMTUnlock pfnUnlock = (PFN_D3DKMTUnlock)LoadD3DKMTProc("D3DKMTUnlock");
    D3DKMT_LOCK Lock;
    D3DKMT_UNLOCK Unlock;
    NTSTATUS Status;

    if (!pfnLock || !pfnUnlock)
        return FALSE;
    memset(&Lock, 0, sizeof(Lock));
    Lock.hDevice = g_hDevice;
    Lock.hAllocation = hAllocation;
    Status = pfnLock(&Lock);
    ok(Status == STATUS_SUCCESS && Lock.pData != NULL,
       "Lock returned 0x%08lx, %p\n", Status, Lock.pData);
    if (!NT_SUCCESS(Status) || !Lock.pData)
        return FALSE;
    if (Clear)
        memset(Lock.pData, 0, Count * sizeof(ULONG));
    else
        memcpy(Words, Lock.pData, Count * sizeof(ULONG));
    memset(&Unlock, 0, sizeof(Unlock));
    Unlock.hDevice = g_hDevice;
    Unlock.NumAllocations = 1;
    Unlock.phAllocations = &hAllocation;
    pfnUnlock(&Unlock);
    return TRUE;
}

static NTSTATUS
SubmitFills(D3DKMT_CREATECONTEXT *Ctx, D3DKMT_HANDLE hAllocation, UINT Count)
{
    PFN_D3DKMTRender pfnRender = (PFN_D3DKMTRender)LoadD3DKMTProc("D3DKMTRender");
    D3DKMT_RENDER Render;
    NTSTATUS Status;

    Ctx->pAllocationList[0].hAllocation = hAllocation;
    Ctx->pAllocationList[0].Value = 0;
    Ctx->pAllocationList[0].WriteOperation = 1;

    memset(&Render, 0, sizeof(Render));
    Render.hContext = Ctx->hContext;
    Render.CommandLength = Count * sizeof(SOFTGPU_UCMD_FILL_DATA);
    Render.AllocationCount = 1;
    Status = pfnRender(&Render);
    if (NT_SUCCESS(Status))
    {
        /* The next submission goes to what Render handed back. */
        ok(Render.pNewCommandBuffer != NULL && Render.pNewAllocationList != NULL,
           "Render returned command buffer %p, allocation list %p\n",
           Render.pNewCommandBuffer, Render.pNewAllocationList);
        if (Render.pNewCommandBuffer && Render.pNewAllocationList)
        {
            Ctx->pCommandBuffer = Render.pNewCommandBuffer;
            Ctx->CommandBufferSize = Render.NewCommandBufferSize;
            Ctx->pAllocationList = Render.pNewAllocationList;
            Ctx->AllocationListSize = Render.NewAllocationListSize;
        }
    }
    return Status;
}

static void
Test_Render(BOOL HasVram)
{
    PFN_D3DKMTCreateContext pfnCreateContext =
        (PFN_D3DKMTCreateContext)LoadD3DKMTProc("D3DKMTCreateContext");
    PFN_D3DKMTDestroyContext pfnDestroyContext =
        (PFN_D3DKMTDestroyContext)LoadD3DKMTProc("D3DKMTDestroyContext");
    PFN_D3DKMTCreateAllocation pfnCreateAllocation =
        (PFN_D3DKMTCreateAllocation)LoadD3DKMTProc("D3DKMTCreateAllocation");
    PFN_D3DKMTDestroyAllocation pfnDestroyAllocation =
        (PFN_D3DKMTDestroyAllocation)LoadD3DKMTProc("D3DKMTDestroyAllocation");
    D3DKMT_CREATECONTEXT Ctx;
    D3DKMT_DESTROYCONTEXT DestroyCtx;
    D3DKMT_CREATEALLOCATION CreateAlloc;
    D3DKMT_DESTROYALLOCATION DestroyAlloc;
    D3DDDI_ALLOCATIONINFO AllocInfo;
    UCHAR AllocPrivate[32];    /* opaque to softgpu: a one-page allocation */
    SOFTGPU_UCMD_FILL_DATA *Cmd;
    ULONG Words[RENDER_MULTIPASS];
    D3DKMT_HANDLE hAllocation;
    NTSTATUS Status;
    UINT i;

    if (!HasVram)
    {
        skip("softgpu has no VRAM: its DMA buffers do not run\n");
        return;
    }
    if (!pfnCreateContext || !pfnDestroyContext || !pfnCreateAllocation ||
        !pfnDestroyAllocation || !LoadD3DKMTProc("D3DKMTRender"))
    {
        skip("D3DKMT render entry points are missing\n");
        return;
    }

    memset(&Ctx, 0, sizeof(Ctx));
    Ctx.hDevice = g_hDevice;
    Ctx.EngineAffinity = 1;
    Status = pfnCreateContext(&Ctx);
    ok(Status == STATUS_SUCCESS && Ctx.hContext, "CreateContext returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status) || !Ctx.hContext)
        return;
    ok(Ctx.CommandBufferSize >= RENDER_MULTIPASS * sizeof(*Cmd) &&
       Ctx.AllocationListSize >= 1,
       "context buffers: %u command bytes, %u allocations\n",
       Ctx.CommandBufferSize, Ctx.AllocationListSize);
    if (Ctx.CommandBufferSize < RENDER_MULTIPASS * sizeof(*Cmd) || Ctx.AllocationListSize < 1)
        goto DestroyContext;

    memset(AllocPrivate, 0, sizeof(AllocPrivate));
    memset(&AllocInfo, 0, sizeof(AllocInfo));
    AllocInfo.pPrivateDriverData = AllocPrivate;
    AllocInfo.PrivateDriverDataSize = sizeof(AllocPrivate);
    memset(&CreateAlloc, 0, sizeof(CreateAlloc));
    CreateAlloc.hDevice = g_hDevice;
    CreateAlloc.NumAllocations = 1;
    CreateAlloc.pAllocationInfo = &AllocInfo;
    Status = pfnCreateAllocation(&CreateAlloc);
    ok(Status == STATUS_SUCCESS && AllocInfo.hAllocation,
       "CreateAllocation returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status) || !AllocInfo.hAllocation)
        goto DestroyContext;
    hAllocation = AllocInfo.hAllocation;

    if (!AccessAllocation(hAllocation, Words, RENDER_MULTIPASS, TRUE))
        goto DestroyAllocation;

    /* Two fills: words 4..11 and word 16 */
    Cmd = (SOFTGPU_UCMD_FILL_DATA *)Ctx.pCommandBuffer;
    AddFill(&Cmd[0], 4 * sizeof(ULONG), 8 * sizeof(ULONG), 0xC0FFEE01);
    AddFill(&Cmd[1], 16 * sizeof(ULONG), sizeof(ULONG), 0xDEADBEEF);
    Status = SubmitFills(&Ctx, hAllocation, 2);
    ok(Status == STATUS_SUCCESS, "Render of 2 fills returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status) && AccessAllocation(hAllocation, Words, RENDER_WORDS, FALSE))
    {
        for (i = 0; i < RENDER_WORDS; i++)
        {
            ULONG Expect = (i >= 4 && i < 12) ? 0xC0FFEE01 : (i == 16) ? 0xDEADBEEF : 0;

            ok(Words[i] == Expect, "word %u is 0x%08lx, expected 0x%08lx\n",
               i, Words[i], Expect);
        }
    }

    /* More fills than one DMA buffer has patch locations for: multipass */
    Cmd = (SOFTGPU_UCMD_FILL_DATA *)Ctx.pCommandBuffer;
    for (i = 0; i < RENDER_MULTIPASS; i++)
        AddFill(&Cmd[i], i * sizeof(ULONG), sizeof(ULONG), 0x5A000000 | i);
    Status = SubmitFills(&Ctx, hAllocation, RENDER_MULTIPASS);
    ok(Status == STATUS_SUCCESS, "Render of %u fills returned 0x%08lx\n",
       RENDER_MULTIPASS, Status);
    if (NT_SUCCESS(Status) && AccessAllocation(hAllocation, Words, RENDER_MULTIPASS, FALSE))
    {
        for (i = 0; i < RENDER_MULTIPASS; i++)
        {
            if (Words[i] != (0x5A000000 | i))
            {
                ok(0, "word %u is 0x%08lx after the multipass render\n", i, Words[i]);
                break;
            }
        }
    }

    /* The miniport refuses a command it does not know; nothing runs */
    Cmd = (SOFTGPU_UCMD_FILL_DATA *)Ctx.pCommandBuffer;
    AddFill(&Cmd[0], 0, sizeof(ULONG), 0x11111111);
    Cmd[0].Opcode = 0;
    Status = SubmitFills(&Ctx, hAllocation, 1);
    ok(Status == STATUS_ILLEGAL_INSTRUCTION, "Render of a bad command returned 0x%08lx\n", Status);

    /* Counts past what the context handed out */
    Status = SubmitFills(&Ctx, hAllocation, Ctx.CommandBufferSize / sizeof(*Cmd) + 1);
    ok(Status == STATUS_INVALID_PARAMETER, "Render past the command buffer returned 0x%08lx\n",
       Status);

DestroyAllocation:
    memset(&DestroyAlloc, 0, sizeof(DestroyAlloc));
    DestroyAlloc.hDevice = g_hDevice;
    DestroyAlloc.AllocationCount = 1;
    DestroyAlloc.phAllocationList = &hAllocation;
    Status = pfnDestroyAllocation(&DestroyAlloc);
    ok(Status == STATUS_SUCCESS, "DestroyAllocation returned 0x%08lx\n", Status);
DestroyContext:
    memset(&DestroyCtx, 0, sizeof(DestroyCtx));
    DestroyCtx.hContext = Ctx.hContext;
    pfnDestroyContext(&DestroyCtx);
}

/* The kernel adapter behind the primary display (D3DKMTOpenAdapterFromHdc
 * reaches dxgkrnl; the GDI display name may be opened in user mode only). */
static D3DKMT_HANDLE
OpenPrimaryAdapter(void)
{
    PFN_D3DKMTOpenAdapterFromHdc pfn =
        (PFN_D3DKMTOpenAdapterFromHdc)LoadD3DKMTProc("D3DKMTOpenAdapterFromHdc");
    D3DKMT_OPENADAPTERFROMHDC Data;
    NTSTATUS Status;

    if (!pfn)
        return 0;
    memset(&Data, 0, sizeof(Data));
    Data.hDc = GetDC(NULL);
    Status = pfn(&Data);
    ReleaseDC(NULL, Data.hDc);
    return NT_SUCCESS(Status) ? Data.hAdapter : 0;
}

START_TEST(softgpu)
{
    SOFTGPU_ESCAPE_SEGMENT_DATA Probe;

    g_hAdapter = OpenPrimaryAdapter();
    if (!g_hAdapter)
    {
        skip("no WDDM adapter behind the primary display\n");
        return;
    }
    g_hDevice = CreateTestDevice(g_hAdapter);

    memset(&Probe, 0, sizeof(Probe));
    Probe.Code = SOFTGPU_ESCAPE_SEGMENT;
    if (!g_hDevice || !NT_SUCCESS(SoftGpuEscape(&Probe, sizeof(Probe))))
    {
        skip("the primary display is not driven by softgpu (device %x)\n", g_hDevice);
    }
    else
    {
        Test_UmDriverPrivate();
        Test_Escape();
        Test_DisplayState(Probe.HasVram);
        Test_Lid();
        Test_SegmentSize();
        Test_DirtyRectPresent(Probe.HasVram);
        Test_TimedOperation();
        Test_Render(Probe.HasVram);
    }

    DestroyTestDevice(g_hDevice);
    CloseAdapter(g_hAdapter);
}
