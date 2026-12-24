/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Root-enumerated network devices for the NDIS tests
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

#include <cfgmgr32.h>

typedef struct _NDIS_TEST_DEVICE
{
    PCWSTR Name;                /* Of the service and of the device */
    PCWSTR ClassInstance;       /* Key in the network class */
    PCWSTR Guid;                /* NetCfgInstanceId */
    PCWSTR Description;
} NDIS_TEST_DEVICE;

BOOLEAN
InstallNdisDevice(
    _In_ const NDIS_TEST_DEVICE *Device,
    _In_ BOOLEAN FailStart,
    _Out_ DEVINST *DevInst,
    _Out_writes_(MAX_DEVICE_ID_LEN) PWSTR InstanceId);

VOID
RemoveNdisDevice(
    _In_ BOOLEAN StartFailed,
    _In_ DEVINST DevInst,
    _In_ PWSTR InstanceId,
    _Inout_ SC_HANDLE *Service);
