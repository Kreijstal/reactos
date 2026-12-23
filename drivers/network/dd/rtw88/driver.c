/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     NDIS 6.20 DriverEntry and miniport registration
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * PnP binds this miniport to the RTL8811CU/RTL8821CU and RTL8814AU USB IDs
 * listed in netrtw88.inf (the rtw8821cu.c and rtw8814au.c tables of Linux
 * rtw88).  ndis.sys is the
 * function driver above the USB hub's PDO; usb.c talks to the device by
 * sending URBs down that stack.
 */

#include "rtw88.h"

#define NDEBUG
#include <debug.h>

NDIS_HANDLE g_NdisMiniportDriverHandle = NULL;

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS MiniportChars;
    NDIS_STATUS Status;

    DPRINT1("rtw88: DriverEntry, NDIS 6.%u miniport for RTL8821CU/RTL8811CU/RTL8814AU\n",
            NDIS_MINIPORT_MINOR_VERSION);

    NdisZeroMemory(&MiniportChars, sizeof(MiniportChars));

    MiniportChars.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    MiniportChars.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    MiniportChars.Header.Size = sizeof(NDIS_MINIPORT_DRIVER_CHARACTERISTICS);

    MiniportChars.MajorNdisVersion   = NDIS_MINIPORT_MAJOR_VERSION;
    MiniportChars.MinorNdisVersion   = NDIS_MINIPORT_MINOR_VERSION;
    MiniportChars.MajorDriverVersion = 0;
    MiniportChars.MinorDriverVersion = 1;

    MiniportChars.InitializeHandlerEx        = RTW88MiniportInitializeEx;
    MiniportChars.HaltHandlerEx              = RTW88MiniportHaltEx;
    MiniportChars.UnloadHandler              = RTW88MiniportDriverUnload;
    MiniportChars.PauseHandler               = RTW88MiniportPause;
    MiniportChars.RestartHandler             = RTW88MiniportRestart;
    MiniportChars.OidRequestHandler          = RTW88OidRequest;
    MiniportChars.SendNetBufferListsHandler  = RTW88SendNetBufferLists;
    MiniportChars.ReturnNetBufferListsHandler= RTW88ReturnNetBufferLists;
    MiniportChars.CancelSendHandler          = RTW88CancelSend;
    MiniportChars.DevicePnPEventNotifyHandler= RTW88MiniportDevicePnPEventNotify;
    MiniportChars.ShutdownHandlerEx          = RTW88MiniportShutdownEx;
    MiniportChars.CancelOidRequestHandler    = RTW88CancelOidRequest;

    Status = NdisMRegisterMiniportDriver(DriverObject,
                                         RegistryPath,
                                         NULL,
                                         &MiniportChars,
                                         &g_NdisMiniportDriverHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("rtw88: NdisMRegisterMiniportDriver failed 0x%08lx\n", Status);
        return Status;
    }

    return STATUS_SUCCESS;
}

VOID NTAPI
RTW88MiniportDriverUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    DPRINT1("rtw88: DriverUnload\n");
    if (g_NdisMiniportDriverHandle != NULL)
    {
        NdisMDeregisterMiniportDriver(g_NdisMiniportDriverHandle);
        g_NdisMiniportDriverHandle = NULL;
    }
}
