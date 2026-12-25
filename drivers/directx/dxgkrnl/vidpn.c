/*
 * PROJECT:     ReactOS WDDM DirectX Graphics Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VidPN (Video Present Network) topology management
 * COPYRIGHT:   Copyright 2024-2026 ReactOS WDDM Team
 *
 * This file implements the VidPN manager subsystem for dxgkrnl.  It provides
 * the interface tables that miniport drivers (particularly DOD drivers like
 * KMDOD and viogpudo) use during mode enumeration and commitment:
 *
 *   DxgkCbQueryVidPnInterface    -> DXGK_VIDPN_INTERFACE
 *     pfnGetTopology             -> DXGK_VIDPNTOPOLOGY_INTERFACE
 *     pfnAcquireSourceModeSet    -> DXGK_VIDPNSOURCEMODESET_INTERFACE
 *     pfnAcquireTargetModeSet    -> DXGK_VIDPNTARGETMODESET_INTERFACE
 *
 *   DxgkCbQueryMonitorInterface  -> Monitor interface with
 *     pfnAcquireMonitorSourceModeSet -> DXGK_MONITORSOURCEMODESET_INTERFACE
 *
 * Multi-monitor support:
 *   - Up to DXGKP_MAX_SOURCES sources and DXGKP_MAX_TARGETS targets
 *   - Multiple paths in topology (clone, extend, single)
 *   - Per-source and per-target mode sets with pinning
 *   - VidPN cloning for miniport negotiation
 *   - Hot-plug detection and VidPN rebuild
 *   - VidPN source ownership tracking
 *
 * Memory ordering notes (x86-64):
 *   All VidPN operations run at PASSIVE_LEVEL under serialisation provided
 *   by the calling DDI path (IsSupportedVidPn, EnumVidPnCofuncModality,
 *   CommitVidPn are all PASSIVE_LEVEL and serialised by dxgkrnl's dispatch).
 *   No additional memory barriers are needed beyond the implicit TSO ordering
 *   provided by x86-64.
 */

#include "dxgkrnl_private.h"
#include "vidmm.h"
#include "vidpn.h"

/* ========================================================================
 * Forward declarations for all interface functions
 * ====================================================================== */

/* Topology interface */
static NTSTATUS APIENTRY VidPnTopology_GetNumPaths(D3DKMDT_HVIDPNTOPOLOGY, SIZE_T*);
static NTSTATUS APIENTRY VidPnTopology_GetNumPathsFromSource(D3DKMDT_HVIDPNTOPOLOGY, D3DDDI_VIDEO_PRESENT_SOURCE_ID, SIZE_T*);
static NTSTATUS APIENTRY VidPnTopology_EnumPathTargetsFromSource(D3DKMDT_HVIDPNTOPOLOGY, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DKMDT_VIDPN_PRESENT_PATH_INDEX, D3DDDI_VIDEO_PRESENT_TARGET_ID*);
static NTSTATUS APIENTRY VidPnTopology_GetPathSourceFromTarget(D3DKMDT_HVIDPNTOPOLOGY, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DDDI_VIDEO_PRESENT_SOURCE_ID*);
static NTSTATUS APIENTRY VidPnTopology_AcquirePathInfo(D3DKMDT_HVIDPNTOPOLOGY, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DDDI_VIDEO_PRESENT_TARGET_ID, CONST D3DKMDT_VIDPN_PRESENT_PATH**);
static NTSTATUS APIENTRY VidPnTopology_AcquireFirstPathInfo(D3DKMDT_HVIDPNTOPOLOGY, CONST D3DKMDT_VIDPN_PRESENT_PATH**);
static NTSTATUS APIENTRY VidPnTopology_AcquireNextPathInfo(D3DKMDT_HVIDPNTOPOLOGY, CONST D3DKMDT_VIDPN_PRESENT_PATH*, CONST D3DKMDT_VIDPN_PRESENT_PATH**);
static NTSTATUS APIENTRY VidPnTopology_UpdatePathSupportInfo(D3DKMDT_HVIDPNTOPOLOGY, CONST D3DKMDT_VIDPN_PRESENT_PATH*);
static NTSTATUS APIENTRY VidPnTopology_ReleasePathInfo(D3DKMDT_HVIDPNTOPOLOGY, CONST D3DKMDT_VIDPN_PRESENT_PATH*);
static NTSTATUS APIENTRY VidPnTopology_CreateNewPathInfo(D3DKMDT_HVIDPNTOPOLOGY, D3DKMDT_VIDPN_PRESENT_PATH**);
static NTSTATUS APIENTRY VidPnTopology_AddPath(D3DKMDT_HVIDPNTOPOLOGY, D3DKMDT_VIDPN_PRESENT_PATH*);
static NTSTATUS APIENTRY VidPnTopology_RemovePath(D3DKMDT_HVIDPNTOPOLOGY, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DDDI_VIDEO_PRESENT_TARGET_ID);

/* Source mode set interface */
static NTSTATUS APIENTRY VidPnSourceModeSet_GetNumModes(D3DKMDT_HVIDPNSOURCEMODESET, CONST SIZE_T*);
static NTSTATUS APIENTRY VidPnSourceModeSet_AcquireFirstModeInfo(D3DKMDT_HVIDPNSOURCEMODESET, CONST D3DKMDT_VIDPN_SOURCE_MODE**);
static NTSTATUS APIENTRY VidPnSourceModeSet_AcquireNextModeInfo(D3DKMDT_HVIDPNSOURCEMODESET, CONST D3DKMDT_VIDPN_SOURCE_MODE*, CONST D3DKMDT_VIDPN_SOURCE_MODE**);
static NTSTATUS APIENTRY VidPnSourceModeSet_AcquirePinnedModeInfo(D3DKMDT_HVIDPNSOURCEMODESET, CONST D3DKMDT_VIDPN_SOURCE_MODE**);
static NTSTATUS APIENTRY VidPnSourceModeSet_ReleaseModeInfo(D3DKMDT_HVIDPNSOURCEMODESET, CONST D3DKMDT_VIDPN_SOURCE_MODE*);
static NTSTATUS APIENTRY VidPnSourceModeSet_CreateNewModeInfo(D3DKMDT_HVIDPNSOURCEMODESET, D3DKMDT_VIDPN_SOURCE_MODE**);
static NTSTATUS APIENTRY VidPnSourceModeSet_AddMode(D3DKMDT_HVIDPNSOURCEMODESET, D3DKMDT_VIDPN_SOURCE_MODE*);
static NTSTATUS APIENTRY VidPnSourceModeSet_PinMode(D3DKMDT_HVIDPNSOURCEMODESET, D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID);

/* Target mode set interface */
static NTSTATUS APIENTRY VidPnTargetModeSet_GetNumModes(D3DKMDT_HVIDPNTARGETMODESET, CONST SIZE_T*);
static NTSTATUS APIENTRY VidPnTargetModeSet_AcquireFirstModeInfo(D3DKMDT_HVIDPNTARGETMODESET, CONST D3DKMDT_VIDPN_TARGET_MODE**);
static NTSTATUS APIENTRY VidPnTargetModeSet_AcquireNextModeInfo(D3DKMDT_HVIDPNTARGETMODESET, CONST D3DKMDT_VIDPN_TARGET_MODE*, CONST D3DKMDT_VIDPN_TARGET_MODE**);
static NTSTATUS APIENTRY VidPnTargetModeSet_AcquirePinnedModeInfo(D3DKMDT_HVIDPNTARGETMODESET, CONST D3DKMDT_VIDPN_TARGET_MODE**);
static NTSTATUS APIENTRY VidPnTargetModeSet_ReleaseModeInfo(D3DKMDT_HVIDPNTARGETMODESET, CONST D3DKMDT_VIDPN_TARGET_MODE*);
static NTSTATUS APIENTRY VidPnTargetModeSet_CreateNewModeInfo(D3DKMDT_HVIDPNTARGETMODESET, D3DKMDT_VIDPN_TARGET_MODE**);
static NTSTATUS APIENTRY VidPnTargetModeSet_AddMode(D3DKMDT_HVIDPNTARGETMODESET, D3DKMDT_VIDPN_TARGET_MODE*);
static NTSTATUS APIENTRY VidPnTargetModeSet_PinMode(D3DKMDT_HVIDPNTARGETMODESET, D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID);

/* Monitor source mode set interface */
static NTSTATUS APIENTRY MonitorSourceModeSet_GetNumModes(D3DKMDT_HMONITORSOURCEMODESET, CONST SIZE_T*);
static NTSTATUS APIENTRY MonitorSourceModeSet_AcquirePreferredModeInfo(D3DKMDT_HMONITORSOURCEMODESET, CONST D3DKMDT_MONITOR_SOURCE_MODE**);
static NTSTATUS APIENTRY MonitorSourceModeSet_AcquireFirstModeInfo(D3DKMDT_HMONITORSOURCEMODESET, CONST D3DKMDT_MONITOR_SOURCE_MODE**);
static NTSTATUS APIENTRY MonitorSourceModeSet_AcquireNextModeInfo(D3DKMDT_HMONITORSOURCEMODESET, CONST D3DKMDT_MONITOR_SOURCE_MODE*, CONST D3DKMDT_MONITOR_SOURCE_MODE**);
static NTSTATUS APIENTRY MonitorSourceModeSet_CreateNewModeInfo(D3DKMDT_HMONITORSOURCEMODESET, D3DKMDT_MONITOR_SOURCE_MODE**);
static NTSTATUS APIENTRY MonitorSourceModeSet_AddMode(D3DKMDT_HMONITORSOURCEMODESET, D3DKMDT_MONITOR_SOURCE_MODE*);
static NTSTATUS APIENTRY MonitorSourceModeSet_ReleaseModeInfo(D3DKMDT_HMONITORSOURCEMODESET, CONST D3DKMDT_MONITOR_SOURCE_MODE*);

/* Top-level VidPN interface */
static NTSTATUS APIENTRY VidPn_GetTopology(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNTOPOLOGY*, CONST DXGK_VIDPNTOPOLOGY_INTERFACE**);
static NTSTATUS APIENTRY VidPn_AcquireSourceModeSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DKMDT_HVIDPNSOURCEMODESET*, CONST DXGK_VIDPNSOURCEMODESET_INTERFACE**);
static NTSTATUS APIENTRY VidPn_ReleaseSourceModeSet(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNSOURCEMODESET);
static NTSTATUS APIENTRY VidPn_CreateNewSourceModeSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DKMDT_HVIDPNSOURCEMODESET*, CONST DXGK_VIDPNSOURCEMODESET_INTERFACE**);
static NTSTATUS APIENTRY VidPn_AssignSourceModeSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID, D3DKMDT_HVIDPNSOURCEMODESET);
static NTSTATUS APIENTRY VidPn_AssignMultisamplingMethodSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_SOURCE_ID, CONST D3DDDI_MULTISAMPLINGMETHOD*);
static NTSTATUS APIENTRY VidPn_AcquireTargetModeSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DKMDT_HVIDPNTARGETMODESET*, CONST DXGK_VIDPNTARGETMODESET_INTERFACE**);
static NTSTATUS APIENTRY VidPn_ReleaseTargetModeSet(D3DKMDT_HVIDPN, D3DKMDT_HVIDPNTARGETMODESET);
static NTSTATUS APIENTRY VidPn_CreateNewTargetModeSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DKMDT_HVIDPNTARGETMODESET*, CONST DXGK_VIDPNTARGETMODESET_INTERFACE**);
static NTSTATUS APIENTRY VidPn_AssignTargetModeSet(D3DKMDT_HVIDPN, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DKMDT_HVIDPNTARGETMODESET);

/* Monitor interface */
static NTSTATUS APIENTRY Monitor_AcquireMonitorSourceModeSet(HANDLE, D3DDDI_VIDEO_PRESENT_TARGET_ID, D3DKMDT_HMONITORSOURCEMODESET*, CONST DXGK_MONITORSOURCEMODESET_INTERFACE**);
static NTSTATUS APIENTRY Monitor_ReleaseMonitorSourceModeSet(HANDLE, D3DKMDT_HMONITORSOURCEMODESET);

/* ========================================================================
 * Static interface tables
 * ====================================================================== */

static CONST DXGK_VIDPNTOPOLOGY_INTERFACE g_VidPnTopologyInterface =
{
    VidPnTopology_GetNumPaths,
    VidPnTopology_GetNumPathsFromSource,
    VidPnTopology_EnumPathTargetsFromSource,
    VidPnTopology_GetPathSourceFromTarget,
    VidPnTopology_AcquirePathInfo,
    VidPnTopology_AcquireFirstPathInfo,
    VidPnTopology_AcquireNextPathInfo,
    VidPnTopology_UpdatePathSupportInfo,
    VidPnTopology_ReleasePathInfo,
    VidPnTopology_CreateNewPathInfo,
    VidPnTopology_AddPath,
    VidPnTopology_RemovePath,
};

static CONST DXGK_VIDPNSOURCEMODESET_INTERFACE g_VidPnSourceModeSetInterface =
{
    VidPnSourceModeSet_GetNumModes,
    VidPnSourceModeSet_AcquireFirstModeInfo,
    VidPnSourceModeSet_AcquireNextModeInfo,
    VidPnSourceModeSet_AcquirePinnedModeInfo,
    VidPnSourceModeSet_ReleaseModeInfo,
    VidPnSourceModeSet_CreateNewModeInfo,
    VidPnSourceModeSet_AddMode,
    VidPnSourceModeSet_PinMode,
};

static CONST DXGK_VIDPNTARGETMODESET_INTERFACE g_VidPnTargetModeSetInterface =
{
    VidPnTargetModeSet_GetNumModes,
    VidPnTargetModeSet_AcquireFirstModeInfo,
    VidPnTargetModeSet_AcquireNextModeInfo,
    VidPnTargetModeSet_AcquirePinnedModeInfo,
    VidPnTargetModeSet_ReleaseModeInfo,
    VidPnTargetModeSet_CreateNewModeInfo,
    VidPnTargetModeSet_AddMode,
    VidPnTargetModeSet_PinMode,
};

static CONST DXGK_MONITORSOURCEMODESET_INTERFACE g_MonitorSourceModeSetInterface =
{
    MonitorSourceModeSet_GetNumModes,
    MonitorSourceModeSet_AcquirePreferredModeInfo,
    MonitorSourceModeSet_AcquireFirstModeInfo,
    MonitorSourceModeSet_AcquireNextModeInfo,
    MonitorSourceModeSet_CreateNewModeInfo,
    MonitorSourceModeSet_AddMode,
    MonitorSourceModeSet_ReleaseModeInfo,
};

static CONST DXGK_VIDPN_INTERFACE g_VidPnInterface =
{
    DXGK_VIDPN_INTERFACE_VERSION_V1,
    VidPn_GetTopology,
    VidPn_AcquireSourceModeSet,
    VidPn_ReleaseSourceModeSet,
    VidPn_CreateNewSourceModeSet,
    VidPn_AssignSourceModeSet,
    VidPn_AssignMultisamplingMethodSet,
    VidPn_AcquireTargetModeSet,
    VidPn_ReleaseTargetModeSet,
    VidPn_CreateNewTargetModeSet,
    VidPn_AssignTargetModeSet,
};

typedef struct _DXGKP_MONITOR_INTERFACE
{
    DXGK_MONITOR_INTERFACE_VERSION                  Version;

    NTSTATUS (APIENTRY *pfnAcquireMonitorSourceModeSet)(
        _In_  HANDLE                                        hAdapter,
        _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID                VideoPresentTargetId,
        _Out_ D3DKMDT_HMONITORSOURCEMODESET*                phMonitorSourceModeSet,
        _Out_ CONST DXGK_MONITORSOURCEMODESET_INTERFACE**   ppMonitorSourceModeSetInterface);

    NTSTATUS (APIENTRY *pfnReleaseMonitorSourceModeSet)(
        _In_ HANDLE                                         hAdapter,
        _In_ D3DKMDT_HMONITORSOURCEMODESET                  hMonitorSourceModeSet);

    PVOID                                                  pfnGetMonitorFrequencyRangeSet;
    PVOID                                                  pfnGetMonitorDescriptorSet;
} DXGKP_MONITOR_INTERFACE;

static CONST DXGKP_MONITOR_INTERFACE g_MonitorInterface =
{
    DXGK_MONITOR_INTERFACE_VERSION_V1,
    Monitor_AcquireMonitorSourceModeSet,
    Monitor_ReleaseMonitorSourceModeSet,
    NULL,
    NULL,
};

/* ========================================================================
 * VidPN source ownership tracking (global, per-adapter)
 * ====================================================================== */
static DXGKP_VIDPN_SOURCE_OWNER g_SourceOwners[DXGKP_MAX_SOURCES];
static FAST_MUTEX g_SourceOwnerMutex;
static BOOLEAN g_SourceOwnerMutexInitialized = FALSE;

static VOID
DxgkpEnsureSourceOwnerMutex(VOID)
{
    if (!g_SourceOwnerMutexInitialized)
    {
        ExInitializeFastMutex(&g_SourceOwnerMutex);
        RtlZeroMemory(g_SourceOwners, sizeof(g_SourceOwners));
        g_SourceOwnerMutexInitialized = TRUE;
    }
}

/* ========================================================================
 * DxgkpDeviceOwnsVidPnSource
 *
 * Returns TRUE if hDevice currently owns VidPnSourceId (exclusive or shared,
 * via D3DKMTSetVidPnSourceOwner).  The present path uses this to decide whether
 * a present may scan out to the primary: only the source owner drives scanout.
 * This mirrors Windows, where the desktop compositor owns the primary and an
 * ordinary app present is composited into the app's window rather than
 * overwriting the live desktop.  Without it, any process presenting an
 * arbitrary surface to source 0 would paint directly over the desktop.
 * ====================================================================== */
BOOLEAN
DxgkpDeviceOwnsVidPnSource(
    _In_ D3DKMT_HANDLE hDevice,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId)
{
    BOOLEAN Owns;

    if (hDevice == 0 || VidPnSourceId >= DXGKP_MAX_SOURCES)
        return FALSE;

    DxgkpEnsureSourceOwnerMutex();
    ExAcquireFastMutex(&g_SourceOwnerMutex);
    Owns = (BOOLEAN)(g_SourceOwners[VidPnSourceId].OwnerDevice == hDevice);
    ExReleaseFastMutex(&g_SourceOwnerMutex);

    return Owns;
}

