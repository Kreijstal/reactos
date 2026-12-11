/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     NDIS 6.20 DriverEntry and miniport registration
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * PnP binds this miniport to the RTL8723BE's PCI ID listed in
 * netrtl8723be.inf (10EC:B723, the rtl8723be/sw.c table of Linux
 * rtlwifi).  ndis.sys is the function driver above the PCI bus driver's
 * PDO; pci.c takes the BAR, the interrupt and configuration space from it.
 */

#include "rtl8723be.h"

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

    DPRINT1("RTL8723BE: DriverEntry, NDIS 6.%u miniport for RTL8723BE\n",
            NDIS_MINIPORT_MINOR_VERSION);

    NdisZeroMemory(&MiniportChars, sizeof(MiniportChars));

    MiniportChars.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    MiniportChars.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    MiniportChars.Header.Size = sizeof(NDIS_MINIPORT_DRIVER_CHARACTERISTICS);

    MiniportChars.MajorNdisVersion   = NDIS_MINIPORT_MAJOR_VERSION;
    MiniportChars.MinorNdisVersion   = NDIS_MINIPORT_MINOR_VERSION;
    MiniportChars.MajorDriverVersion = 0;
    MiniportChars.MinorDriverVersion = 1;

    MiniportChars.InitializeHandlerEx        = RTL8723BEMiniportInitializeEx;
    MiniportChars.HaltHandlerEx              = RTL8723BEMiniportHaltEx;
    MiniportChars.UnloadHandler              = RTL8723BEMiniportDriverUnload;
    MiniportChars.PauseHandler               = RTL8723BEMiniportPause;
    MiniportChars.RestartHandler             = RTL8723BEMiniportRestart;
    MiniportChars.OidRequestHandler          = RTL8723BEOidRequest;
    MiniportChars.SendNetBufferListsHandler  = RTL8723BESendNetBufferLists;
    MiniportChars.ReturnNetBufferListsHandler= RTL8723BEReturnNetBufferLists;
    MiniportChars.CancelSendHandler          = RTL8723BECancelSend;
    MiniportChars.DevicePnPEventNotifyHandler= RTL8723BEMiniportDevicePnPEventNotify;
    MiniportChars.ShutdownHandlerEx          = RTL8723BEMiniportShutdownEx;
    MiniportChars.CancelOidRequestHandler    = RTL8723BECancelOidRequest;

    Status = NdisMRegisterMiniportDriver(DriverObject,
                                         RegistryPath,
                                         NULL,
                                         &MiniportChars,
                                         &g_NdisMiniportDriverHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("RTL8723BE: NdisMRegisterMiniportDriver failed 0x%08lx\n", Status);
        return Status;
    }

    return STATUS_SUCCESS;
}

VOID NTAPI
RTL8723BEMiniportDriverUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    DPRINT1("RTL8723BE: DriverUnload\n");
    if (g_NdisMiniportDriverHandle != NULL)
    {
        NdisMDeregisterMiniportDriver(g_NdisMiniportDriverHandle);
        g_NdisMiniportDriverHandle = NULL;
    }
}
