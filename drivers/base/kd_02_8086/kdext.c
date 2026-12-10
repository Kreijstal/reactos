/*
 * PROJECT:     ReactOS Intel KDNET Extension
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     KDNet extensibility implementation
 * COPYRIGHT:   Copyright 2026 Justin Miller <justin.miller@reactos.org>
 */

#include "kd8086.h"

PKDNET_EXTENSIBILITY_IMPORTS KdNetExtensibilityImports;

/**
 * @brief
 * Marks this extension's memory as needed across hibernation.
 *
 * Nothing is claimed. The adapter's descriptor rings and buffers live in the
 * hardware context kdnet allocated, so they would be claimed through the
 * SetHiberRange import using that context's base and size. That import lands
 * on PoSetHiberRange, which is @unimplemented in this kernel, so the claim
 * would be discarded and the only visible effect would be UNIMPLEMENTED in the
 * boot log. Worth doing once the kernel side exists.
 */
VOID
NTAPI
KdNicSetHibernateRange(
    VOID
    )
{
}

ULONG
NTAPI
KdNicGetHardwareContextSize(
    _In_ struct _DEBUG_DEVICE_DESCRIPTOR *Device
)
{
    UNREFERENCED_PARAMETER(Device);
    return E1000GetHardwareContextSize();
}

NTSTATUS
NTAPI
KdInitializeLibrary(
    _In_ PKDNET_EXTENSIBILITY_IMPORTS ImportTable,
    _In_opt_ PCHAR LoaderOptions,
    _Inout_ struct _DEBUG_DEVICE_DESCRIPTOR *Device
    )
{
    PKDNET_EXTENSIBILITY_EXPORTS Exports;

    UNREFERENCED_PARAMETER(LoaderOptions);

    /* Both tables must be exactly the version this module was built for:
     * nothing in them may be called before that is established. */
    if (ImportTable == NULL || ImportTable->FunctionCount != KDNET_EXT_IMPORTS)
        return STATUS_INVALID_PARAMETER;
    Exports = ImportTable->Exports;
    if (Exports == NULL || Exports->FunctionCount != KDNET_EXT_EXPORTS)
        return STATUS_INVALID_PARAMETER;
    KdNetExtensibilityImports = ImportTable;

    if (Device == NULL || Device->VendorID != 0x8086)
        return STATUS_NOT_SUPPORTED;

    Exports->KdInitializeController =   E1000InitializeController;
    Exports->KdShutdownController =     E1000ShutdownController;
    Exports->KdSetHibernateRange =      KdNicSetHibernateRange;
    Exports->KdGetRxPacket =            E1000GetRxPacket;
    Exports->KdReleaseRxPacket =        E1000ReleaseRxPacket;
    Exports->KdGetTxPacket =            E1000GetTxPacket;
    Exports->KdSendTxPacket =           E1000SendTxPacket;
    Exports->KdGetPacketAddress =       E1000GetPacketAddress;
    Exports->KdGetPacketLength =        E1000GetPacketLength;
    Exports->KdGetHardwareContextSize = KdNicGetHardwareContextSize;
    Exports->KdDeviceControl =          E1000DeviceControl;

    /* KDNET allocates the hardware context: tell it how much. */
    Device->Memory.Length = E1000GetHardwareContextSize();
    return STATUS_SUCCESS;
}