/* ========================================================================
 * Handle validation helpers
 * ====================================================================== */

static PDXGKP_VIDPN
DxgkpVidPnFromHandle(
    _In_ D3DKMDT_HVIDPN hVidPn)
{
    PDXGKP_VIDPN VidPn = (PDXGKP_VIDPN)hVidPn;

    if (VidPn == NULL)
        return NULL;

    if (VidPn->Signature != DXGKP_VIDPN_SIGNATURE)
    {
        DXGKRNL_ERR("DxgkpVidPnFromHandle: bad signature 0x%08lX (expected 0x%08lX) handle=%p\n",
                     VidPn->Signature, DXGKP_VIDPN_SIGNATURE, hVidPn);
        return NULL;
    }

    return VidPn;
}

/* Map a VidPN target ID (a ChildUid) to its mode-set index, or -1. */
static LONG
DxgkpTargetIndex(
    _In_ PDXGKP_VIDPN VidPn,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    ULONG i;

    for (i = 0; i < VidPn->NumTargets; i++)
    {
        if (VidPn->TargetIds[i] == TargetId)
            return (LONG)i;
    }
    return -1;
}

static PDXGKP_VIDPN
DxgkpTopologyFromHandle(
    _In_ D3DKMDT_HVIDPNTOPOLOGY hTopology)
{
    return DxgkpVidPnFromHandle((D3DKMDT_HVIDPN)hTopology);
}

static PDXGKP_VIDPN_SOURCE_MODESET
DxgkpSourceModeSetFromHandle(
    _In_ D3DKMDT_HVIDPNSOURCEMODESET hModeSet)
{
    return (PDXGKP_VIDPN_SOURCE_MODESET)hModeSet;
}

static PDXGKP_VIDPN_TARGET_MODESET
DxgkpTargetModeSetFromHandle(
    _In_ D3DKMDT_HVIDPNTARGETMODESET hModeSet)
{
    return (PDXGKP_VIDPN_TARGET_MODESET)hModeSet;
}

static PDXGKP_MONITOR_SOURCE_MODESET
DxgkpMonitorModeSetFromHandle(
    _In_ D3DKMDT_HMONITORSOURCEMODESET hModeSet)
{
    return (PDXGKP_MONITOR_SOURCE_MODESET)hModeSet;
}

/* ========================================================================
 * Default mode table
 * ====================================================================== */

typedef struct _DXGKP_DEFAULT_MODE
{
    UINT Width;
    UINT Height;
} DXGKP_DEFAULT_MODE;

static CONST DXGKP_DEFAULT_MODE g_DefaultModes[] =
{
    {  800,  600 },
    { 1024,  768 },
    { 1152,  864 },
    { 1280,  720 },
    { 1280,  800 },
    { 1280, 1024 },
    { 1366,  768 },
    { 1440,  900 },
    { 1600,  900 },
    { 1600, 1200 },
    { 1680, 1050 },
    { 1920, 1080 },
    { 1920, 1200 },
};

#define DXGKP_NUM_DEFAULT_MODES \
    (sizeof(g_DefaultModes) / sizeof(g_DefaultModes[0]))

/* ========================================================================
 * Mode normalization and comparison helpers
 * ====================================================================== */

static VOID
DxgkpNormalizeSourceMode(
    _Inout_ D3DKMDT_VIDPN_SOURCE_MODE *Mode)
{
    if ((Mode->Format.Graphics.VisibleRegionSize.cx == 0 ||
         Mode->Format.Graphics.VisibleRegionSize.cy == 0) &&
        Mode->Format.Graphics.PrimSurfSize.cx != 0 &&
        Mode->Format.Graphics.PrimSurfSize.cy != 0)
    {
        Mode->Format.Graphics.VisibleRegionSize = Mode->Format.Graphics.PrimSurfSize;
    }
}

static BOOLEAN
DxgkpAreEquivalentSourceModes(
    _In_ CONST D3DKMDT_VIDPN_SOURCE_MODE *Left,
    _In_ CONST D3DKMDT_VIDPN_SOURCE_MODE *Right)
{
    return (Left->Type == Right->Type &&
            Left->Format.Graphics.PrimSurfSize.cx == Right->Format.Graphics.PrimSurfSize.cx &&
            Left->Format.Graphics.PrimSurfSize.cy == Right->Format.Graphics.PrimSurfSize.cy &&
            Left->Format.Graphics.VisibleRegionSize.cx == Right->Format.Graphics.VisibleRegionSize.cx &&
            Left->Format.Graphics.VisibleRegionSize.cy == Right->Format.Graphics.VisibleRegionSize.cy &&
            Left->Format.Graphics.Stride == Right->Format.Graphics.Stride &&
            Left->Format.Graphics.PixelFormat == Right->Format.Graphics.PixelFormat &&
            Left->Format.Graphics.ColorBasis == Right->Format.Graphics.ColorBasis &&
            Left->Format.Graphics.PixelValueAccessMode == Right->Format.Graphics.PixelValueAccessMode);
}

static VOID
DxgkpNormalizeTargetMode(
    _Inout_ D3DKMDT_VIDPN_TARGET_MODE *Mode)
{
    if ((Mode->VideoSignalInfo.ActiveSize.cx == 0 ||
         Mode->VideoSignalInfo.ActiveSize.cy == 0) &&
        Mode->VideoSignalInfo.TotalSize.cx != 0 &&
        Mode->VideoSignalInfo.TotalSize.cy != 0)
    {
        Mode->VideoSignalInfo.ActiveSize = Mode->VideoSignalInfo.TotalSize;
    }

    if ((Mode->VideoSignalInfo.TotalSize.cx == 0 ||
         Mode->VideoSignalInfo.TotalSize.cy == 0) &&
        Mode->VideoSignalInfo.ActiveSize.cx != 0 &&
        Mode->VideoSignalInfo.ActiveSize.cy != 0)
    {
        Mode->VideoSignalInfo.TotalSize = Mode->VideoSignalInfo.ActiveSize;
    }
}

static BOOLEAN
DxgkpAreEquivalentTargetModes(
    _In_ CONST D3DKMDT_VIDPN_TARGET_MODE *Left,
    _In_ CONST D3DKMDT_VIDPN_TARGET_MODE *Right)
{
    return (Left->VideoSignalInfo.VideoStandard == Right->VideoSignalInfo.VideoStandard &&
            Left->VideoSignalInfo.TotalSize.cx == Right->VideoSignalInfo.TotalSize.cx &&
            Left->VideoSignalInfo.TotalSize.cy == Right->VideoSignalInfo.TotalSize.cy &&
            Left->VideoSignalInfo.ActiveSize.cx == Right->VideoSignalInfo.ActiveSize.cx &&
            Left->VideoSignalInfo.ActiveSize.cy == Right->VideoSignalInfo.ActiveSize.cy &&
            Left->VideoSignalInfo.VSyncFreq.Numerator == Right->VideoSignalInfo.VSyncFreq.Numerator &&
            Left->VideoSignalInfo.VSyncFreq.Denominator == Right->VideoSignalInfo.VSyncFreq.Denominator &&
            Left->VideoSignalInfo.HSyncFreq.Numerator == Right->VideoSignalInfo.HSyncFreq.Numerator &&
            Left->VideoSignalInfo.HSyncFreq.Denominator == Right->VideoSignalInfo.HSyncFreq.Denominator &&
            Left->VideoSignalInfo.PixelRate == Right->VideoSignalInfo.PixelRate &&
            Left->VideoSignalInfo.ScanLineOrdering == Right->VideoSignalInfo.ScanLineOrdering);
}

static VOID
DxgkpNormalizeMonitorMode(
    _Inout_ D3DKMDT_MONITOR_SOURCE_MODE *Mode)
{
    if ((Mode->VideoSignalInfo.ActiveSize.cx == 0 ||
         Mode->VideoSignalInfo.ActiveSize.cy == 0) &&
        Mode->VideoSignalInfo.TotalSize.cx != 0 &&
        Mode->VideoSignalInfo.TotalSize.cy != 0)
    {
        Mode->VideoSignalInfo.ActiveSize = Mode->VideoSignalInfo.TotalSize;
    }

    if ((Mode->VideoSignalInfo.TotalSize.cx == 0 ||
         Mode->VideoSignalInfo.TotalSize.cy == 0) &&
        Mode->VideoSignalInfo.ActiveSize.cx != 0 &&
        Mode->VideoSignalInfo.ActiveSize.cy != 0)
    {
        Mode->VideoSignalInfo.TotalSize = Mode->VideoSignalInfo.ActiveSize;
    }
}

static BOOLEAN
DxgkpAreEquivalentMonitorModes(
    _In_ CONST D3DKMDT_MONITOR_SOURCE_MODE *Left,
    _In_ CONST D3DKMDT_MONITOR_SOURCE_MODE *Right)
{
    return (Left->VideoSignalInfo.VideoStandard == Right->VideoSignalInfo.VideoStandard &&
            Left->VideoSignalInfo.TotalSize.cx == Right->VideoSignalInfo.TotalSize.cx &&
            Left->VideoSignalInfo.TotalSize.cy == Right->VideoSignalInfo.TotalSize.cy &&
            Left->VideoSignalInfo.ActiveSize.cx == Right->VideoSignalInfo.ActiveSize.cx &&
            Left->VideoSignalInfo.ActiveSize.cy == Right->VideoSignalInfo.ActiveSize.cy &&
            Left->VideoSignalInfo.VSyncFreq.Numerator == Right->VideoSignalInfo.VSyncFreq.Numerator &&
            Left->VideoSignalInfo.VSyncFreq.Denominator == Right->VideoSignalInfo.VSyncFreq.Denominator &&
            Left->VideoSignalInfo.HSyncFreq.Numerator == Right->VideoSignalInfo.HSyncFreq.Numerator &&
            Left->VideoSignalInfo.HSyncFreq.Denominator == Right->VideoSignalInfo.HSyncFreq.Denominator &&
            Left->VideoSignalInfo.PixelRate == Right->VideoSignalInfo.PixelRate &&
            Left->VideoSignalInfo.ScanLineOrdering == Right->VideoSignalInfo.ScanLineOrdering &&
            Left->ColorBasis == Right->ColorBasis &&
            Left->ColorCoeffDynamicRanges.FirstChannel == Right->ColorCoeffDynamicRanges.FirstChannel &&
            Left->ColorCoeffDynamicRanges.SecondChannel == Right->ColorCoeffDynamicRanges.SecondChannel &&
            Left->ColorCoeffDynamicRanges.ThirdChannel == Right->ColorCoeffDynamicRanges.ThirdChannel &&
            Left->ColorCoeffDynamicRanges.FourthChannel == Right->ColorCoeffDynamicRanges.FourthChannel &&
            Left->Origin == Right->Origin);
}

/* ========================================================================
 * Default mode population helpers
 * ====================================================================== */

static VOID
DxgkpPopulateDefaultSourceMode(
    _Out_ D3DKMDT_VIDPN_SOURCE_MODE *Mode,
    _In_  UINT                       Id,
    _In_  UINT                       Width,
    _In_  UINT                       Height)
{
    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Id   = Id;
    Mode->Type = D3DKMDT_RMT_GRAPHICS;

    Mode->Format.Graphics.PrimSurfSize.cx      = Width;
    Mode->Format.Graphics.PrimSurfSize.cy      = Height;
    Mode->Format.Graphics.VisibleRegionSize.cx = Width;
    Mode->Format.Graphics.VisibleRegionSize.cy = Height;
    Mode->Format.Graphics.Stride               = Width * 4;
    Mode->Format.Graphics.PixelFormat          = D3DDDIFMT_A8R8G8B8;
    Mode->Format.Graphics.ColorBasis           = D3DKMDT_CB_SCRGB;
    Mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
}

static VOID
DxgkpPopulateDefaultTargetMode(
    _Out_ D3DKMDT_VIDPN_TARGET_MODE *Mode,
    _In_  UINT                       Id,
    _In_  UINT                       Width,
    _In_  UINT                       Height)
{
    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Id = Id;

    Mode->VideoSignalInfo.VideoStandard      = D3DKMDT_VSS_OTHER;
    Mode->VideoSignalInfo.TotalSize.cx       = Width;
    Mode->VideoSignalInfo.TotalSize.cy       = Height;
    Mode->VideoSignalInfo.ActiveSize.cx      = Width;
    Mode->VideoSignalInfo.ActiveSize.cy      = Height;
    Mode->VideoSignalInfo.VSyncFreq.Numerator   = 60;
    Mode->VideoSignalInfo.VSyncFreq.Denominator = 1;
    Mode->VideoSignalInfo.HSyncFreq.Numerator   = (UINT)((ULONGLONG)Height * 60);
    Mode->VideoSignalInfo.HSyncFreq.Denominator = 1;
    Mode->VideoSignalInfo.PixelRate          = (SIZE_T)Width * Height * 60;
    Mode->VideoSignalInfo.ScanLineOrdering   = D3DDDI_VSSLO_PROGRESSIVE;

    Mode->Preference = D3DKMDT_MP_NOTPREFERRED;
}

static VOID
DxgkpPopulateDefaultMonitorMode(
    _Out_ D3DKMDT_MONITOR_SOURCE_MODE *Mode,
    _In_  UINT                         Id,
    _In_  UINT                         Width,
    _In_  UINT                         Height)
{
    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Id = Id;

    Mode->VideoSignalInfo.VideoStandard      = D3DKMDT_VSS_OTHER;
    Mode->VideoSignalInfo.TotalSize.cx       = Width;
    Mode->VideoSignalInfo.TotalSize.cy       = Height;
    Mode->VideoSignalInfo.ActiveSize.cx      = Width;
    Mode->VideoSignalInfo.ActiveSize.cy      = Height;
    Mode->VideoSignalInfo.VSyncFreq.Numerator   = 60;
    Mode->VideoSignalInfo.VSyncFreq.Denominator = 1;
    Mode->VideoSignalInfo.HSyncFreq.Numerator   = (UINT)((ULONGLONG)Height * 60);
    Mode->VideoSignalInfo.HSyncFreq.Denominator = 1;
    Mode->VideoSignalInfo.PixelRate          = (SIZE_T)Width * Height * 60;
    Mode->VideoSignalInfo.ScanLineOrdering   = D3DDDI_VSSLO_PROGRESSIVE;

    Mode->ColorBasis = D3DKMDT_CB_SRGB;
    Mode->ColorCoeffDynamicRanges.FirstChannel  = 8;
    Mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    Mode->ColorCoeffDynamicRanges.ThirdChannel  = 8;
    Mode->ColorCoeffDynamicRanges.FourthChannel = 0;
    Mode->Origin     = D3DKMDT_MCO_DRIVER;
    Mode->Preference = D3DKMDT_MP_PREFERRED;
}

static VOID
DxgkpPopulateDefaultPath(
    _Out_ D3DKMDT_VIDPN_PRESENT_PATH *Path,
    _In_  D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    RtlZeroMemory(Path, sizeof(*Path));
    Path->VidPnSourceId   = SourceId;
    Path->VidPnTargetId   = TargetId;
    Path->ImportanceOrdinal = D3DKMDT_VPPI_PRIMARY;

    /* New paths start with scaling unpinned, as on Windows: the miniport
     * pins it during cofunctional enumeration (a pinned IDENTITY forbids a
     * source smaller than the panel's native mode). */
    Path->ContentTransformation.Scaling  = D3DKMDT_VPPS_UNPINNED;
    Path->ContentTransformation.ScalingSupport.Identity = 1;
    Path->ContentTransformation.ScalingSupport.Centered = 1;
    Path->ContentTransformation.ScalingSupport.Stretched = 1;

    Path->ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    Path->ContentTransformation.RotationSupport.Identity = 1;
    Path->ContentTransformation.RotationSupport.Rotate90 = 0;
    Path->ContentTransformation.RotationSupport.Rotate180 = 0;
    Path->ContentTransformation.RotationSupport.Rotate270 = 0;

    Path->GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    Path->GammaRamp.DataSize = 0;

    Path->VidPnTargetColorBasis = D3DKMDT_CB_SCRGB;
    Path->VidPnTargetColorCoeffDynamicRanges.FirstChannel  = 8;
    Path->VidPnTargetColorCoeffDynamicRanges.SecondChannel = 8;
    Path->VidPnTargetColorCoeffDynamicRanges.ThirdChannel  = 8;
    Path->VidPnTargetColorCoeffDynamicRanges.FourthChannel = 0;

    Path->Content = D3DKMDT_VPPC_GRAPHICS;
}

/* ========================================================================
 * Mode set allocation/deallocation helpers
 * ====================================================================== */

static PDXGKP_VIDPN_SOURCE_MODESET
DxgkpAllocateSourceModeSet(
    _In_ PDXGKP_VIDPN VidPn,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;

    ModeSet = (PDXGKP_VIDPN_SOURCE_MODESET)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(DXGKP_VIDPN_SOURCE_MODESET), TAG_DXGK_MODESET);
    if (ModeSet == NULL)
        return NULL;

    RtlZeroMemory(ModeSet, sizeof(*ModeSet));
    ModeSet->Owner = VidPn;
    ModeSet->SourceId = SourceId;
    ModeSet->PinnedModeId = (UINT)-1;
    ModeSet->NextModeId = 0;

    return ModeSet;
}

static PDXGKP_VIDPN_TARGET_MODESET
DxgkpAllocateTargetModeSet(
    _In_ PDXGKP_VIDPN VidPn,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;

    ModeSet = (PDXGKP_VIDPN_TARGET_MODESET)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(DXGKP_VIDPN_TARGET_MODESET), TAG_DXGK_MODESET);
    if (ModeSet == NULL)
        return NULL;

    RtlZeroMemory(ModeSet, sizeof(*ModeSet));
    ModeSet->Owner = VidPn;
    ModeSet->TargetId = TargetId;
    ModeSet->PinnedModeId = (UINT)-1;
    ModeSet->NextModeId = 0;

    return ModeSet;
}

static PDXGKP_MONITOR_SOURCE_MODESET
DxgkpAllocateMonitorModeSet(
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;

    ModeSet = (PDXGKP_MONITOR_SOURCE_MODESET)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(DXGKP_MONITOR_SOURCE_MODESET), TAG_DXGK_MODESET);
    if (ModeSet == NULL)
        return NULL;

    RtlZeroMemory(ModeSet, sizeof(*ModeSet));
    ModeSet->TargetId = TargetId;
    ModeSet->NextModeId = 0;

    return ModeSet;
}

static VOID
DxgkpPopulateDefaultModes(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ PDXGKP_VIDPN_SOURCE_MODESET SrcSet,
    _In_ PDXGKP_VIDPN_TARGET_MODESET TgtSet,
    _In_ PDXGKP_MONITOR_SOURCE_MODESET MonSet)
{
    UINT i;
    UINT NumModes = min(DXGKP_NUM_DEFAULT_MODES, DXGKP_MAX_MODES);
    UINT Width = Adapter->PostDisplayWidth;
    UINT Height = Adapter->PostDisplayHeight;
    BOOLEAN HavePostMode = FALSE;

    for (i = 0; i < NumModes; i++)
    {
        const DXGKP_DEFAULT_MODE *Mode = &g_DefaultModes[i];

        if (Mode->Width == Width && Mode->Height == Height)
            HavePostMode = TRUE;
        DxgkpPopulateDefaultSourceMode(&SrcSet->Modes[i], i, Mode->Width, Mode->Height);
        DxgkpPopulateDefaultTargetMode(&TgtSet->Modes[i], i, Mode->Width, Mode->Height);
        DxgkpPopulateDefaultMonitorMode(&MonSet->Modes[i], i, Mode->Width, Mode->Height);
    }

    /* The basic display driver presents to the firmware's existing scanout.
     * Include its exact size even when only a nearby mode is in the table
     * (e.g. 1360x768 vs 1366x768). Keep the original mode IDs and leave
     * other miniports' enumeration and secondary outputs alone. */
    if (!HavePostMode && NumModes < DXGKP_MAX_MODES && SrcSet->SourceId == 0 &&
        Adapter->MiniportContext && Adapter->MiniportContext->IsBasicDisplayFallback &&
        Width && Height && (ULONGLONG)Width * Height <= MAXULONG / 4 &&
        Height <= MAXULONG / 60)
    {
        DxgkpPopulateDefaultSourceMode(&SrcSet->Modes[i], i, Width, Height);
        DxgkpPopulateDefaultTargetMode(&TgtSet->Modes[i], i, Width, Height);
        DxgkpPopulateDefaultMonitorMode(&MonSet->Modes[i], i, Width, Height);
        NumModes++;
    }

    SrcSet->NumModes = SrcSet->NextModeId = NumModes;
    TgtSet->NumModes = TgtSet->NextModeId = NumModes;
    MonSet->NumModes = MonSet->NextModeId = NumModes;
}

/* ========================================================================
 * VidPN object lifecycle
 * ====================================================================== */

/*
 * Fill VidPn->TargetIds from the miniport's child descriptors: every
 * TypeVideoOutput child is a VidPN target, its ChildUid is the target ID,
 * and connected outputs are ordered first.  Returns the target count and
 * the number of connected targets.  Without descriptors (a miniport that
 * has not been asked yet) fall back to IDs 0..N-1, all treated connected.
 */
static ULONG
DxgkpBuildTargetIds(
    _In_  PDXGKRNL_ADAPTER Adapter,
    _Inout_ PDXGKP_VIDPN   VidPn,
    _Out_ PULONG           NumConnected)
{
    PDXGK_CHILD_DESCRIPTOR Desc = Adapter->ChildDescriptors;
    D3DDDI_VIDEO_PRESENT_TARGET_ID Disconnected[DXGKP_MAX_TARGETS];
    ULONG NumOn = 0, NumOff = 0, i;

    if (Desc != NULL)
    {
        for (i = 0; i < Adapter->NumberOfChildren; i++)
        {
            BOOLEAN Connected = FALSE;

            if (Desc[i].ChildDeviceType != TypeVideoOutput)
                continue;

            if (Desc[i].ChildCapabilities.HpdAwareness == HpdAwarenessAlwaysConnected)
            {
                Connected = TRUE;
            }
            else if (Adapter->MiniportContext->InitData.s.DxgkDdiQueryChildStatus != NULL)
            {
                DXGK_CHILD_STATUS ChildStatus;

                RtlZeroMemory(&ChildStatus, sizeof(ChildStatus));
                ChildStatus.Type     = StatusConnection;
                ChildStatus.ChildUid = Desc[i].ChildUid;
                if (NT_SUCCESS(Adapter->MiniportContext->InitData.s.DxgkDdiQueryChildStatus(
                        Adapter->MiniportDeviceContext, &ChildStatus, TRUE)))
                {
                    Connected = ChildStatus.HotPlug.Connected;
                }
            }

            /* A connection the miniport reported through
             * DxgkCbIndicateChildStatus counts as well. */
            if (!Connected)
            {
                BOOLEAN Reported;

                if (DxgkpGetReportedChildConnection(Adapter, Desc[i].ChildUid, &Reported))
                    Connected = Reported;
            }

            DXGKRNL_TRACE("DxgkpBuildTargetIds: target ChildUid=%lu Hpd=%d connected=%d\n",
                          Desc[i].ChildUid,
                          Desc[i].ChildCapabilities.HpdAwareness, Connected);

            if (Connected && NumOn < DXGKP_MAX_TARGETS)
                VidPn->TargetIds[NumOn++] = Desc[i].ChildUid;
            else if (!Connected && NumOff < DXGKP_MAX_TARGETS)
                Disconnected[NumOff++] = Desc[i].ChildUid;
        }

        for (i = 0; i < NumOff && NumOn + i < DXGKP_MAX_TARGETS; i++)
            VidPn->TargetIds[NumOn + i] = Disconnected[i];

        if (NumOn + NumOff > 0)
        {
            *NumConnected = NumOn;
            return min(NumOn + NumOff, DXGKP_MAX_TARGETS);
        }
    }

    NumOn = (Adapter->NumberOfChildren > 0) ? Adapter->NumberOfChildren : 1;
    if (NumOn > DXGKP_MAX_TARGETS) NumOn = DXGKP_MAX_TARGETS;
    for (i = 0; i < NumOn; i++)
        VidPn->TargetIds[i] = i;
    *NumConnected = NumOn;
    return NumOn;
}

NTSTATUS
DxgkVidPnCreateForAdapter(
    _In_  PDXGKRNL_ADAPTER  Adapter,
    _Out_ D3DKMDT_HVIDPN   *phVidPn)
{
    PDXGKP_VIDPN VidPn;
    ULONG NumSources, NumTargets, NumConnected;
    ULONG i, PathCount;

    PAGED_CODE();

    if (phVidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    *phVidPn = NULL;

    DxgkpEnsureSourceOwnerMutex();

    VidPn = (PDXGKP_VIDPN)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(DXGKP_VIDPN), TAG_DXGK_VIDPN);
    if (VidPn == NULL)
    {
        DXGKRNL_ERR("DxgkVidPnCreateForAdapter: failed to allocate VidPN\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(VidPn, sizeof(*VidPn));
    VidPn->Signature = DXGKP_VIDPN_SIGNATURE;
    VidPn->RefCount  = 1;
    VidPn->Adapter   = Adapter;

    /* Determine source/target counts from adapter. */
    NumSources = (Adapter->NumberOfVideoPresentSources > 0)
                 ? Adapter->NumberOfVideoPresentSources : 1;
    if (NumSources > DXGKP_MAX_SOURCES) NumSources = DXGKP_MAX_SOURCES;
    VidPn->NumSources = NumSources;

    NumTargets = DxgkpBuildTargetIds(Adapter, VidPn, &NumConnected);
    VidPn->NumTargets = NumTargets;

    /* Allocate mode sets for each source and target. */
    for (i = 0; i < NumSources; i++)
    {
        VidPn->SourceModeSets[i] = DxgkpAllocateSourceModeSet(VidPn, i);
        if (VidPn->SourceModeSets[i] == NULL)
            goto Fail;
    }

    for (i = 0; i < NumTargets; i++)
    {
        VidPn->TargetModeSets[i] = DxgkpAllocateTargetModeSet(VidPn, VidPn->TargetIds[i]);
        if (VidPn->TargetModeSets[i] == NULL)
            goto Fail;

        VidPn->MonitorModeSets[i] = DxgkpAllocateMonitorModeSet(VidPn->TargetIds[i]);
        if (VidPn->MonitorModeSets[i] == NULL)
            goto Fail;
    }

    /* Populate default modes for each source/target pair. */
    /* Like Windows, the initial topology only drives connected outputs:
     * a path to a disconnected child makes the miniport reject the VidPN. */
    PathCount = (NumSources < NumConnected) ? NumSources : NumConnected;
    if (PathCount > DXGKP_MAX_PATHS) PathCount = DXGKP_MAX_PATHS;

    for (i = 0; i < PathCount; i++)
    {
        DxgkpPopulateDefaultPath(&VidPn->Paths[i], i, VidPn->TargetIds[i]);
        DxgkpPopulateDefaultModes(
            Adapter,
            VidPn->SourceModeSets[i],
            VidPn->TargetModeSets[i],
            VidPn->MonitorModeSets[i]);
    }
    VidPn->NumPaths = PathCount;

    *phVidPn = (D3DKMDT_HVIDPN)VidPn;

    DXGKRNL_TRACE("DxgkVidPnCreateForAdapter: created VidPN %p for adapter %p "
                  "(%lu sources, %lu targets, %lu paths)\n",
                  VidPn, Adapter, NumSources, NumTargets, PathCount);

    return STATUS_SUCCESS;

Fail:
    /* Clean up partially allocated mode sets. */
    for (i = 0; i < DXGKP_MAX_SOURCES; i++)
    {
        if (VidPn->SourceModeSets[i] != NULL)
        {
            ExFreePoolWithTag(VidPn->SourceModeSets[i], TAG_DXGK_MODESET);
            VidPn->SourceModeSets[i] = NULL;
        }
    }
    for (i = 0; i < DXGKP_MAX_TARGETS; i++)
    {
        if (VidPn->TargetModeSets[i] != NULL)
        {
            ExFreePoolWithTag(VidPn->TargetModeSets[i], TAG_DXGK_MODESET);
            VidPn->TargetModeSets[i] = NULL;
        }
        if (VidPn->MonitorModeSets[i] != NULL)
        {
            ExFreePoolWithTag(VidPn->MonitorModeSets[i], TAG_DXGK_MODESET);
            VidPn->MonitorModeSets[i] = NULL;
        }
    }
    ExFreePoolWithTag(VidPn, TAG_DXGK_VIDPN);
    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS
DxgkVidPnClone(
    _In_  D3DKMDT_HVIDPN  hSourceVidPn,
    _Out_ D3DKMDT_HVIDPN *phClonedVidPn)
{
    PDXGKP_VIDPN Source, Clone;
    ULONG i;

    PAGED_CODE();

    if (phClonedVidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    *phClonedVidPn = NULL;

    Source = DxgkpVidPnFromHandle(hSourceVidPn);
    if (Source == NULL)
        return STATUS_INVALID_PARAMETER;

    Clone = (PDXGKP_VIDPN)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(DXGKP_VIDPN), TAG_DXGK_VIDPN);
    if (Clone == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Clone, sizeof(*Clone));
    Clone->Signature  = DXGKP_VIDPN_SIGNATURE;
    Clone->RefCount   = 1;
    Clone->Adapter    = Source->Adapter;
    Clone->NumSources = Source->NumSources;
    Clone->NumTargets = Source->NumTargets;
    RtlCopyMemory(Clone->TargetIds, Source->TargetIds, sizeof(Clone->TargetIds));
    Clone->NumPaths   = Source->NumPaths;

    /* Copy paths. */
    RtlCopyMemory(Clone->Paths, Source->Paths,
                   Source->NumPaths * sizeof(D3DKMDT_VIDPN_PRESENT_PATH));

    /* Deep-copy source mode sets. */
    for (i = 0; i < Source->NumSources; i++)
    {
        if (Source->SourceModeSets[i] != NULL)
        {
            Clone->SourceModeSets[i] = DxgkpAllocateSourceModeSet(Clone, i);
            if (Clone->SourceModeSets[i] == NULL)
                goto CloneFail;
            RtlCopyMemory(Clone->SourceModeSets[i], Source->SourceModeSets[i],
                           sizeof(DXGKP_VIDPN_SOURCE_MODESET));
            Clone->SourceModeSets[i]->Owner = Clone;
        }
    }

    /* Deep-copy target mode sets and monitor mode sets. */
    for (i = 0; i < Source->NumTargets; i++)
    {
        if (Source->TargetModeSets[i] != NULL)
        {
            Clone->TargetModeSets[i] = DxgkpAllocateTargetModeSet(Clone, i);
            if (Clone->TargetModeSets[i] == NULL)
                goto CloneFail;
            RtlCopyMemory(Clone->TargetModeSets[i], Source->TargetModeSets[i],
                           sizeof(DXGKP_VIDPN_TARGET_MODESET));
            Clone->TargetModeSets[i]->Owner = Clone;
        }
        if (Source->MonitorModeSets[i] != NULL)
        {
            Clone->MonitorModeSets[i] = DxgkpAllocateMonitorModeSet(i);
            if (Clone->MonitorModeSets[i] == NULL)
                goto CloneFail;
            RtlCopyMemory(Clone->MonitorModeSets[i], Source->MonitorModeSets[i],
                           sizeof(DXGKP_MONITOR_SOURCE_MODESET));
        }
    }

    *phClonedVidPn = (D3DKMDT_HVIDPN)Clone;
    DXGKRNL_TRACE("DxgkVidPnClone: cloned %p -> %p\n", Source, Clone);
    return STATUS_SUCCESS;

CloneFail:
    DxgkVidPnDestroy((D3DKMDT_HVIDPN)Clone);
    return STATUS_INSUFFICIENT_RESOURCES;
}

VOID
DxgkVidPnDestroy(
    _In_ D3DKMDT_HVIDPN hVidPn)
{
    PDXGKP_VIDPN VidPn;
    ULONG i;

    if (hVidPn == NULL)
        return;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return;

    DXGKRNL_TRACE("DxgkVidPnDestroy: freeing VidPN %p\n", VidPn);

    VidPn->Signature = 0;

    for (i = 0; i < DXGKP_MAX_SOURCES; i++)
    {
        if (VidPn->SourceModeSets[i] != NULL)
        {
            ExFreePoolWithTag(VidPn->SourceModeSets[i], TAG_DXGK_MODESET);
            VidPn->SourceModeSets[i] = NULL;
        }
    }
    for (i = 0; i < DXGKP_MAX_TARGETS; i++)
    {
        if (VidPn->TargetModeSets[i] != NULL)
        {
            ExFreePoolWithTag(VidPn->TargetModeSets[i], TAG_DXGK_MODESET);
            VidPn->TargetModeSets[i] = NULL;
        }
        if (VidPn->MonitorModeSets[i] != NULL)
        {
            ExFreePoolWithTag(VidPn->MonitorModeSets[i], TAG_DXGK_MODESET);
            VidPn->MonitorModeSets[i] = NULL;
        }
    }

    ExFreePoolWithTag(VidPn, TAG_DXGK_VIDPN);
}

/* ========================================================================
 * Hot-plug detection support
 * ====================================================================== */

/*
 * DxgkVidPnRefreshTopology
 *
 * Rebuilds the topology of Adapter->VidPn from the connection states the
 * miniport reports now (DxgkDdiQueryChildStatus, and what it reported
 * through DxgkCbIndicateChildStatus): paths to the connected outputs, in
 * that order, with default mode sets.  The start-time VidPN may predate
 * the miniport's own detection (AMD's atikmdag reports its internal eDP
 * panel disconnected right after DxgkDdiStartDevice on some boots).
 *
 * The VidPN object is updated in place, so pointers to it and to its mode
 * sets stay valid.  Returns TRUE if the paths changed.
 *
 * IRQL: PASSIVE_LEVEL, Adapter->ModeSetMutex held
 */
BOOLEAN
DxgkVidPnRefreshTopology(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PDXGKP_VIDPN Cur, New;
    D3DKMDT_HVIDPN hNew = NULL;
    BOOLEAN Changed;
    ULONG i;

    PAGED_CODE();

    Cur = (PDXGKP_VIDPN)Adapter->VidPn;
    if (Cur == NULL || Cur->Signature != DXGKP_VIDPN_SIGNATURE)
        return FALSE;

    if (!NT_SUCCESS(DxgkVidPnCreateForAdapter(Adapter, &hNew)))
        return FALSE;
    New = (PDXGKP_VIDPN)hNew;

    /* Both are built from the same child descriptors. */
    ASSERT(New->NumSources == Cur->NumSources && New->NumTargets == Cur->NumTargets);
    if (New->NumSources != Cur->NumSources || New->NumTargets != Cur->NumTargets)
    {
        DXGKRNL_WARN("DxgkVidPnRefreshTopology: %lu/%lu sources/targets, was %lu/%lu\n",
                     New->NumSources, New->NumTargets, Cur->NumSources, Cur->NumTargets);
        DxgkVidPnDestroy(hNew);
        return FALSE;
    }

    Changed = (New->NumPaths != Cur->NumPaths);
    for (i = 0; !Changed && i < New->NumPaths; i++)
    {
        Changed = (New->Paths[i].VidPnSourceId != Cur->Paths[i].VidPnSourceId ||
                   New->Paths[i].VidPnTargetId != Cur->Paths[i].VidPnTargetId);
    }

    if (Changed)
    {
        DXGKRNL_WARN("DxgkVidPnRefreshTopology: %Iu path(s), was %Iu; first target %ld\n",
                     New->NumPaths, Cur->NumPaths,
                     New->NumPaths ? (LONG)New->Paths[0].VidPnTargetId : -1);

        RtlCopyMemory(Cur->TargetIds, New->TargetIds, sizeof(Cur->TargetIds));
        RtlCopyMemory(Cur->Paths, New->Paths, sizeof(Cur->Paths));
        Cur->NumPaths = New->NumPaths;

        for (i = 0; i < Cur->NumSources; i++)
        {
            *Cur->SourceModeSets[i] = *New->SourceModeSets[i];
            Cur->SourceModeSets[i]->Owner = Cur;
        }
        for (i = 0; i < Cur->NumTargets; i++)
        {
            *Cur->TargetModeSets[i] = *New->TargetModeSets[i];
            Cur->TargetModeSets[i]->Owner = Cur;
            *Cur->MonitorModeSets[i] = *New->MonitorModeSets[i];
        }
    }

    DxgkVidPnDestroy(hNew);
    return Changed;
}

NTSTATUS
DxgkVidPnRebuildForHotPlug(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PAGED_CODE();

    if (Adapter == NULL)
        return STATUS_INVALID_PARAMETER;

    /*
     * For now, the existing VidPN is valid (it was created at adapter start).
     * A full implementation would:
     *   1. Query each child's connection status
     *   2. Read EDID from connected monitors
     *   3. Rebuild mode sets based on EDID data
     *   4. Call DxgkDdiRecommendFunctionalVidPn
     *   5. CommitVidPn with the new topology
     *
     * For the current DOD path, the existing VidPN remains valid.
     */
    DXGKRNL_TRACE("DxgkVidPnRebuildForHotPlug: adapter %p (topology preserved)\n",
                  Adapter);
    return STATUS_SUCCESS;
}

/* ========================================================================
 * DxgkCbQueryVidPnInterface
 * ====================================================================== */

NTSTATUS
APIENTRY
DxgkCbQueryVidPnInterface(
    _In_  D3DKMDT_HVIDPN                       hVidPn,
    _In_  DXGK_VIDPN_INTERFACE_VERSION         VidPnInterfaceVersion,
    _Out_ CONST DXGK_VIDPN_INTERFACE**         ppVidPnInterface)
{
    PDXGKP_VIDPN VidPn;

    DXGKRNL_TRACE("DxgkCbQueryVidPnInterface: hVidPn=%p version=%d\n",
                  hVidPn, VidPnInterfaceVersion);

    if (ppVidPnInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppVidPnInterface = NULL;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
    {
        DXGKRNL_ERR("DxgkCbQueryVidPnInterface: invalid hVidPn %p\n", hVidPn);
        return STATUS_INVALID_PARAMETER;
    }

    if (VidPnInterfaceVersion != DXGK_VIDPN_INTERFACE_VERSION_V1)
    {
        DXGKRNL_WARN("DxgkCbQueryVidPnInterface: unsupported version %d, "
                     "returning V1\n", VidPnInterfaceVersion);
    }

    *ppVidPnInterface = &g_VidPnInterface;
    return STATUS_SUCCESS;
}

NTSTATUS
APIENTRY
DxgkCbQueryMonitorInterface(
    _In_  HANDLE                               hAdapter,
    _In_  UINT                                 MonitorInterfaceVersion,
    _Out_ PVOID*                               ppMonitorInterface)
{
    DXGKRNL_TRACE("DxgkCbQueryMonitorInterface: hAdapter=%p version=%u\n",
                  hAdapter, MonitorInterfaceVersion);

    if (ppMonitorInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppMonitorInterface = NULL;

    if (hAdapter == NULL)
    {
        DXGKRNL_ERR("DxgkCbQueryMonitorInterface: NULL hAdapter\n");
        return STATUS_INVALID_PARAMETER;
    }

    *ppMonitorInterface = (PVOID)&g_MonitorInterface;
    return STATUS_SUCCESS;
}

/* ========================================================================
 * Top-level VidPN interface (DXGK_VIDPN_INTERFACE) implementations
 * ====================================================================== */

static NTSTATUS APIENTRY
VidPn_GetTopology(
    _In_  D3DKMDT_HVIDPN                              hVidPn,
    _Out_ D3DKMDT_HVIDPNTOPOLOGY*                     phVidPnTopology,
    _Out_ CONST DXGK_VIDPNTOPOLOGY_INTERFACE**        ppVidPnTopologyInterface)
{
    PDXGKP_VIDPN VidPn;

    if (phVidPnTopology == NULL || ppVidPnTopologyInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    *phVidPnTopology           = (D3DKMDT_HVIDPNTOPOLOGY)VidPn;
    *ppVidPnTopologyInterface  = &g_VidPnTopologyInterface;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_AcquireSourceModeSet(
    _In_  D3DKMDT_HVIDPN                              hVidPn,
    _In_  D3DDDI_VIDEO_PRESENT_SOURCE_ID               VidPnSourceId,
    _Out_ D3DKMDT_HVIDPNSOURCEMODESET*                phVidPnSourceModeSet,
    _Out_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE**   ppVidPnSourceModeSetInterface)
{
    PDXGKP_VIDPN VidPn;

    if (phVidPnSourceModeSet == NULL || ppVidPnSourceModeSetInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (VidPnSourceId >= VidPn->NumSources || VidPn->SourceModeSets[VidPnSourceId] == NULL)
    {
        DXGKRNL_WARN("VidPn_AcquireSourceModeSet: invalid source %u (max %lu)\n",
                     VidPnSourceId, VidPn->NumSources);
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    }

    *phVidPnSourceModeSet          = (D3DKMDT_HVIDPNSOURCEMODESET)VidPn->SourceModeSets[VidPnSourceId];
    *ppVidPnSourceModeSetInterface = &g_VidPnSourceModeSetInterface;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_ReleaseSourceModeSet(
    _In_ D3DKMDT_HVIDPN                               hVidPn,
    _In_ D3DKMDT_HVIDPNSOURCEMODESET                  hVidPnSourceModeSet)
{
    UNREFERENCED_PARAMETER(hVidPn);
    UNREFERENCED_PARAMETER(hVidPnSourceModeSet);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_CreateNewSourceModeSet(
    _In_  D3DKMDT_HVIDPN                              hVidPn,
    _In_  D3DDDI_VIDEO_PRESENT_SOURCE_ID               VidPnSourceId,
    _Out_ D3DKMDT_HVIDPNSOURCEMODESET*                phVidPnSourceModeSet,
    _Out_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE**   ppVidPnSourceModeSetInterface)
{
    PDXGKP_VIDPN VidPn;
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;

    if (phVidPnSourceModeSet == NULL || ppVidPnSourceModeSetInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (VidPnSourceId >= VidPn->NumSources)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;

    /* Clear existing mode set for this source (reuse allocation). */
    ModeSet = VidPn->SourceModeSets[VidPnSourceId];
    if (ModeSet == NULL)
    {
        ModeSet = DxgkpAllocateSourceModeSet(VidPn, VidPnSourceId);
        if (ModeSet == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        VidPn->SourceModeSets[VidPnSourceId] = ModeSet;
    }
    else
    {
        ModeSet->NumModes     = 0;
        ModeSet->PinnedModeId = (UINT)-1;
        ModeSet->NextModeId   = 0;
    }
    VidPn->NewSourceModeValid = FALSE;

    *phVidPnSourceModeSet          = (D3DKMDT_HVIDPNSOURCEMODESET)ModeSet;
    *ppVidPnSourceModeSetInterface = &g_VidPnSourceModeSetInterface;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_AssignSourceModeSet(
    _In_ D3DKMDT_HVIDPN                               hVidPn,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID                VidPnSourceId,
    _In_ D3DKMDT_HVIDPNSOURCEMODESET                  hVidPnSourceModeSet)
{
    PDXGKP_VIDPN VidPn;
    UNREFERENCED_PARAMETER(hVidPnSourceModeSet);

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (VidPnSourceId >= VidPn->NumSources)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;

    /* In-place model: assignment is a no-op. */
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_AssignMultisamplingMethodSet(
    _In_ D3DKMDT_HVIDPN                               hVidPn,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID                VidPnSourceId,
    _In_ CONST D3DDDI_MULTISAMPLINGMETHOD*            pMultisamplingMethod)
{
    PDXGKP_VIDPN VidPn;
    UNREFERENCED_PARAMETER(pMultisamplingMethod);

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (VidPnSourceId >= VidPn->NumSources)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_AcquireTargetModeSet(
    _In_  D3DKMDT_HVIDPN                              hVidPn,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID               VidPnTargetId,
    _Out_ D3DKMDT_HVIDPNTARGETMODESET*                phVidPnTargetModeSet,
    _Out_ CONST DXGK_VIDPNTARGETMODESET_INTERFACE**   ppVidPnTargetModeSetInterface)
{
    LONG Index;
    PDXGKP_VIDPN VidPn;

    if (phVidPnTargetModeSet == NULL || ppVidPnTargetModeSetInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    Index = DxgkpTargetIndex(VidPn, VidPnTargetId);
    if (Index < 0 || VidPn->TargetModeSets[Index] == NULL)
    {
        DXGKRNL_WARN("VidPn_AcquireTargetModeSet: invalid target %u (max %lu)\n",
                     VidPnTargetId, VidPn->NumTargets);
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    }

    *phVidPnTargetModeSet          = (D3DKMDT_HVIDPNTARGETMODESET)VidPn->TargetModeSets[Index];
    *ppVidPnTargetModeSetInterface = &g_VidPnTargetModeSetInterface;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_ReleaseTargetModeSet(
    _In_ D3DKMDT_HVIDPN                               hVidPn,
    _In_ D3DKMDT_HVIDPNTARGETMODESET                  hVidPnTargetModeSet)
{
    UNREFERENCED_PARAMETER(hVidPn);
    UNREFERENCED_PARAMETER(hVidPnTargetModeSet);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_CreateNewTargetModeSet(
    _In_  D3DKMDT_HVIDPN                              hVidPn,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID               VidPnTargetId,
    _Out_ D3DKMDT_HVIDPNTARGETMODESET*                phVidPnTargetModeSet,
    _Out_ CONST DXGK_VIDPNTARGETMODESET_INTERFACE**   ppVidPnTargetModeSetInterface)
{
    LONG Index;
    PDXGKP_VIDPN VidPn;
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;

    if (phVidPnTargetModeSet == NULL || ppVidPnTargetModeSetInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    Index = DxgkpTargetIndex(VidPn, VidPnTargetId);
    if (Index < 0)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;

    ModeSet = VidPn->TargetModeSets[Index];
    if (ModeSet == NULL)
    {
        ModeSet = DxgkpAllocateTargetModeSet(VidPn, VidPnTargetId);
        if (ModeSet == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        VidPn->TargetModeSets[Index] = ModeSet;
    }
    else
    {
        ModeSet->NumModes     = 0;
        ModeSet->PinnedModeId = (UINT)-1;
        ModeSet->NextModeId   = 0;
    }
    VidPn->NewTargetModeValid = FALSE;

    *phVidPnTargetModeSet          = (D3DKMDT_HVIDPNTARGETMODESET)ModeSet;
    *ppVidPnTargetModeSetInterface = &g_VidPnTargetModeSetInterface;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPn_AssignTargetModeSet(
    _In_ D3DKMDT_HVIDPN                               hVidPn,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID                VidPnTargetId,
    _In_ D3DKMDT_HVIDPNTARGETMODESET                  hVidPnTargetModeSet)
{
    PDXGKP_VIDPN VidPn;
    UNREFERENCED_PARAMETER(hVidPnTargetModeSet);

    VidPn = DxgkpVidPnFromHandle(hVidPn);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (DxgkpTargetIndex(VidPn, VidPnTargetId) < 0)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;

    return STATUS_SUCCESS;
}

/* ========================================================================
 * Topology interface (DXGK_VIDPNTOPOLOGY_INTERFACE) implementations
 * ====================================================================== */

static NTSTATUS APIENTRY
VidPnTopology_GetNumPaths(
    _In_  D3DKMDT_HVIDPNTOPOLOGY hVidPnTopology,
    _Out_ SIZE_T*                pNumPaths)
{
    PDXGKP_VIDPN VidPn;

    if (pNumPaths == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    *pNumPaths = VidPn->NumPaths;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTopology_GetNumPathsFromSource(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _In_  D3DDDI_VIDEO_PRESENT_SOURCE_ID        VidPnSourceId,
    _Out_ SIZE_T*                               pNumPathsFromSource)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T Count = 0;
    SIZE_T i;

    if (pNumPathsFromSource == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnSourceId == VidPnSourceId)
            Count++;
    }

    *pNumPathsFromSource = Count;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTopology_EnumPathTargetsFromSource(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _In_  D3DDDI_VIDEO_PRESENT_SOURCE_ID        VidPnSourceId,
    _In_  D3DKMDT_VIDPN_PRESENT_PATH_INDEX      PathIndex,
    _Out_ D3DDDI_VIDEO_PRESENT_TARGET_ID*       pVidPnTargetId)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T i, MatchIndex = 0;

    if (pVidPnTargetId == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnSourceId == VidPnSourceId)
        {
            if (MatchIndex == PathIndex)
            {
                *pVidPnTargetId = VidPn->Paths[i].VidPnTargetId;
                return STATUS_SUCCESS;
            }
            MatchIndex++;
        }
    }

    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
}

static NTSTATUS APIENTRY
VidPnTopology_GetPathSourceFromTarget(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID        VidPnTargetId,
    _Out_ D3DDDI_VIDEO_PRESENT_SOURCE_ID*       pVidPnSourceId)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T i;

    if (pVidPnSourceId == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnTargetId == VidPnTargetId)
        {
            *pVidPnSourceId = VidPn->Paths[i].VidPnSourceId;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_TARGET_NOT_IN_TOPOLOGY;
}

static NTSTATUS APIENTRY
VidPnTopology_AcquirePathInfo(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _In_  D3DDDI_VIDEO_PRESENT_SOURCE_ID        VidPnSourceId,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID        VidPnTargetId,
    _Out_ CONST D3DKMDT_VIDPN_PRESENT_PATH**   ppVidPnPresentPathInfo)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T i;

    if (ppVidPnPresentPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppVidPnPresentPathInfo = NULL;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnSourceId == VidPnSourceId &&
            VidPn->Paths[i].VidPnTargetId == VidPnTargetId)
        {
            *ppVidPnPresentPathInfo = &VidPn->Paths[i];
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
}

static NTSTATUS APIENTRY
VidPnTopology_AcquireFirstPathInfo(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _Out_ CONST D3DKMDT_VIDPN_PRESENT_PATH**   ppFirstVidPnPresentPathInfo)
{
    PDXGKP_VIDPN VidPn;

    if (ppFirstVidPnPresentPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppFirstVidPnPresentPathInfo = NULL;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (VidPn->NumPaths == 0)
        return STATUS_GRAPHICS_DATASET_IS_EMPTY;

    *ppFirstVidPnPresentPathInfo = &VidPn->Paths[0];
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTopology_AcquireNextPathInfo(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _In_  CONST D3DKMDT_VIDPN_PRESENT_PATH*    pVidPnPresentPathInfo,
    _Out_ CONST D3DKMDT_VIDPN_PRESENT_PATH**   ppNextVidPnPresentPathInfo)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T i;

    if (ppNextVidPnPresentPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNextVidPnPresentPathInfo = NULL;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL || pVidPnPresentPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Find current path by pointer. */
    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (&VidPn->Paths[i] == pVidPnPresentPathInfo)
        {
            if (i + 1 < VidPn->NumPaths)
            {
                *ppNextVidPnPresentPathInfo = &VidPn->Paths[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    /* Fallback: match by source+target IDs. */
    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnSourceId == pVidPnPresentPathInfo->VidPnSourceId &&
            VidPn->Paths[i].VidPnTargetId == pVidPnPresentPathInfo->VidPnTargetId)
        {
            if (i + 1 < VidPn->NumPaths)
            {
                *ppNextVidPnPresentPathInfo = &VidPn->Paths[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}

static NTSTATUS APIENTRY
VidPnTopology_UpdatePathSupportInfo(
    _In_ D3DKMDT_HVIDPNTOPOLOGY                hVidPnTopology,
    _In_ CONST D3DKMDT_VIDPN_PRESENT_PATH*     pVidPnPresentPathInfo)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T i;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL || pVidPnPresentPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Find the path and update its support info. */
    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnSourceId == pVidPnPresentPathInfo->VidPnSourceId &&
            VidPn->Paths[i].VidPnTargetId == pVidPnPresentPathInfo->VidPnTargetId)
        {
            VidPn->Paths[i].ContentTransformation = pVidPnPresentPathInfo->ContentTransformation;
            VidPn->Paths[i].VidPnTargetColorBasis = pVidPnPresentPathInfo->VidPnTargetColorBasis;
            VidPn->Paths[i].VidPnTargetColorCoeffDynamicRanges =
                pVidPnPresentPathInfo->VidPnTargetColorCoeffDynamicRanges;
            VidPn->Paths[i].Content = pVidPnPresentPathInfo->Content;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
}

static NTSTATUS APIENTRY
VidPnTopology_ReleasePathInfo(
    _In_ D3DKMDT_HVIDPNTOPOLOGY                hVidPnTopology,
    _In_ CONST D3DKMDT_VIDPN_PRESENT_PATH*     pVidPnPresentPathInfo)
{
    UNREFERENCED_PARAMETER(hVidPnTopology);
    UNREFERENCED_PARAMETER(pVidPnPresentPathInfo);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTopology_CreateNewPathInfo(
    _In_  D3DKMDT_HVIDPNTOPOLOGY               hVidPnTopology,
    _Out_ D3DKMDT_VIDPN_PRESENT_PATH**         ppNewVidPnPresentPathInfo)
{
    PDXGKP_VIDPN VidPn;

    if (ppNewVidPnPresentPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNewVidPnPresentPathInfo = NULL;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&VidPn->NewPath, sizeof(VidPn->NewPath));
    VidPn->NewPathValid = TRUE;
    *ppNewVidPnPresentPathInfo = &VidPn->NewPath;

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTopology_AddPath(
    _In_ D3DKMDT_HVIDPNTOPOLOGY                hVidPnTopology,
    _In_ D3DKMDT_VIDPN_PRESENT_PATH*           pVidPnPresentPath)
{
    PDXGKP_VIDPN VidPn;

    if (pVidPnPresentPath == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    if (VidPn->NumPaths >= DXGKP_MAX_PATHS)
    {
        DXGKRNL_WARN("VidPnTopology_AddPath: topology full (%Iu paths)\n",
                     VidPn->NumPaths);
        return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    }

    /* Validate source/target IDs. */
    if (pVidPnPresentPath->VidPnSourceId >= VidPn->NumSources ||
        DxgkpTargetIndex(VidPn, pVidPnPresentPath->VidPnTargetId) < 0)
    {
        DXGKRNL_WARN("VidPnTopology_AddPath: src=%u tgt=%u out of range\n",
                     pVidPnPresentPath->VidPnSourceId,
                     pVidPnPresentPath->VidPnTargetId);
        return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    }

    /* Check for duplicate target (each target can only appear once). */
    {
        SIZE_T i;
        for (i = 0; i < VidPn->NumPaths; i++)
        {
            if (VidPn->Paths[i].VidPnTargetId == pVidPnPresentPath->VidPnTargetId)
            {
                DXGKRNL_WARN("VidPnTopology_AddPath: target %u already in topology\n",
                             pVidPnPresentPath->VidPnTargetId);
                return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
            }
        }
    }

    RtlCopyMemory(&VidPn->Paths[VidPn->NumPaths], pVidPnPresentPath,
                   sizeof(D3DKMDT_VIDPN_PRESENT_PATH));
    VidPn->NumPaths++;
    VidPn->NewPathValid = FALSE;

    DXGKRNL_TRACE("VidPnTopology_AddPath: added path src=%u tgt=%u (now %Iu paths)\n",
                  pVidPnPresentPath->VidPnSourceId,
                  pVidPnPresentPath->VidPnTargetId,
                  VidPn->NumPaths);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTopology_RemovePath(
    _In_ D3DKMDT_HVIDPNTOPOLOGY                hVidPnTopology,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID         VidPnSourceId,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID         VidPnTargetId)
{
    PDXGKP_VIDPN VidPn;
    SIZE_T i;

    VidPn = DxgkpTopologyFromHandle(hVidPnTopology);
    if (VidPn == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < VidPn->NumPaths; i++)
    {
        if (VidPn->Paths[i].VidPnSourceId == VidPnSourceId &&
            VidPn->Paths[i].VidPnTargetId == VidPnTargetId)
        {
            /* Shift remaining paths down. */
            if (i + 1 < VidPn->NumPaths)
            {
                RtlMoveMemory(&VidPn->Paths[i], &VidPn->Paths[i + 1],
                               (VidPn->NumPaths - i - 1) * sizeof(D3DKMDT_VIDPN_PRESENT_PATH));
            }
            VidPn->NumPaths--;
            DXGKRNL_TRACE("VidPnTopology_RemovePath: removed src=%u tgt=%u (now %Iu paths)\n",
                          VidPnSourceId, VidPnTargetId, VidPn->NumPaths);
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
}

/* ========================================================================
 * Source mode set interface (DXGK_VIDPNSOURCEMODESET_INTERFACE)
 * ====================================================================== */

static NTSTATUS APIENTRY
VidPnSourceModeSet_GetNumModes(
    _In_  D3DKMDT_HVIDPNSOURCEMODESET           hVidPnSourceModeSet,
    _Out_ CONST SIZE_T*                         pNumModes)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;

    if (pNumModes == NULL)
        return STATUS_INVALID_PARAMETER;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    *(SIZE_T*)pNumModes = ModeSet->NumModes;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_AcquireFirstModeInfo(
    _In_  D3DKMDT_HVIDPNSOURCEMODESET                  hVidPnSourceModeSet,
    _Out_ CONST D3DKMDT_VIDPN_SOURCE_MODE**            ppFirstVidPnSourceModeInfo)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;

    if (ppFirstVidPnSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppFirstVidPnSourceModeInfo = NULL;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    if (ModeSet->NumModes == 0)
        return STATUS_GRAPHICS_DATASET_IS_EMPTY;

    *ppFirstVidPnSourceModeInfo = &ModeSet->Modes[0];
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_AcquireNextModeInfo(
    _In_  D3DKMDT_HVIDPNSOURCEMODESET                  hVidPnSourceModeSet,
    _In_  CONST D3DKMDT_VIDPN_SOURCE_MODE*             pVidPnSourceModeInfo,
    _Out_ CONST D3DKMDT_VIDPN_SOURCE_MODE**            ppNextVidPnSourceModeInfo)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;
    SIZE_T i;

    if (ppNextVidPnSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNextVidPnSourceModeInfo = NULL;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL || pVidPnSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Find by pointer first. */
    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (&ModeSet->Modes[i] == pVidPnSourceModeInfo)
        {
            if (i + 1 < ModeSet->NumModes)
            {
                *ppNextVidPnSourceModeInfo = &ModeSet->Modes[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    /* Fallback: match by ID. */
    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Id == pVidPnSourceModeInfo->Id)
        {
            if (i + 1 < ModeSet->NumModes)
            {
                *ppNextVidPnSourceModeInfo = &ModeSet->Modes[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_AcquirePinnedModeInfo(
    _In_  D3DKMDT_HVIDPNSOURCEMODESET                  hVidPnSourceModeSet,
    _Out_ CONST D3DKMDT_VIDPN_SOURCE_MODE**            ppPinnedVidPnSourceModeInfo)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;
    SIZE_T i;

    if (ppPinnedVidPnSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppPinnedVidPnSourceModeInfo = NULL;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Windows reports "nothing pinned" as the informational status
     * STATUS_GRAPHICS_MODE_NOT_PINNED with a NULL mode; miniports (AMD's
     * atikmdag) test for a non-zero status, not for NULL. */
    if (ModeSet->PinnedModeId == (UINT)-1)
        return STATUS_GRAPHICS_MODE_NOT_PINNED;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Id == ModeSet->PinnedModeId)
        {
            *ppPinnedVidPnSourceModeInfo = &ModeSet->Modes[i];
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_MODE_NOT_PINNED;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_ReleaseModeInfo(
    _In_ D3DKMDT_HVIDPNSOURCEMODESET                   hVidPnSourceModeSet,
    _In_ CONST D3DKMDT_VIDPN_SOURCE_MODE*              pVidPnSourceModeInfo)
{
    UNREFERENCED_PARAMETER(hVidPnSourceModeSet);
    UNREFERENCED_PARAMETER(pVidPnSourceModeInfo);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_CreateNewModeInfo(
    _In_  D3DKMDT_HVIDPNSOURCEMODESET                  hVidPnSourceModeSet,
    _Out_ D3DKMDT_VIDPN_SOURCE_MODE**                  ppNewVidPnSourceModeInfo)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;

    if (ppNewVidPnSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNewVidPnSourceModeInfo = NULL;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL || ModeSet->Owner == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&ModeSet->Owner->NewSourceMode, sizeof(D3DKMDT_VIDPN_SOURCE_MODE));
    ModeSet->Owner->NewSourceMode.Id = ModeSet->NextModeId;
    ModeSet->Owner->NewSourceModeValid = TRUE;

    *ppNewVidPnSourceModeInfo = &ModeSet->Owner->NewSourceMode;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_AddMode(
    _In_ D3DKMDT_HVIDPNSOURCEMODESET                   hVidPnSourceModeSet,
    _In_ D3DKMDT_VIDPN_SOURCE_MODE*                    pVidPnSourceModeInfo)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;
    D3DKMDT_VIDPN_SOURCE_MODE NewMode;
    SIZE_T i;

    if (pVidPnSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(&NewMode, pVidPnSourceModeInfo, sizeof(NewMode));
    DxgkpNormalizeSourceMode(&NewMode);

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (DxgkpAreEquivalentSourceModes(&ModeSet->Modes[i], &NewMode))
        {
            if (ModeSet->Owner)
                ModeSet->Owner->NewSourceModeValid = FALSE;
            return STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET;
        }
    }

    if (ModeSet->NumModes >= DXGKP_MAX_MODES)
        return STATUS_GRAPHICS_RESOURCES_NOT_RELATED;

    RtlCopyMemory(&ModeSet->Modes[ModeSet->NumModes], &NewMode, sizeof(NewMode));
    ModeSet->Modes[ModeSet->NumModes].Id = ModeSet->NextModeId;
    ModeSet->NextModeId++;
    ModeSet->NumModes++;

    if (ModeSet->Owner)
        ModeSet->Owner->NewSourceModeValid = FALSE;

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnSourceModeSet_PinMode(
    _In_ D3DKMDT_HVIDPNSOURCEMODESET                   hVidPnSourceModeSet,
    _In_ D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID          VidPnSourceModeId)
{
    PDXGKP_VIDPN_SOURCE_MODESET ModeSet;
    SIZE_T i;

    ModeSet = DxgkpSourceModeSetFromHandle(hVidPnSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Id == VidPnSourceModeId)
        {
            ModeSet->PinnedModeId = VidPnSourceModeId;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
}

/* ========================================================================
 * Target mode set interface (DXGK_VIDPNTARGETMODESET_INTERFACE)
 * ====================================================================== */

static NTSTATUS APIENTRY
VidPnTargetModeSet_GetNumModes(
    _In_  D3DKMDT_HVIDPNTARGETMODESET           hVidPnTargetModeSet,
    _Out_ CONST SIZE_T*                         pNumModes)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;

    if (pNumModes == NULL)
        return STATUS_INVALID_PARAMETER;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    *(SIZE_T*)pNumModes = ModeSet->NumModes;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_AcquireFirstModeInfo(
    _In_  D3DKMDT_HVIDPNTARGETMODESET                  hVidPnTargetModeSet,
    _Out_ CONST D3DKMDT_VIDPN_TARGET_MODE**            ppFirstVidPnTargetModeInfo)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;

    if (ppFirstVidPnTargetModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppFirstVidPnTargetModeInfo = NULL;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    if (ModeSet->NumModes == 0)
        return STATUS_GRAPHICS_DATASET_IS_EMPTY;

    *ppFirstVidPnTargetModeInfo = &ModeSet->Modes[0];
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_AcquireNextModeInfo(
    _In_  D3DKMDT_HVIDPNTARGETMODESET                  hVidPnTargetModeSet,
    _In_  CONST D3DKMDT_VIDPN_TARGET_MODE*             pVidPnTargetModeInfo,
    _Out_ CONST D3DKMDT_VIDPN_TARGET_MODE**            ppNextVidPnTargetModeInfo)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;
    SIZE_T i;

    if (ppNextVidPnTargetModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNextVidPnTargetModeInfo = NULL;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL || pVidPnTargetModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (&ModeSet->Modes[i] == pVidPnTargetModeInfo)
        {
            if (i + 1 < ModeSet->NumModes)
            {
                *ppNextVidPnTargetModeInfo = &ModeSet->Modes[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    /* Fallback: match by ID. */
    if ((ULONG_PTR)pVidPnTargetModeInfo >= 0xFFFF800000000000ULL)
    {
        for (i = 0; i < ModeSet->NumModes; i++)
        {
            if (ModeSet->Modes[i].Id == pVidPnTargetModeInfo->Id)
            {
                if (i + 1 < ModeSet->NumModes)
                {
                    *ppNextVidPnTargetModeInfo = &ModeSet->Modes[i + 1];
                    return STATUS_SUCCESS;
                }
                return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
            }
        }
    }

    return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_AcquirePinnedModeInfo(
    _In_  D3DKMDT_HVIDPNTARGETMODESET                  hVidPnTargetModeSet,
    _Out_ CONST D3DKMDT_VIDPN_TARGET_MODE**            ppPinnedVidPnTargetModeInfo)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;
    SIZE_T i;

    if (ppPinnedVidPnTargetModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppPinnedVidPnTargetModeInfo = NULL;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Windows reports "nothing pinned" as the informational status
     * STATUS_GRAPHICS_MODE_NOT_PINNED with a NULL mode; miniports (AMD's
     * atikmdag) test for a non-zero status, not for NULL. */
    if (ModeSet->PinnedModeId == (UINT)-1)
        return STATUS_GRAPHICS_MODE_NOT_PINNED;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Id == ModeSet->PinnedModeId)
        {
            *ppPinnedVidPnTargetModeInfo = &ModeSet->Modes[i];
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_MODE_NOT_PINNED;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_ReleaseModeInfo(
    _In_ D3DKMDT_HVIDPNTARGETMODESET                   hVidPnTargetModeSet,
    _In_ CONST D3DKMDT_VIDPN_TARGET_MODE*              pVidPnTargetModeInfo)
{
    UNREFERENCED_PARAMETER(hVidPnTargetModeSet);
    UNREFERENCED_PARAMETER(pVidPnTargetModeInfo);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_CreateNewModeInfo(
    _In_  D3DKMDT_HVIDPNTARGETMODESET                  hVidPnTargetModeSet,
    _Out_ D3DKMDT_VIDPN_TARGET_MODE**                  ppNewVidPnTargetModeInfo)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;

    if (ppNewVidPnTargetModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNewVidPnTargetModeInfo = NULL;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL || ModeSet->Owner == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&ModeSet->Owner->NewTargetMode, sizeof(D3DKMDT_VIDPN_TARGET_MODE));
    ModeSet->Owner->NewTargetMode.Id = ModeSet->NextModeId;
    ModeSet->Owner->NewTargetModeValid = TRUE;

    *ppNewVidPnTargetModeInfo = &ModeSet->Owner->NewTargetMode;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_AddMode(
    _In_ D3DKMDT_HVIDPNTARGETMODESET                   hVidPnTargetModeSet,
    _In_ D3DKMDT_VIDPN_TARGET_MODE*                    pVidPnTargetModeInfo)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;
    D3DKMDT_VIDPN_TARGET_MODE NewMode;
    SIZE_T i;

    if (pVidPnTargetModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(&NewMode, pVidPnTargetModeInfo, sizeof(NewMode));
    DxgkpNormalizeTargetMode(&NewMode);

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (DxgkpAreEquivalentTargetModes(&ModeSet->Modes[i], &NewMode))
        {
            if (ModeSet->Owner)
                ModeSet->Owner->NewTargetModeValid = FALSE;
            return STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET;
        }
    }

    if (ModeSet->NumModes >= DXGKP_MAX_MODES)
        return STATUS_GRAPHICS_RESOURCES_NOT_RELATED;

    RtlCopyMemory(&ModeSet->Modes[ModeSet->NumModes], &NewMode, sizeof(NewMode));
    ModeSet->Modes[ModeSet->NumModes].Id = ModeSet->NextModeId;
    ModeSet->NextModeId++;
    ModeSet->NumModes++;

    if (ModeSet->Owner)
        ModeSet->Owner->NewTargetModeValid = FALSE;

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
VidPnTargetModeSet_PinMode(
    _In_ D3DKMDT_HVIDPNTARGETMODESET                   hVidPnTargetModeSet,
    _In_ D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID          VidPnTargetModeId)
{
    PDXGKP_VIDPN_TARGET_MODESET ModeSet;
    SIZE_T i;

    ModeSet = DxgkpTargetModeSetFromHandle(hVidPnTargetModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Id == VidPnTargetModeId)
        {
            ModeSet->PinnedModeId = VidPnTargetModeId;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
}

/* ========================================================================
 * Monitor source mode set interface (DXGK_MONITORSOURCEMODESET_INTERFACE)
 * ====================================================================== */

static NTSTATUS APIENTRY
MonitorSourceModeSet_GetNumModes(
    _In_  D3DKMDT_HMONITORSOURCEMODESET              hMonitorSourceModeSet,
    _Out_ CONST SIZE_T*                              pNumModes)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;

    if (pNumModes == NULL)
        return STATUS_INVALID_PARAMETER;

    ModeSet = DxgkpMonitorModeSetFromHandle(hMonitorSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    *(SIZE_T*)pNumModes = ModeSet->NumModes;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
MonitorSourceModeSet_AcquirePreferredModeInfo(
    _In_  D3DKMDT_HMONITORSOURCEMODESET              hMonitorSourceModeSet,
    _Out_ CONST D3DKMDT_MONITOR_SOURCE_MODE**        ppFirstMonitorSourceModeInfo)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;
    SIZE_T i;

    if (ppFirstMonitorSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppFirstMonitorSourceModeInfo = NULL;

    ModeSet = DxgkpMonitorModeSetFromHandle(hMonitorSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Preference == D3DKMDT_MP_PREFERRED)
        {
            *ppFirstMonitorSourceModeInfo = &ModeSet->Modes[i];
            return STATUS_SUCCESS;
        }
    }

    if (ModeSet->NumModes > 0)
    {
        *ppFirstMonitorSourceModeInfo = &ModeSet->Modes[ModeSet->NumModes - 1];
        return STATUS_SUCCESS;
    }

    return STATUS_GRAPHICS_DATASET_IS_EMPTY;
}

static NTSTATUS APIENTRY
MonitorSourceModeSet_AcquireFirstModeInfo(
    _In_  D3DKMDT_HMONITORSOURCEMODESET              hMonitorSourceModeSet,
    _Out_ CONST D3DKMDT_MONITOR_SOURCE_MODE**        ppFirstMonitorSourceModeInfo)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;

    if (ppFirstMonitorSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppFirstMonitorSourceModeInfo = NULL;

    ModeSet = DxgkpMonitorModeSetFromHandle(hMonitorSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    if (ModeSet->NumModes == 0)
        return STATUS_GRAPHICS_DATASET_IS_EMPTY;

    *ppFirstMonitorSourceModeInfo = &ModeSet->Modes[0];
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
MonitorSourceModeSet_AcquireNextModeInfo(
    _In_  D3DKMDT_HMONITORSOURCEMODESET              hMonitorSourceModeSet,
    _In_  CONST D3DKMDT_MONITOR_SOURCE_MODE*         pMonitorSourceModeInfo,
    _Out_ CONST D3DKMDT_MONITOR_SOURCE_MODE**        ppNextMonitorSourceModeInfo)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;
    SIZE_T i;

    if (ppNextMonitorSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNextMonitorSourceModeInfo = NULL;

    ModeSet = DxgkpMonitorModeSetFromHandle(hMonitorSourceModeSet);
    if (ModeSet == NULL || pMonitorSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (&ModeSet->Modes[i] == pMonitorSourceModeInfo)
        {
            if (i + 1 < ModeSet->NumModes)
            {
                *ppNextMonitorSourceModeInfo = &ModeSet->Modes[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (ModeSet->Modes[i].Id == pMonitorSourceModeInfo->Id)
        {
            if (i + 1 < ModeSet->NumModes)
            {
                *ppNextMonitorSourceModeInfo = &ModeSet->Modes[i + 1];
                return STATUS_SUCCESS;
            }
            return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
        }
    }

    return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}

static NTSTATUS APIENTRY
MonitorSourceModeSet_CreateNewModeInfo(
    _In_  D3DKMDT_HMONITORSOURCEMODESET              hMonitorSourceModeSet,
    _Out_ D3DKMDT_MONITOR_SOURCE_MODE**              ppNewMonitorSourceModeInfo)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;

    if (ppNewMonitorSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    *ppNewMonitorSourceModeInfo = NULL;

    ModeSet = DxgkpMonitorModeSetFromHandle(hMonitorSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    {
        static D3DKMDT_MONITOR_SOURCE_MODE s_ScratchMonitorMode;
        RtlZeroMemory(&s_ScratchMonitorMode, sizeof(s_ScratchMonitorMode));
        s_ScratchMonitorMode.Id = ModeSet->NextModeId;
        *ppNewMonitorSourceModeInfo = &s_ScratchMonitorMode;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
MonitorSourceModeSet_AddMode(
    _In_ D3DKMDT_HMONITORSOURCEMODESET               hMonitorSourceModeSet,
    _In_ D3DKMDT_MONITOR_SOURCE_MODE*                pMonitorSourceModeInfo)
{
    PDXGKP_MONITOR_SOURCE_MODESET ModeSet;
    D3DKMDT_MONITOR_SOURCE_MODE NewMode;
    SIZE_T i;

    if (pMonitorSourceModeInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    ModeSet = DxgkpMonitorModeSetFromHandle(hMonitorSourceModeSet);
    if (ModeSet == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(&NewMode, pMonitorSourceModeInfo, sizeof(NewMode));
    DxgkpNormalizeMonitorMode(&NewMode);

    for (i = 0; i < ModeSet->NumModes; i++)
    {
        if (DxgkpAreEquivalentMonitorModes(&ModeSet->Modes[i], &NewMode))
            return STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET;
    }

    if (ModeSet->NumModes >= DXGKP_MAX_MODES)
        return STATUS_GRAPHICS_RESOURCES_NOT_RELATED;

    RtlCopyMemory(&ModeSet->Modes[ModeSet->NumModes], &NewMode, sizeof(NewMode));
    ModeSet->Modes[ModeSet->NumModes].Id = ModeSet->NextModeId;
    ModeSet->NextModeId++;
    ModeSet->NumModes++;

    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
MonitorSourceModeSet_ReleaseModeInfo(
    _In_ D3DKMDT_HMONITORSOURCEMODESET               hMonitorSourceModeSet,
    _In_ CONST D3DKMDT_MONITOR_SOURCE_MODE*          pMonitorSourceModeInfo)
{
    UNREFERENCED_PARAMETER(hMonitorSourceModeSet);
    UNREFERENCED_PARAMETER(pMonitorSourceModeInfo);
    return STATUS_SUCCESS;
}

/* ========================================================================
 * Monitor interface implementations
 * ====================================================================== */

static NTSTATUS APIENTRY
Monitor_AcquireMonitorSourceModeSet(
    _In_  HANDLE                                       hAdapter,
    _In_  D3DDDI_VIDEO_PRESENT_TARGET_ID               VideoPresentTargetId,
    _Out_ D3DKMDT_HMONITORSOURCEMODESET*               phMonitorSourceModeSet,
    _Out_ CONST DXGK_MONITORSOURCEMODESET_INTERFACE**  ppMonitorSourceModeSetInterface)
{
    LONG Index;
    PDXGKRNL_ADAPTER Adapter;
    PDXGKP_VIDPN     VidPn;

    if (phMonitorSourceModeSet == NULL || ppMonitorSourceModeSetInterface == NULL)
        return STATUS_INVALID_PARAMETER;

    *phMonitorSourceModeSet = NULL;
    *ppMonitorSourceModeSetInterface = NULL;

    Adapter = (PDXGKRNL_ADAPTER)hAdapter;
    if (Adapter == NULL)
        return STATUS_INVALID_PARAMETER;

    VidPn = (PDXGKP_VIDPN)Adapter->VidPn;
    if (VidPn == NULL || VidPn->Signature != DXGKP_VIDPN_SIGNATURE)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;

    Index = DxgkpTargetIndex(VidPn, VideoPresentTargetId);
    if (Index < 0 || VidPn->MonitorModeSets[Index] == NULL)
    {
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    }

    *phMonitorSourceModeSet = (D3DKMDT_HMONITORSOURCEMODESET)VidPn->MonitorModeSets[Index];
    *ppMonitorSourceModeSetInterface = &g_MonitorSourceModeSetInterface;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
Monitor_ReleaseMonitorSourceModeSet(
    _In_ HANDLE                                        hAdapter,
    _In_ D3DKMDT_HMONITORSOURCEMODESET                 hMonitorSourceModeSet)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(hMonitorSourceModeSet);
    return STATUS_SUCCESS;
}

/* ========================================================================
 * D3DKMT API implementations
 * ====================================================================== */

static VOID
DxgkpDestroySharedPrimary(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    PDXGKVMM_RESOURCE Resource;

    if (Adapter == NULL)
        return;

    if (Adapter->SharedPrimaryAllocationHandle != NULL)
    {
        /*
         * Display-only adapters point Adapter->ShadowFb at this allocation's
         * CPU VA. Drain the present worker and clear it before the allocation
         * (and its mapping) is freed, or delayed present work scans freed
         * memory and the UNMAP handler keeps a dangling pointer.
         */
        if (Adapter->MiniportContext != NULL &&
            Adapter->MiniportContext->IsDisplayOnlyDriver)
        {
            DxgkpStopPresentTimer(Adapter);
            Adapter->ShadowFb = NULL;
            Adapter->ShadowFbPitch = 0;
            Adapter->ShadowFbSize = 0;
        }

        DxgkVidMmDestroyAllocation(Adapter, Adapter->SharedPrimaryAllocationHandle);
        Adapter->SharedPrimaryAllocationHandle = NULL;
    }

    if (Adapter->SharedPrimaryResourceHandle != 0)
    {
        Resource = DxgkVidMmHandleToResource(Adapter->SharedPrimaryResourceHandle);
        if (Resource != NULL)
            DxgkpVidMmDestroyResourceWrapper(Adapter, Resource);
        Adapter->SharedPrimaryResourceHandle = 0;
    }

    Adapter->SharedPrimaryGlobalShareHandle = 0;
    Adapter->SharedPrimaryVidPnSourceId = 0;
    Adapter->SharedPrimaryWidth = 0;
    Adapter->SharedPrimaryHeight = 0;
    Adapter->SharedPrimaryFormat = 0;
    Adapter->SharedPrimaryIsGopBacked = FALSE;

    if (Adapter->SharedShadowAllocationHandle != NULL)
    {
        /*
         * Full-WDDM adapters reuse Adapter->ShadowFb as the live CPU VA for
         * the shadow allocation. Clear it before destroying the allocation so
         * delayed present work cannot present from freed backing memory.
         */
        if (!Adapter->MiniportContext->IsDisplayOnlyDriver)
        {
            DxgkpStopPresentTimer(Adapter);
            Adapter->ShadowFb = NULL;
            Adapter->ShadowFbPitch = 0;
            Adapter->ShadowFbSize = 0;
        }

        DxgkVidMmDestroyAllocation(Adapter, Adapter->SharedShadowAllocationHandle);
        Adapter->SharedShadowAllocationHandle = NULL;
    }

    if (Adapter->SharedShadowResourceHandle != 0)
    {
        Resource = DxgkVidMmHandleToResource(Adapter->SharedShadowResourceHandle);
        if (Resource != NULL)
            DxgkpVidMmDestroyResourceWrapper(Adapter, Resource);
        Adapter->SharedShadowResourceHandle = 0;
    }

    Adapter->SharedShadowGlobalShareHandle = 0;
    Adapter->SharedShadowWidth = 0;
    Adapter->SharedShadowHeight = 0;
    Adapter->SharedShadowPitch = 0;
    Adapter->SharedShadowFormat = 0;
}

static NTSTATUS
DxgkpEnsureSharedShadowSurface(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId)
{
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA QueryArgs;
    D3DKMDT_SHADOWSURFACEDATA SurfaceData;
    DXGK_ALLOCATIONINFO AllocInfo;
    DXGK_CREATEALLOCATIONFLAGS CreateFlags;
    HANDLE AllocationHandle = NULL;
    HANDLE MiniportResourceHandle = NULL;
    PDXGKVMM_ALLOCATION Allocation;
    PDXGKVMM_RESOURCE Resource;
    PVOID AllocationPrivateData = NULL;
    PVOID ResourcePrivateData = NULL;
    UINT AllocationPrivateDataSize = 0;
    UINT ResourcePrivateDataSize = 0;
    NTSTATUS Status;

    if (Adapter == NULL)
        return STATUS_INVALID_PARAMETER;

    if (Adapter->SharedShadowAllocationHandle != NULL &&
        Adapter->SharedShadowWidth == Adapter->CommittedWidth &&
        Adapter->SharedShadowHeight == Adapter->CommittedHeight)
    {
        return STATUS_SUCCESS;
    }

    if (DXGK_CB_FULL(Adapter, DxgkDdiGetStandardAllocationDriverData) == NULL)
        return STATUS_NOT_SUPPORTED;

    RtlZeroMemory(&SurfaceData, sizeof(SurfaceData));
    SurfaceData.Width = Adapter->CommittedWidth;
    SurfaceData.Height = Adapter->CommittedHeight;
    SurfaceData.Format = D3DDDIFMT_X8R8G8B8;
    SurfaceData.Pitch = Adapter->CommittedWidth * 4;

    RtlZeroMemory(&QueryArgs, sizeof(QueryArgs));
    QueryArgs.StandardAllocationType = DXGK_STDALLOCATION_SHADOWSURFACE;
    QueryArgs.pCreateShadowSurfaceData = &SurfaceData;

    Status = DXGK_CB_FULL(Adapter, DxgkDdiGetStandardAllocationDriverData)(
        Adapter->MiniportDeviceContext,
        &QueryArgs);
    if (!NT_SUCCESS(Status))
        return Status;

    AllocationPrivateDataSize = QueryArgs.AllocationPrivateDriverDataSize;
    ResourcePrivateDataSize = QueryArgs.ResourcePrivateDriverDataSize;

    if (AllocationPrivateDataSize != 0)
    {
        AllocationPrivateData = ExAllocatePoolWithTag(PagedPool,
                                                      AllocationPrivateDataSize,
                                                      TAG_DXGK_DISPLAY);
        if (AllocationPrivateData == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }
    }

    if (ResourcePrivateDataSize != 0)
    {
        ResourcePrivateData = ExAllocatePoolWithTag(PagedPool,
                                                    ResourcePrivateDataSize,
                                                    TAG_DXGK_DISPLAY);
        if (ResourcePrivateData == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }
    }

    QueryArgs.pAllocationPrivateDriverData = AllocationPrivateData;
    QueryArgs.AllocationPrivateDriverDataSize = AllocationPrivateDataSize;
    QueryArgs.pResourcePrivateDriverData = ResourcePrivateData;
    QueryArgs.ResourcePrivateDriverDataSize = ResourcePrivateDataSize;

    Status = DXGK_CB_FULL(Adapter, DxgkDdiGetStandardAllocationDriverData)(
        Adapter->MiniportDeviceContext,
        &QueryArgs);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    RtlZeroMemory(&AllocInfo, sizeof(AllocInfo));
    AllocInfo.pPrivateDriverData = AllocationPrivateData;
    AllocInfo.PrivateDriverDataSize = AllocationPrivateDataSize;
    AllocInfo.Size = max((SIZE_T)SurfaceData.Pitch * SurfaceData.Height,
                         (SIZE_T)SurfaceData.Width * SurfaceData.Height * 4);

    RtlZeroMemory(&CreateFlags, sizeof(CreateFlags));
    CreateFlags.Resource = 1;

    DXGKRNL_TRACE("DxgkpEnsureSharedShadowSurface: calling CreateAllocation "
                  "Pitch=%u PrivDataSize=%u ResPrivDataSize=%u\n",
                  SurfaceData.Pitch,
                  AllocationPrivateDataSize,
                  ResourcePrivateDataSize);

    Status = DxgkVidMmCreateAllocation(Adapter,
                                       NULL,
                                       &AllocInfo,
                                       ResourcePrivateData,
                                       ResourcePrivateDataSize,
                                       NULL,
                                       CreateFlags,
                                       &AllocationHandle,
                                       &MiniportResourceHandle);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Allocation = DxgkVidMmHandleToAllocation(AllocationHandle);
    if (Allocation == NULL)
    {
        Status = STATUS_INTERNAL_ERROR;
        goto Cleanup;
    }

    Resource = DxgkVidMmCreateResourceWrapper(NULL,
                                              MiniportResourceHandle,
                                              0,
                                              AllocationHandle,
                                              ResourcePrivateData,
                                              ResourcePrivateDataSize);
    if (Resource == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    Resource->AllocationCount = 1;
    Allocation->Resource = Resource;

    Status = DxgkVidMmEnsureAllocationApertureMapped(Allocation);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Adapter->SharedShadowResourceHandle = Resource->Handle;
    Adapter->SharedShadowGlobalShareHandle = Resource->GlobalShareHandle;
    Adapter->SharedShadowAllocationHandle = AllocationHandle;
    Adapter->SharedShadowWidth = SurfaceData.Width;
    Adapter->SharedShadowHeight = SurfaceData.Height;
    Adapter->SharedShadowPitch = SurfaceData.Pitch;
    Adapter->SharedShadowFormat = SurfaceData.Format;

    /*
     * For full WDDM adapters using the DOD present path:
     * Set ShadowFb to the shadow allocation's CPU VA so that the
     * present timer can copy CDD's draws to the display via
     * DxgkDdiPresentDisplayOnly.
     */
    if (!Adapter->MiniportContext->IsDisplayOnlyDriver)
    {
        PVOID ShadowVa = NULL;

        if (NT_SUCCESS(DxgkVidMmMapAllocationCpu(Allocation, &ShadowVa)) &&
            ShadowVa != NULL)
        {
            Adapter->ShadowFb = ShadowVa;
            Adapter->ShadowFbPitch = SurfaceData.Pitch;
            Adapter->ShadowFbSize = AllocInfo.Size;

            DXGKRNL_TRACE("DxgkpEnsureSharedShadowSurface: ShadowFb=%p "
                          "pitch=%u (%Iu bytes) for DOD present path\n",
                          ShadowVa, SurfaceData.Pitch, AllocInfo.Size);

            if (Adapter->VidPnCommitted)
                DxgkpStartPresentTimer(Adapter);
        }
    }

    DXGKRNL_TRACE("DxgkpEnsureSharedShadowSurface: created %ux%u pitch=%u "
                  "ResHandle=0x%X GlobalShare=0x%X AllocHandle=%p\n",
                  SurfaceData.Width,
                  SurfaceData.Height,
                  SurfaceData.Pitch,
                  Resource->Handle,
                  Resource->GlobalShareHandle,
                  AllocationHandle);

    Status = STATUS_SUCCESS;

Cleanup:
    if (!NT_SUCCESS(Status))
    {
        DXGKRNL_WARN("DxgkpEnsureSharedShadowSurface: FAILED status=0x%08lX\n",
                     Status);
        if (AllocationHandle != NULL)
            DxgkVidMmDestroyAllocation(Adapter, AllocationHandle);
        if (Adapter->SharedShadowResourceHandle != 0)
            Adapter->SharedShadowResourceHandle = 0;
        Adapter->SharedShadowGlobalShareHandle = 0;
        Adapter->SharedShadowAllocationHandle = NULL;
        Adapter->SharedShadowWidth = 0;
        Adapter->SharedShadowHeight = 0;
        Adapter->SharedShadowPitch = 0;
        Adapter->SharedShadowFormat = 0;
    }

    if (AllocationPrivateData != NULL)
        ExFreePoolWithTag(AllocationPrivateData, TAG_DXGK_DISPLAY);
    if (ResourcePrivateData != NULL)
        ExFreePoolWithTag(ResourcePrivateData, TAG_DXGK_DISPLAY);

    UNREFERENCED_PARAMETER(VidPnSourceId);
    return Status;
}

static NTSTATUS
DxgkpEnsureSharedPrimary(
    _In_ PDXGKRNL_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId)
{
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA QueryArgs;
    D3DKMDT_SHAREDPRIMARYSURFACEDATA SurfaceData;
    DXGK_ALLOCATIONINFO AllocInfo;
    DXGK_CREATEALLOCATIONFLAGS CreateFlags;
    HANDLE AllocationHandle = NULL;
    HANDLE MiniportResourceHandle = NULL;
    PDXGKVMM_ALLOCATION Allocation;
    PDXGKVMM_RESOURCE Resource;
    PVOID AllocationPrivateData = NULL;
    PVOID ResourcePrivateData = NULL;
    UINT AllocationPrivateDataSize = 0;
    UINT ResourcePrivateDataSize = 0;
    NTSTATUS Status;

    if (Adapter == NULL)
        return STATUS_INVALID_PARAMETER;

    DXGKRNL_TRACE("DxgkpEnsureSharedPrimary: Adapter=%p Committed=%ux%u "
                  "ExistingAlloc=%p VidPnSourceId=%u\n",
                  Adapter,
                  Adapter->CommittedWidth, Adapter->CommittedHeight,
                  Adapter->SharedPrimaryAllocationHandle,
                  VidPnSourceId);

    if (Adapter->CommittedWidth == 0 || Adapter->CommittedHeight == 0)
    {
        Status = DxgkDisplayCommitVidPn(Adapter);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    if (Adapter->SharedPrimaryAllocationHandle != NULL &&
        Adapter->SharedPrimaryWidth == Adapter->CommittedWidth &&
        Adapter->SharedPrimaryHeight == Adapter->CommittedHeight &&
        Adapter->SharedPrimaryVidPnSourceId == VidPnSourceId)
    {
        return STATUS_SUCCESS;
    }

    DxgkpDestroySharedPrimary(Adapter);

    if (DXGK_CB_FULL(Adapter, DxgkDdiGetStandardAllocationDriverData) == NULL)
        return STATUS_NOT_SUPPORTED;

    RtlZeroMemory(&SurfaceData, sizeof(SurfaceData));
    SurfaceData.Width = Adapter->CommittedWidth;
    SurfaceData.Height = Adapter->CommittedHeight;
    SurfaceData.Format = D3DDDIFMT_X8R8G8B8;
    SurfaceData.RefreshRate.Numerator = 60;
    SurfaceData.RefreshRate.Denominator = 1;
    SurfaceData.VidPnSourceId = VidPnSourceId;

    RtlZeroMemory(&QueryArgs, sizeof(QueryArgs));
    QueryArgs.StandardAllocationType = DXGK_STDALLOCATION_SHAREDPRIMARYSURFACE;
    QueryArgs.pCreateSharedPrimarySurfaceData = &SurfaceData;

    Status = DXGK_CB_FULL(Adapter, DxgkDdiGetStandardAllocationDriverData)(
        Adapter->MiniportDeviceContext,
        &QueryArgs);
    if (!NT_SUCCESS(Status))
        return Status;

    AllocationPrivateDataSize = QueryArgs.AllocationPrivateDriverDataSize;
    ResourcePrivateDataSize = QueryArgs.ResourcePrivateDriverDataSize;

    if (AllocationPrivateDataSize != 0)
    {
        AllocationPrivateData = ExAllocatePoolWithTag(PagedPool,
                                                      AllocationPrivateDataSize,
                                                      TAG_DXGK_DISPLAY);
        if (AllocationPrivateData == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }
    }

    if (ResourcePrivateDataSize != 0)
    {
        ResourcePrivateData = ExAllocatePoolWithTag(PagedPool,
                                                    ResourcePrivateDataSize,
                                                    TAG_DXGK_DISPLAY);
        if (ResourcePrivateData == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }
    }

    QueryArgs.pAllocationPrivateDriverData = AllocationPrivateData;
    QueryArgs.AllocationPrivateDriverDataSize = AllocationPrivateDataSize;
    QueryArgs.pResourcePrivateDriverData = ResourcePrivateData;
    QueryArgs.ResourcePrivateDriverDataSize = ResourcePrivateDataSize;

    Status = DXGK_CB_FULL(Adapter, DxgkDdiGetStandardAllocationDriverData)(
        Adapter->MiniportDeviceContext,
        &QueryArgs);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    RtlZeroMemory(&AllocInfo, sizeof(AllocInfo));
    AllocInfo.pPrivateDriverData = AllocationPrivateData;
    AllocInfo.PrivateDriverDataSize = AllocationPrivateDataSize;
    /* Set the allocation size from the surface dimensions.
     * The shared primary is always 32bpp XRGB. */
    AllocInfo.Size = (SIZE_T)SurfaceData.Width * SurfaceData.Height * 4;

    RtlZeroMemory(&CreateFlags, sizeof(CreateFlags));
    CreateFlags.Resource = 1;

    DXGKRNL_TRACE("DxgkpEnsureSharedPrimary: calling CreateAllocation "
                  "PrivDataSize=%u ResPrivDataSize=%u\n",
                  AllocationPrivateDataSize, ResourcePrivateDataSize);

    Status = DxgkVidMmCreateAllocation(Adapter,
                                       NULL,
                                       &AllocInfo,
                                       ResourcePrivateData,
                                       ResourcePrivateDataSize,
                                       NULL,
                                       CreateFlags,
                                       &AllocationHandle,
                                       &MiniportResourceHandle);
    if (!NT_SUCCESS(Status))
    {
        DXGKRNL_WARN("DxgkpEnsureSharedPrimary: CreateAllocation failed 0x%08lX\n",
                     Status);
        goto Cleanup;
    }

    Allocation = DxgkVidMmHandleToAllocation(AllocationHandle);
    if (Allocation == NULL)
    {
        Status = STATUS_INTERNAL_ERROR;
        goto Cleanup;
    }

    Resource = DxgkVidMmCreateResourceWrapper(NULL,
                                              MiniportResourceHandle,
                                              0,
                                              AllocationHandle,
                                              ResourcePrivateData,
                                              ResourcePrivateDataSize);
    if (Resource == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    Resource->AllocationCount = 1;
    Allocation->Resource = Resource;

    if (Adapter->MiniportContext->IsDisplayOnlyDriver)
    {
        PVOID CpuVa = NULL;

        if (NT_SUCCESS(DxgkVidMmMapAllocationCpu(Allocation, &CpuVa)) && CpuVa)
        {
            Adapter->ShadowFb = CpuVa;
            Adapter->ShadowFbPitch = SurfaceData.Width * 4;
            Adapter->ShadowFbSize = AllocInfo.Size;
            DXGKRNL_TRACE("DxgkpEnsureSharedPrimary: ShadowFb set to %p "
                          "pitch=%u (%Iu bytes)\n",
                          CpuVa, SurfaceData.Width * 4, AllocInfo.Size);

            if (Adapter->VidPnCommitted)
                DxgkpStartPresentTimer(Adapter);
        }
    }

    Adapter->SharedPrimaryResourceHandle = Resource->Handle;
    Adapter->SharedPrimaryGlobalShareHandle = Resource->GlobalShareHandle;
    Adapter->SharedPrimaryAllocationHandle = AllocationHandle;
    Adapter->SharedPrimaryVidPnSourceId = VidPnSourceId;
    Adapter->SharedPrimaryWidth = SurfaceData.Width;
    Adapter->SharedPrimaryHeight = SurfaceData.Height;
    Adapter->SharedPrimaryFormat = SurfaceData.Format;
    Adapter->SharedPrimaryIsGopBacked = FALSE;

    /*
     * Attach system memory backing to the GPU resource via aperture mapping.
     * This triggers BuildPagingBuffer(MAP_APERTURE_SEGMENT) → miniport's
     * MapApertureSegment → AttachBacking → GPU can read the pages.
     */
    Status = DxgkVidMmEnsureAllocationApertureMapped(Allocation);
    if (!NT_SUCCESS(Status))
    {
        DXGKRNL_WARN("DxgkpEnsureSharedPrimary: aperture map failed 0x%08lX\n",
                     Status);
        goto Cleanup;
    }

    /*
     * Shared-primary creation only prepares the backing allocation.
     * Full-WDDM scanout programming still happens in DxgkSetDisplayMode
     * and via the present/retire refresh path.
     */

    DXGKRNL_TRACE("DxgkpEnsureSharedPrimary: created %ux%u "
                  "ResHandle=0x%X GlobalShare=0x%X AllocHandle=%p\n",
                  SurfaceData.Width, SurfaceData.Height,
                  Resource->Handle, Resource->GlobalShareHandle,
                  AllocationHandle);

    Status = STATUS_SUCCESS;

Cleanup:
    if (!NT_SUCCESS(Status))
    {
        DXGKRNL_WARN("DxgkpEnsureSharedPrimary: FAILED status=0x%08lX\n", Status);
        DxgkpDestroySharedPrimary(Adapter);
    }

    if (AllocationPrivateData != NULL)
        ExFreePoolWithTag(AllocationPrivateData, TAG_DXGK_DISPLAY);
    if (ResourcePrivateData != NULL)
        ExFreePoolWithTag(ResourcePrivateData, TAG_DXGK_DISPLAY);

    return Status;
}

VOID
DxgkDestroySharedPrimary(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    DxgkpDestroySharedPrimary(Adapter);
}

NTSTATUS
NTAPI
DxgkSetDisplayMode(
    _In_ D3DKMT_SETDISPLAYMODE *pSetDisplayMode)
{
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE  Device;
    PDXGKP_VIDPN     VidPn;
    PDXGKVMM_ALLOCATION Allocation;
    DXGKARG_SETVIDPNSOURCEADDRESS SetSourceAddress;
    LARGE_INTEGER PrimaryAddress;
    NTSTATUS Status;

    PAGED_CODE();

    if (pSetDisplayMode == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Look up the device to get the adapter. */
    Device = DxgkLookupDeviceByHandle(pSetDisplayMode->hDevice, &Adapter);
    if (Device == NULL || Adapter == NULL)
    {
        DXGKRNL_WARN("DxgkSetDisplayMode: invalid device handle 0x%X\n",
                     pSetDisplayMode->hDevice);
        return STATUS_INVALID_HANDLE;
    }

    VidPn = (PDXGKP_VIDPN)Adapter->VidPn;
    if (VidPn == NULL || VidPn->Signature != DXGKP_VIDPN_SIGNATURE)
    {
        DXGKRNL_WARN("DxgkSetDisplayMode: no VidPN on adapter\n");
        return STATUS_UNSUCCESSFUL;
    }

    Allocation = DxgkVidMmHandleToAllocation((HANDLE)(ULONG_PTR)pSetDisplayMode->hPrimaryAllocation);
    if (Allocation == NULL || Allocation->Adapter != Adapter)
        return STATUS_INVALID_HANDLE;

    Status = DxgkpEnsureSharedPrimary(Adapter, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = DxgkVidMmEnsureAllocationApertureMapped(Allocation);
    if (!NT_SUCCESS(Status))
        return Status;

    if (DXGK_CB_FULL(Adapter, DxgkDdiSetVidPnSourceAddress) == NULL)
        return STATUS_NOT_SUPPORTED;

    PrimaryAddress = DxgkVidMmGetAllocationPrimaryAddress(Allocation);

    RtlZeroMemory(&SetSourceAddress, sizeof(SetSourceAddress));
    SetSourceAddress.VidPnSourceId = 0;
    SetSourceAddress.hAllocation = Allocation->MiniportHandle;
    SetSourceAddress.PrimaryAddress = PrimaryAddress;
    SetSourceAddress.PrimarySegment = Allocation->SegmentId;
    SetSourceAddress.Flags.ModeChange = 1;

    DXGKRNL_TRACE("DxgkSetDisplayMode: device=0x%X alloc=0x%X seg=%u addr=0x%I64x\n",
                  pSetDisplayMode->hDevice,
                  pSetDisplayMode->hPrimaryAllocation,
                  Allocation->SegmentId,
                  PrimaryAddress.QuadPart);

    Status = DXGK_CB_FULL(Adapter, DxgkDdiSetVidPnSourceAddress)(
        Adapter->MiniportDeviceContext,
        &SetSourceAddress);
    if (!NT_SUCCESS(Status))
        return Status;

    if (DXGK_CB(Adapter, DxgkDdiSetVidPnSourceVisibility) != NULL)
    {
        DXGKARG_SETVIDPNSOURCEVISIBILITY Visibility;
        Visibility.VidPnSourceId = 0;
        Visibility.Visible = TRUE;
        DXGK_CB(Adapter, DxgkDdiSetVidPnSourceVisibility)(
            Adapter->MiniportDeviceContext,
            &Visibility);
    }

    return STATUS_SUCCESS;
}

/*
 * DxgkEnsureBootPrimary
 *
 * Creates (or revalidates) the shared primary for VidPN source 0 of a full
 * WDDM miniport at the committed mode, through the miniport
 * (GetStandardAllocationDriverData + CreateAllocation), and returns its
 * VidMm allocation.  The miniport chooses the layout: AMD makes it 1D-tiled
 * (GRPH_CONTROL ARRAY_MODE=2), so only the GPU may write it.
 */
NTSTATUS
DxgkEnsureBootPrimary(
    _In_  PDXGKRNL_ADAPTER     Adapter,
    _Out_ PDXGKVMM_ALLOCATION *OutAllocation)
{
    PDXGKVMM_ALLOCATION Allocation;
    NTSTATUS Status;

    PAGED_CODE();

    *OutAllocation = NULL;

    Status = DxgkpEnsureSharedPrimary(Adapter, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    Allocation = DxgkVidMmHandleToAllocation(Adapter->SharedPrimaryAllocationHandle);
    if (Allocation == NULL)
        return STATUS_INTERNAL_ERROR;

    *OutAllocation = Allocation;
    return STATUS_SUCCESS;
}

/*
 * DxgkScanoutBootPrimary
 *
 * Points VidPN source 0 at the shared primary with
 * SetVidPnSourceAddress(ModeChange), as Windows does before the first
 * frame.  The caller must already have filled the primary on the GPU
 * (kmpresent.c): the miniport scans it out from now on, and the CPU never
 * writes it (it may be tiled).
 */
NTSTATUS
DxgkScanoutBootPrimary(
    _In_ PDXGKRNL_ADAPTER Adapter)
{
    DXGKARG_SETVIDPNSOURCEADDRESS SetSourceAddress;
    PDXGKVMM_ALLOCATION Allocation;
    LARGE_INTEGER PrimaryAddress;
    NTSTATUS Status;

    PAGED_CODE();

    if (DXGK_CB_FULL(Adapter, DxgkDdiSetVidPnSourceAddress) == NULL)
        return STATUS_NOT_SUPPORTED;

    Allocation = DxgkVidMmHandleToAllocation(Adapter->SharedPrimaryAllocationHandle);
    if (Allocation == NULL || !Allocation->Resident)
        return STATUS_INVALID_DEVICE_STATE;

    PrimaryAddress = DxgkVidMmGetAllocationPrimaryAddress(Allocation);

    RtlZeroMemory(&SetSourceAddress, sizeof(SetSourceAddress));
    SetSourceAddress.VidPnSourceId  = 0;
    SetSourceAddress.hAllocation    = Allocation->MiniportHandle;
    SetSourceAddress.PrimaryAddress = PrimaryAddress;
    SetSourceAddress.PrimarySegment = Allocation->SegmentId;
    SetSourceAddress.Flags.ModeChange = 1;

    Status = DXGK_CB_FULL(Adapter, DxgkDdiSetVidPnSourceAddress)(
        Adapter->MiniportDeviceContext,
        &SetSourceAddress);

    DXGKRNL_WARN("DxgkScanoutBootPrimary: %ux%u seg=%u addr=0x%I64x "
                 "-> SetVidPnSourceAddress 0x%08lX\n",
                 Adapter->SharedPrimaryWidth, Adapter->SharedPrimaryHeight,
                 Allocation->SegmentId, PrimaryAddress.QuadPart, Status);
    return Status;
}

NTSTATUS
NTAPI
DxgkGetSharedPrimaryHandle(
    _Inout_ D3DKMT_GETSHAREDPRIMARYHANDLE *pGetSharedPrimaryHandle)
{
    PDXGKRNL_ADAPTER Adapter;
    NTSTATUS Status;

    PAGED_CODE();

    if (pGetSharedPrimaryHandle == NULL)
        return STATUS_INVALID_PARAMETER;

    DXGKRNL_TRACE("DxgkGetSharedPrimaryHandle: hAdapter=0x%X VidPnSourceId=%u\n",
                  pGetSharedPrimaryHandle->hAdapter,
                  pGetSharedPrimaryHandle->VidPnSourceId);

    Adapter = DxgkLookupAdapterByHandle(pGetSharedPrimaryHandle->hAdapter);
    if (Adapter == NULL)
    {
        DXGKRNL_WARN("DxgkGetSharedPrimaryHandle: invalid adapter handle 0x%X\n",
                     pGetSharedPrimaryHandle->hAdapter);
        return STATUS_INVALID_HANDLE;
    }

    Status = DxgkpEnsureSharedPrimary(Adapter, pGetSharedPrimaryHandle->VidPnSourceId);
    if (!NT_SUCCESS(Status))
        return Status;

    pGetSharedPrimaryHandle->hSharedPrimary = Adapter->SharedPrimaryGlobalShareHandle;

    DXGKRNL_TRACE("DxgkGetSharedPrimaryHandle: returning h=0x%X "
                  "(AllocHandle=%p ResHandle=0x%X Width=%u Height=%u)\n",
                  Adapter->SharedPrimaryGlobalShareHandle,
                  Adapter->SharedPrimaryAllocationHandle,
                  Adapter->SharedPrimaryResourceHandle,
                  Adapter->SharedPrimaryWidth,
                  Adapter->SharedPrimaryHeight);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DxgkGetShadowSurface(
    _Inout_ DXGKMT_GETSHADOWSURFACE *pGetShadowSurface)
{
    PDXGKRNL_ADAPTER Adapter;
    NTSTATUS Status;

    PAGED_CODE();

    if (pGetShadowSurface == NULL)
        return STATUS_INVALID_PARAMETER;

    Adapter = DxgkLookupAdapterByHandle(pGetShadowSurface->hAdapter);
    if (Adapter == NULL)
        return STATUS_INVALID_HANDLE;

    Status = DxgkpEnsureSharedPrimary(Adapter, pGetShadowSurface->VidPnSourceId);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = DxgkpEnsureSharedShadowSurface(Adapter, pGetShadowSurface->VidPnSourceId);
    if (!NT_SUCCESS(Status))
        return Status;

    pGetShadowSurface->hShadowSurface = Adapter->SharedShadowGlobalShareHandle;
    pGetShadowSurface->Width = Adapter->SharedShadowWidth;
    pGetShadowSurface->Height = Adapter->SharedShadowHeight;
    pGetShadowSurface->Pitch = Adapter->SharedShadowPitch;
    pGetShadowSurface->Format = Adapter->SharedShadowFormat;

    DXGKRNL_TRACE("DxgkGetShadowSurface: returning h=0x%X "
                  "(AllocHandle=%p ResHandle=0x%X Width=%u Height=%u Pitch=%u)\n",
                  Adapter->SharedShadowGlobalShareHandle,
                  Adapter->SharedShadowAllocationHandle,
                  Adapter->SharedShadowResourceHandle,
                  Adapter->SharedShadowWidth,
                  Adapter->SharedShadowHeight,
                  Adapter->SharedShadowPitch);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DxgkQueryResourceInfo(
    _Inout_ D3DKMT_QUERYRESOURCEINFO *pQueryResourceInfo)
{
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Device;
    PDXGKVMM_SHARED_RESOURCE Shared;
    NTSTATUS Status;

    PAGED_CODE();

    if (pQueryResourceInfo == NULL)
        return STATUS_INVALID_PARAMETER;

    Device = DxgkLookupDeviceByHandle(pQueryResourceInfo->hDevice, &Adapter);
    if (Device == NULL || Adapter == NULL)
        return STATUS_INVALID_HANDLE;

    Status = DxgkVidMmCaptureSharedResource(Adapter, pQueryResourceInfo->hGlobalShare, &Shared);
    if (!NT_SUCCESS(Status))
        return Status;

    pQueryResourceInfo->PrivateRuntimeDataSize = 0;
    pQueryResourceInfo->TotalPrivateDriverDataSize = Shared->TotalPrivateDriverDataSize;
    pQueryResourceInfo->ResourcePrivateDriverDataSize = Shared->ResourcePrivateDriverDataSize;
    pQueryResourceInfo->NumAllocations = Shared->NumAllocations;

    DxgkVidMmFreeSharedResource(Shared);
    return STATUS_SUCCESS;
}

/* Gives the caller the description of one allocation */
static NTSTATUS
DxgkpReturnOpenAllocationInfo(
    _In_ CONST D3DKMT_OPENRESOURCE *pOpenResource,
    _In_ BOOLEAN Version2,
    _In_ UINT Index,
    _In_ D3DKMT_HANDLE hAllocation,
    _In_opt_ PVOID pPrivateDriverData,
    _In_ UINT PrivateDriverDataSize)
{
    if (Version2)
    {
        D3DDDI_OPENALLOCATIONINFO2 OpenInfo2;

        RtlZeroMemory(&OpenInfo2, sizeof(OpenInfo2));
        OpenInfo2.hAllocation = hAllocation;
        OpenInfo2.pPrivateDriverData = pPrivateDriverData;
        OpenInfo2.PrivateDriverDataSize = PrivateDriverDataSize;
        return DxgkCopyToCaller(&pOpenResource->pOpenAllocationInfo2[Index],
                                &OpenInfo2, 1, sizeof(OpenInfo2));
    }
    else
    {
        D3DDDI_OPENALLOCATIONINFO OpenInfo;

        RtlZeroMemory(&OpenInfo, sizeof(OpenInfo));
        OpenInfo.hAllocation = hAllocation;
        OpenInfo.pPrivateDriverData = pPrivateDriverData;
        OpenInfo.PrivateDriverDataSize = PrivateDriverDataSize;
        return DxgkCopyToCaller(&pOpenResource->pOpenAllocationInfo[Index],
                                &OpenInfo, 1, sizeof(OpenInfo));
    }
}

static NTSTATUS
DxgkpOpenResource(
    _Inout_ D3DKMT_OPENRESOURCE *pOpenResource,
    _In_ BOOLEAN Version2)
{
    PDXGKRNL_ADAPTER Adapter;
    PDXGKRNL_DEVICE Device;
    PDXGKVMM_SHARED_RESOURCE Shared;
    NTSTATUS Status;
    UINT i, Offset;

    PAGED_CODE();

    if (pOpenResource == NULL)
        return STATUS_INVALID_PARAMETER;

    Device = DxgkLookupDeviceByHandle(pOpenResource->hDevice, &Adapter);
    if (Device == NULL || Adapter == NULL)
        return STATUS_INVALID_HANDLE;

    Status = DxgkVidMmCaptureSharedResource(Adapter, pOpenResource->hGlobalShare, &Shared);
    if (!NT_SUCCESS(Status))
        return Status;

    if (pOpenResource->NumAllocations < Shared->NumAllocations ||
        pOpenResource->pOpenAllocationInfo == NULL)
    {
        pOpenResource->NumAllocations = Shared->NumAllocations;
        Status = STATUS_BUFFER_TOO_SMALL;
        goto Cleanup;
    }

    if (Shared->ResourcePrivateDriverDataSize != 0)
    {
        if (pOpenResource->pResourcePrivateDriverData == NULL ||
            pOpenResource->ResourcePrivateDriverDataSize < Shared->ResourcePrivateDriverDataSize)
        {
            pOpenResource->ResourcePrivateDriverDataSize = Shared->ResourcePrivateDriverDataSize;
            Status = STATUS_BUFFER_TOO_SMALL;
            goto Cleanup;
        }

        Status = DxgkCopyToCaller(pOpenResource->pResourcePrivateDriverData,
                                  Shared->ResourcePrivateDriverData,
                                  Shared->ResourcePrivateDriverDataSize,
                                  1);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }

    if (Shared->TotalPrivateDriverDataSize != 0)
    {
        if (pOpenResource->pTotalPrivateDriverDataBuffer == NULL ||
            pOpenResource->TotalPrivateDriverDataBufferSize < Shared->TotalPrivateDriverDataSize)
        {
            pOpenResource->TotalPrivateDriverDataBufferSize = Shared->TotalPrivateDriverDataSize;
            Status = STATUS_BUFFER_TOO_SMALL;
            goto Cleanup;
        }

        Status = DxgkCopyToCaller(pOpenResource->pTotalPrivateDriverDataBuffer,
                                  Shared->TotalPrivateDriverData,
                                  Shared->TotalPrivateDriverDataSize,
                                  1);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
    }

    /* Each allocation has its part of the buffer */
    for (i = 0, Offset = 0; i < Shared->NumAllocations; i++)
    {
        UINT Size = Shared->Allocations[i].PrivateDriverDataSize;

        Status = DxgkpReturnOpenAllocationInfo(
                     pOpenResource,
                     Version2,
                     i,
                     Shared->Allocations[i].Handle,
                     Size ? (PUCHAR)pOpenResource->pTotalPrivateDriverDataBuffer + Offset : NULL,
                     Size);
        if (!NT_SUCCESS(Status))
            goto Cleanup;
        Offset += Size;
    }

    pOpenResource->NumAllocations = Shared->NumAllocations;
    pOpenResource->hResource = Shared->Handle;
    pOpenResource->PrivateRuntimeDataSize = 0;
    pOpenResource->ResourcePrivateDriverDataSize = Shared->ResourcePrivateDriverDataSize;
    pOpenResource->TotalPrivateDriverDataBufferSize = Shared->TotalPrivateDriverDataSize;

Cleanup:
    DxgkVidMmFreeSharedResource(Shared);
    return Status;
}

NTSTATUS
NTAPI
DxgkOpenResource(
    _Inout_ D3DKMT_OPENRESOURCE *pOpenResource)
{
    PAGED_CODE();

    return DxgkpOpenResource(pOpenResource, FALSE);
}

/* The same with an array of D3DDDI_OPENALLOCATIONINFO2 */
NTSTATUS
NTAPI
DxgkOpenResource2(
    _Inout_ D3DKMT_OPENRESOURCE *pOpenResource)
{
    PAGED_CODE();

    return DxgkpOpenResource(pOpenResource, TRUE);
}

typedef struct _DXGKP_DEFAULT_DISPLAY_MODE
{
    UINT Width;
    UINT Height;
} DXGKP_DEFAULT_DISPLAY_MODE;

static const DXGKP_DEFAULT_DISPLAY_MODE DxgkpDefaultDisplayModes[] =
{
    { 800, 600 },
    { 1024, 768 },
    { 1280, 720 },
    { 1280, 768 },
    { 1920, 1080 }
};

static VOID
DxgkpInitializeDisplayMode(
    _Out_ D3DKMT_DISPLAYMODE *Mode,
    _In_ UINT Width,
    _In_ UINT Height)
{
    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Width = Width;
    Mode->Height = Height;
    Mode->Format = D3DDDIFMT_X8R8G8B8;
    Mode->IntegerRefreshRate = 60;
    Mode->RefreshRate.Numerator = 60000;
    Mode->RefreshRate.Denominator = 1000;
    Mode->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Mode->DisplayOrientation = D3DDDI_ROTATION_IDENTITY;
    Mode->DisplayFixedOutput = 0;
}

static NTSTATUS
DxgkpReturnDefaultDisplayModeList(
    _Inout_ D3DKMT_GETDISPLAYMODELIST *pGetDisplayModeList)
{
    D3DKMT_DISPLAYMODE Mode;
    NTSTATUS Status;
    UINT i;

    if (pGetDisplayModeList->pModeList == NULL ||
        pGetDisplayModeList->ModeCount == 0)
    {
        pGetDisplayModeList->ModeCount =
            RTL_NUMBER_OF(DxgkpDefaultDisplayModes);
        return STATUS_SUCCESS;
    }

    if (pGetDisplayModeList->ModeCount <
        RTL_NUMBER_OF(DxgkpDefaultDisplayModes))
    {
        pGetDisplayModeList->ModeCount =
            RTL_NUMBER_OF(DxgkpDefaultDisplayModes);
        return STATUS_BUFFER_TOO_SMALL;
    }

    for (i = 0; i < RTL_NUMBER_OF(DxgkpDefaultDisplayModes); i++)
    {
        DxgkpInitializeDisplayMode(&Mode,
                                   DxgkpDefaultDisplayModes[i].Width,
                                   DxgkpDefaultDisplayModes[i].Height);
        Status = DxgkCopyToCaller(&pGetDisplayModeList->pModeList[i],
                                  &Mode, 1, sizeof(Mode));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    pGetDisplayModeList->ModeCount =
        RTL_NUMBER_OF(DxgkpDefaultDisplayModes);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DxgkGetDisplayModeList(
    _Inout_ D3DKMT_GETDISPLAYMODELIST *pGetDisplayModeList)
{
    PDXGKRNL_ADAPTER    Adapter;
    PDXGKP_VIDPN        VidPn;
    PDXGKP_VIDPN_SOURCE_MODESET SrcSet;
    UINT                NumModes, i;
    D3DKMT_DISPLAYMODE  Mode;
    NTSTATUS            Status;

    PAGED_CODE();

    if (pGetDisplayModeList == NULL)
        return STATUS_INVALID_PARAMETER;

    Adapter = DxgkLookupAdapterByHandle(pGetDisplayModeList->hAdapter);
    if (Adapter == NULL)
        return STATUS_INVALID_HANDLE;

    if (pGetDisplayModeList->VidPnSourceId >= Adapter->NumberOfVideoPresentSources)
        return STATUS_INVALID_PARAMETER;

    if (Adapter->CommittedWidth != 0 && Adapter->CommittedHeight != 0)
        return DxgkpReturnDefaultDisplayModeList(pGetDisplayModeList);

    VidPn = (PDXGKP_VIDPN)Adapter->VidPn;
    if (VidPn == NULL || VidPn->Signature != DXGKP_VIDPN_SIGNATURE)
        return DxgkpReturnDefaultDisplayModeList(pGetDisplayModeList);

    if (pGetDisplayModeList->VidPnSourceId >= VidPn->NumSources)
        return STATUS_INVALID_PARAMETER;

    SrcSet = VidPn->SourceModeSets[pGetDisplayModeList->VidPnSourceId];
    if (SrcSet == NULL)
        return DxgkpReturnDefaultDisplayModeList(pGetDisplayModeList);

    NumModes = (UINT)SrcSet->NumModes;
    if (NumModes < RTL_NUMBER_OF(DxgkpDefaultDisplayModes))
        return DxgkpReturnDefaultDisplayModeList(pGetDisplayModeList);

    /* Pass 1: caller wants the mode count only. */
    if (pGetDisplayModeList->pModeList == NULL || pGetDisplayModeList->ModeCount == 0)
    {
        pGetDisplayModeList->ModeCount = NumModes;
        return STATUS_SUCCESS;
    }

    if (pGetDisplayModeList->ModeCount < NumModes)
    {
        pGetDisplayModeList->ModeCount = NumModes;
        return STATUS_BUFFER_TOO_SMALL;
    }

    for (i = 0; i < NumModes; i++)
    {
        const D3DKMDT_VIDPN_SOURCE_MODE *pSrc = &SrcSet->Modes[i];

        DxgkpInitializeDisplayMode(&Mode,
                                   pSrc->Format.Graphics.PrimSurfSize.cx,
                                   pSrc->Format.Graphics.PrimSurfSize.cy);
        Status = DxgkCopyToCaller(&pGetDisplayModeList->pModeList[i],
                                  &Mode, 1, sizeof(Mode));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    pGetDisplayModeList->ModeCount = NumModes;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DxgkSetVidPnSourceOwner(
    _In_ D3DKMT_SETVIDPNSOURCEOWNER *pSetVidPnSourceOwner)
{
    PDXGKRNL_DEVICE Device;
    PDXGKRNL_ADAPTER Adapter;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceIds[DXGKP_MAX_SOURCES];
    D3DKMT_VIDPNSOURCEOWNER_TYPE Types[DXGKP_MAX_SOURCES];
    BOOLEAN ReleaseAll;
    NTSTATUS Status;
    ULONG i;

    PAGED_CODE();

    if (pSetVidPnSourceOwner == NULL)
        return STATUS_INVALID_PARAMETER;

    DxgkpEnsureSourceOwnerMutex();

    Device = DxgkLookupDeviceByHandle(pSetVidPnSourceOwner->hDevice, &Adapter);
    if (Device == NULL || Adapter == NULL)
        return STATUS_INVALID_HANDLE;

    /* Release case: pType is NULL or pVidPnSourceId is NULL means release all. */
    ReleaseAll = (pSetVidPnSourceOwner->pType == NULL ||
                  pSetVidPnSourceOwner->pVidPnSourceId == NULL ||
                  pSetVidPnSourceOwner->VidPnSourceCount == 0);
    if (!ReleaseAll)
    {
        if (pSetVidPnSourceOwner->VidPnSourceCount > DXGKP_MAX_SOURCES)
            return STATUS_INVALID_PARAMETER;

        Status = DxgkCopyFromCaller(SourceIds,
                                    pSetVidPnSourceOwner->pVidPnSourceId,
                                    pSetVidPnSourceOwner->VidPnSourceCount,
                                    sizeof(SourceIds[0]));
        if (!NT_SUCCESS(Status))
            return Status;

        Status = DxgkCopyFromCaller(Types,
                                    pSetVidPnSourceOwner->pType,
                                    pSetVidPnSourceOwner->VidPnSourceCount,
                                    sizeof(Types[0]));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    ExAcquireFastMutex(&g_SourceOwnerMutex);

    if (ReleaseAll)
    {
        /* Release all sources owned by this device. */
        for (i = 0; i < DXGKP_MAX_SOURCES; i++)
        {
            if (g_SourceOwners[i].OwnerDevice == pSetVidPnSourceOwner->hDevice)
            {
                g_SourceOwners[i].OwnerDevice = 0;
                g_SourceOwners[i].OwnerType = D3DKMT_VIDPNSOURCEOWNER_UNOWNED;
            }
        }
        ExReleaseFastMutex(&g_SourceOwnerMutex);
        return STATUS_SUCCESS;
    }

    /* Acquire/update ownership. */
    for (i = 0; i < pSetVidPnSourceOwner->VidPnSourceCount; i++)
    {
        D3DDDI_VIDEO_PRESENT_SOURCE_ID SrcId = SourceIds[i];
        D3DKMT_VIDPNSOURCEOWNER_TYPE Type = Types[i];

        if (SrcId >= DXGKP_MAX_SOURCES || SrcId >= Adapter->NumberOfVideoPresentSources)
        {
            ExReleaseFastMutex(&g_SourceOwnerMutex);
            return STATUS_INVALID_PARAMETER;
        }

        if (Type == D3DKMT_VIDPNSOURCEOWNER_UNOWNED)
        {
            /* Release this specific source. */
            if (g_SourceOwners[SrcId].OwnerDevice == pSetVidPnSourceOwner->hDevice)
            {
                g_SourceOwners[SrcId].OwnerDevice = 0;
                g_SourceOwners[SrcId].OwnerType = D3DKMT_VIDPNSOURCEOWNER_UNOWNED;
            }
        }
        else if (Type == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE)
        {
            /* Check for conflicting ownership. */
            if (g_SourceOwners[SrcId].OwnerDevice != 0 &&
                g_SourceOwners[SrcId].OwnerDevice != pSetVidPnSourceOwner->hDevice)
            {
                ExReleaseFastMutex(&g_SourceOwnerMutex);
                return STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE;
            }
            g_SourceOwners[SrcId].OwnerDevice = pSetVidPnSourceOwner->hDevice;
            g_SourceOwners[SrcId].OwnerType = D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE;
        }
        else /* SHARED */
        {
            if (g_SourceOwners[SrcId].OwnerType == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE &&
                g_SourceOwners[SrcId].OwnerDevice != pSetVidPnSourceOwner->hDevice)
            {
                ExReleaseFastMutex(&g_SourceOwnerMutex);
                return STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE;
            }
            g_SourceOwners[SrcId].OwnerDevice = pSetVidPnSourceOwner->hDevice;
            g_SourceOwners[SrcId].OwnerType = D3DKMT_VIDPNSOURCEOWNER_SHARED;
        }
    }

    ExReleaseFastMutex(&g_SourceOwnerMutex);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DxgkCheckVidPnExclusiveOwnership(
    _In_ CONST D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP *pCheckVidPnExclusiveOwnership)
{
    PDXGKRNL_ADAPTER Adapter;

    PAGED_CODE();

    if (pCheckVidPnExclusiveOwnership == NULL)
        return STATUS_INVALID_PARAMETER;

    Adapter = DxgkLookupAdapterByHandle(pCheckVidPnExclusiveOwnership->hAdapter);
    if (Adapter == NULL)
        return STATUS_INVALID_HANDLE;

    if (pCheckVidPnExclusiveOwnership->VidPnSourceId >=
        Adapter->NumberOfVideoPresentSources)
    {
        return STATUS_INVALID_PARAMETER;
    }

    DxgkpEnsureSourceOwnerMutex();

    ExAcquireFastMutex(&g_SourceOwnerMutex);
    if (g_SourceOwners[pCheckVidPnExclusiveOwnership->VidPnSourceId].OwnerType !=
            D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE ||
        g_SourceOwners[pCheckVidPnExclusiveOwnership->VidPnSourceId].OwnerDevice == 0)
    {
        ExReleaseFastMutex(&g_SourceOwnerMutex);
        return STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE;
    }

    ExReleaseFastMutex(&g_SourceOwnerMutex);
    return STATUS_SUCCESS;
}
